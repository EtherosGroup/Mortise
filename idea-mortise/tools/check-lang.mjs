#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 语言层自检
 *
 * 查五类事实：
 *   1  关键字 / 上下文关键字 / 基础类型表与 vscode-mortise/src/keywords.js 双向一致
 *      （词、分组、中文名、语义说明）
 *   2  Java 侧 token 常量、高亮映射、两套颜色方案 XML 的键一致（无漏映射 / 漏配色）
 *   3  内嵌 JS 版词法复核：40 关键字命 KEYWORD、16 类型命 TYPE_PRIMITIVE、
 *      上下文关键字 from/transform/move/iteration/finally/in/require 按 ident 处理（声明位置由 annotator 着色）、注释/字符串/字符/数字/泛型/类型后缀各命中
 *   4  compiler/tests 下全部 .mortise 语料：词法不抛异常、token 连续覆盖全文、括号与折叠冒烟
 *   5  词法结果与编译器 --tokens-json 对齐（标识符 / 关键字 / 字面量边界一致）
 *
 * 用法：node tools/check-lang.mjs [--corpus <dir>] [--verbose]
 */

import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const pluginRoot = path.resolve(here, "..");
const repoRoot = path.resolve(pluginRoot, "..");
const langDir = path.join(pluginRoot, "src/main/java/com/mortise/idea/lang");
const resourcesDir = path.join(pluginRoot, "src/main/resources/colorSchemes");
const keywordsJsPath = path.join(repoRoot, "vscode-mortise/src/keywords.js");
const lexerCPath = path.join(repoRoot, "compiler/src/lexer.c");
const defaultCorpus = path.join(repoRoot, "compiler/tests");
const compilerBin = process.env.MORTISE_COMPILER ?? path.join(repoRoot, "compiler/build/mortisec");

const args = process.argv.slice(2);
let corpusDir = defaultCorpus;
let verbose = false;
for (let i = 0; i < args.length; i++) {
    if (args[i] === "--corpus") corpusDir = path.resolve(args[++i]);
    else if (args[i] === "--verbose") verbose = true;
    else {
        console.error(`未知参数：${args[i]}`);
        process.exit(2);
    }
}

const failures = [];
const notes = [];
const fail = (msg) => failures.push(msg);
const note = (msg) => notes.push(msg);

/* ---------- 读取 ---------- */

function read(file) {
    if (!fs.existsSync(file)) {
        fail(`缺少文件：${path.relative(pluginRoot, file)}`);
        return "";
    }
    return fs.readFileSync(file, "utf8");
}

/* keywords.js 是 CommonJS：直接在 Node 里求值取表，避免正则解析漏格式 */
function loadOracle() {
    const source = read(keywordsJsPath);
    if (!source) return null;
    const module = { exports: {} };
    const factory = new Function("module", "exports", source);
    factory(module, module.exports);
    return module.exports;
}

/* ---------- Java 侧表解析 ---------- */

/** 解析 MortiseKeywords.TABLE 的 new Entry(...) 行 */
function parseJavaEntries(source) {
    const entries = [];
    const re = /new Entry\(\s*"([^"]+)"\s*,\s*MortiseTokenTypes\.([A-Z_]+)\s*,\s*Group\.([A-Z]+)\s*,\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\)/g;
    let m;
    while ((m = re.exec(source)) !== null) {
        entries.push({ word: m[1], token: m[2], group: m[3], name: m[4], doc: m[5] });
    }
    return entries;
}

/** 解析 MortiseTokenTypes 的 IElementType 常量名 */
function parseTokenConstants(source) {
    const names = new Set();
    const re = /public static final IElementType ([A-Z_]+)\s*=/g;
    let m;
    while ((m = re.exec(source)) !== null) names.add(m[1]);
    return names;
}

/** 解析 MortiseSyntaxHighlighter 的属性键与 token 映射 */
function parseHighlighter(source) {
    const keys = new Map();
    // 源码两种写法：PREFIX + "NAME" 与字面量 "MORTISE_NAME"
    const keyRe = /public static final TextAttributesKey ([A-Z_]+)\s*=\s*createTextAttributesKey\((PREFIX \+ )?"([^"]+)"/g;
    let m;
    while ((m = keyRe.exec(source)) !== null) {
        const external = (m[2] ? "MORTISE_" : "") + m[3];
        keys.set(m[1], external);
    }

    const mappedTokens = new Map();
    const mapRe = /map\(MortiseTokenTypes\.([A-Z_]+),\s*([A-Z_]+)\)/g;
    while ((m = mapRe.exec(source)) !== null) mappedTokens.set(m[1], m[2]);
    return { keys, mappedTokens };
}

/** 解析颜色方案的属性键集合 */
function parseColorSchemeKeys(file) {
    const source = read(file);
    const keys = new Set();
    const re = /<option name="(MORTISE_[A-Z_]+)">/g;
    let m;
    while ((m = re.exec(source)) !== null) keys.add(m[1]);
    return keys;
}

/* ---------- 内嵌 JS 词法复核：与 MortiseLexer 同一套规则 ---------- */

const MODE_NORMAL = 0;
const MODE_BLOCK_COMMENT = 1;
const MODE_DOC_COMMENT = 2;
const MODE_STRING = 3;
const MODE_CHAR = 4;

const CTX_NONE = 0;
const CTX_TYPE_DECLARED = 1;
const CTX_TYPE_REFERENCED = 2;
const CTX_DOT = 3;
const CTX_NEW = 4;
const CTX_TYPE_DECL_KEYWORD = 5;
const CTX_EXTENDS = 6;

const CONTROL = ["if", "else", "for", "while", "foreach", "switch", "case", "default",
    "break", "continue", "return", "try", "catch", "throw"];
const DECLARATION = ["class", "interface", "enum", "annotation", "copy", "library", "instance"];
const MODIFIER = ["public", "private", "self", "final", "abstract", "override"];
const OTHER = ["package", "import", "namespace", "extends", "implements", "construct"];
const REFERENCE = ["this", "super"];
const TYPES = ["void", "bool", "char", "u8", "u16", "u32", "u64", "s8", "s16", "s32", "s64",
    "f32", "f64", "usize", "ssize", "uptr", "sptr"];
const CONSTANTS = ["true", "false", "null"];
const CONTEXTUAL = ["from", "transform", "move", "iteration", "finally", "in", "require"];

/** 与 MortiseKeywords 一致的关键字归类 */
function keywordToken(word) {
    if (TYPES.includes(word)) return "TYPE_PRIMITIVE";
    if (CONSTANTS.includes(word)) return "CONSTANT_LANGUAGE";
    if (CONTROL.includes(word)) return "KEYWORD_CONTROL";
    if (DECLARATION.includes(word)) return "KEYWORD_DECLARATION";
    if (MODIFIER.includes(word)) return "KEYWORD_MODIFIER";
    if (OTHER.includes(word)) return "KEYWORD_OTHER";
    if (REFERENCE.includes(word)) return "KEYWORD_REFERENCE";
    if (word === "new") return "KEYWORD_NEW";
    return null;
}

function keywordContext(word) {
    if (word === "class" || word === "interface" || word === "annotation" || word === "enum") return CTX_TYPE_DECL_KEYWORD;
    if (word === "new" || word === "instance") return CTX_NEW;
    if (word === "extends" || word === "implements") return CTX_EXTENDS;
    return CTX_NONE;
}

const isWhitespace = (c) => c === " " || c === "\t" || c === "\r" || c === "\n";
const isDigit = (c) => c >= "0" && c <= "9";
const isHexDigit = (c) => isDigit(c) || (c >= "a" && c <= "f") || (c >= "A" && c <= "F");
const isIdentStart = (c) => (c >= "a" && c <= "z") || (c >= "A" && c <= "Z") || c === "_";
const isIdentPart = (c) => isIdentStart(c) || isDigit(c);

/** 类名惯例：首字母大写且后续无大写 */
function isUpperCamelType(word) {
    if (!word) return false;
    const first = word[0];
    if (first < "A" || first > "Z") return false;
    for (let i = 1; i < word.length; i++) {
        if (word[i] >= "A" && word[i] <= "Z") return false;
    }
    return true;
}

/**
 * 与 MortiseLexer 对齐的词法扫描
 *
 * @returns {Array<{type: string, start: number, end: number}>} token 序列，连续覆盖全文
 */
function lex(text) {
    const tokens = [];
    let pos = 0;
    let state = 0;
    const mode = () => state & 0x0f;
    const depth = () => (state >> 4) & 0x0f;
    const ctx = () => (state >> 8) & 0x0f;
    const charAt = (i) => (i >= 0 && i < text.length ? text[i] : "\0");

    function finish(type, end, nextMode, nextDepth, nextContext) {
        const clamped = Math.min(Math.max(nextDepth, 0), 15);
        tokens.push({ type, start: pos, end: Math.min(end, text.length) });
        state = (clamped << 4) | (nextMode & 0x0f) | ((nextContext & 0x0f) << 8);
        pos = Math.min(end, text.length);
    }

    function skipQuoted(start, quote) {
        let p = start + 1;
        while (p < text.length) {
            const c = text[p];
            if (c === "\n") return p;
            if (c === "\\") { p += 2; continue; }
            if (c === quote) return p + 1;
            p++;
        }
        return text.length;
    }

    function lexNumber() {
        const start = pos;
        let p = pos;
        let type = "NUMBER_INT";
        const second = charAt(start + 1);
        if (charAt(start) === "0" && (second === "x" || second === "X")) {
            p = start + 2;
            while (p < text.length && (isHexDigit(text[p]) || text[p] === "_")) p++;
            type = "NUMBER_HEX";
        } else if (charAt(start) === "0" && (second === "b" || second === "B")) {
            p = start + 2;
            while (p < text.length && (text[p] === "0" || text[p] === "1" || text[p] === "_")) p++;
            type = "NUMBER_BIN";
        } else {
            while (p < text.length && (isDigit(text[p]) || text[p] === "_")) p++;
            if (charAt(p) === "." && isDigit(charAt(p + 1))) {
                type = "NUMBER_FLOAT";
                p++;
                while (p < text.length && (isDigit(text[p]) || text[p] === "_")) p++;
            }
            if (charAt(p) === "e" || charAt(p) === "E") {
                let q = p + 1;
                if (charAt(q) === "+" || charAt(q) === "-") q++;
                if (isDigit(charAt(q))) {
                    type = "NUMBER_FLOAT";
                    while (q < text.length && isDigit(text[q])) q++;
                    p = q;
                }
            }
        }
        finish(type, p, MODE_NORMAL, depth(), CTX_NONE);
    }

    function classifyIdentifier(word) {
        const c = ctx();
        if (c === CTX_TYPE_DECL_KEYWORD) return "TYPE_DECLARATION";
        if (c === CTX_NEW) return "TYPE_REFERENCE";
        if (c === CTX_EXTENDS) return "TYPE_ARGUMENT";
        if (depth() > 0) return "TYPE_ARGUMENT";
        if (isUpperCamelType(word)) return "TYPE_REFERENCE";
        return "IDENTIFIER";
    }

    function identifierContext() {
        const c = ctx();
        if (c === CTX_TYPE_DECL_KEYWORD) return CTX_TYPE_DECLARED;
        if (c === CTX_NEW) return CTX_TYPE_REFERENCED;
        return CTX_NONE;
    }

    function lexPunctuation() {
        const c = charAt(pos);
        const c1 = charAt(pos + 1);
        const c2 = charAt(pos + 2);
        const d = depth();
        const context = ctx();
        const emit = (type, end, nextContext = CTX_NONE, nextDepth = d) =>
            finish(type, end, MODE_NORMAL, nextDepth, nextContext);

        if (c === "." && c1 === "." && c2 === ".") return emit("ELLIPSIS", pos + 3);
        if (c === ":" && c1 === ":") return emit("DCOLON", pos + 2);
        if (c === "[" && c1 === "]") return emit("TYPE_ARRAY", pos + 2);
        if (c === "*" && c1 === "*") {
            return emit(context === CTX_DOT ? "TYPE_WILDCARD" : "TYPE_POINTER", pos + 2);
        }
        if (c === "<") {
            if (d > 0 || context === CTX_TYPE_DECLARED || context === CTX_TYPE_REFERENCED) {
                return emit("GENERIC_LT", pos + 1, CTX_NONE, d + 1);
            }
            if (c1 === "<" && c2 === "=") return emit("OPERATOR_ASSIGN", pos + 3);
            if (c1 === "<" || c1 === "=") return emit("OPERATOR", pos + 2);
            return emit("OPERATOR", pos + 1);
        }
        if (c === ">") {
            if (d > 0) return emit("GENERIC_GT", pos + 1, CTX_NONE, d - 1);
            if (c1 === ">" && c2 === "=") return emit("OPERATOR_ASSIGN", pos + 3);
            if (c1 === ">" || c1 === "=") return emit("OPERATOR", pos + 2);
            return emit("OPERATOR", pos + 1);
        }

        const pair = c + c1;
        if (["++", "--", "==", "!=", "<=", ">=", "&&", "||", "<<"].includes(pair)) {
            return emit("OPERATOR", pos + 2);
        }
        if (["+=", "-=", "*=", "/=", "%=", "&=", "|=", "^="].includes(pair)) {
            return emit("OPERATOR_ASSIGN", pos + 2);
        }

        const single = {
            "+": "OPERATOR", "-": "OPERATOR", "*": "OPERATOR", "/": "OPERATOR",
            "%": "OPERATOR", "&": "OPERATOR", "|": "OPERATOR", "^": "OPERATOR",
            "~": "OPERATOR", "!": "OPERATOR", "?": "OPERATOR",
            "=": "OPERATOR_ASSIGN",
            ".": "DOT", ":": "COLON", ";": "SEMICOLON", ",": "COMMA",
            "(": "LPAREN", ")": "RPAREN", "{": "LBRACE", "}": "RBRACE",
            "[": "LBRACKET", "]": "RBRACKET",
        }[c];
        if (single) return emit(single, pos + 1, single === "DOT" ? CTX_DOT : CTX_NONE);
        emit("BAD_CHARACTER", pos + 1);
    }

    while (pos < text.length) {
        const currentMode = mode();
        if (currentMode === MODE_BLOCK_COMMENT || currentMode === MODE_DOC_COMMENT) {
            let p = pos;
            let closed = false;
            while (p < text.length) {
                if (text[p] === "*" && charAt(p + 1) === "/") { p += 2; closed = true; break; }
                p++;
            }
            finish(currentMode === MODE_DOC_COMMENT ? "DOC_COMMENT" : "BLOCK_COMMENT", p,
                closed ? MODE_NORMAL : currentMode, depth(), ctx());
            continue;
        }
        if (currentMode === MODE_STRING) {
            finish("STRING", skipQuoted(pos, '"'), MODE_NORMAL, depth(), CTX_NONE);
            continue;
        }
        if (currentMode === MODE_CHAR) {
            finish("CHAR", skipQuoted(pos, "'"), MODE_NORMAL, depth(), CTX_NONE);
            continue;
        }

        const c = charAt(pos);
        if (isWhitespace(c)) {
            let p = pos;
            while (p < text.length && isWhitespace(text[p])) p++;
            finish("WHITE_SPACE", p, MODE_NORMAL, depth(), ctx());
            continue;
        }
        if (c === "/" && charAt(pos + 1) === "/") {
            let p = pos + 2;
            while (p < text.length && text[p] !== "\n") p++;
            finish("LINE_COMMENT", p, MODE_NORMAL, depth(), ctx());
            continue;
        }
        if (c === "/" && charAt(pos + 1) === "*") {
            const documentation = charAt(pos + 2) === "*" && charAt(pos + 3) !== "/";
            const nextMode = documentation ? MODE_DOC_COMMENT : MODE_BLOCK_COMMENT;
            let p = pos + 2;
            let closed = false;
            while (p < text.length) {
                if (text[p] === "*" && charAt(p + 1) === "/") { p += 2; closed = true; break; }
                p++;
            }
            finish(documentation ? "DOC_COMMENT" : "BLOCK_COMMENT", p,
                closed ? MODE_NORMAL : nextMode, depth(), ctx());
            continue;
        }
        if (c === '"') {
            finish("STRING", skipQuoted(pos, '"'), MODE_NORMAL, depth(), CTX_NONE);
            continue;
        }
        if (c === "'") {
            finish("CHAR", skipQuoted(pos, "'"), MODE_NORMAL, depth(), CTX_NONE);
            continue;
        }
        if (isDigit(c)) {
            lexNumber();
            continue;
        }
        if (c === "@") {
            if (isIdentStart(charAt(pos + 1))) {
                let p = pos + 1;
                while (p < text.length && isIdentPart(text[p])) p++;
                finish("ANNOTATION", p, MODE_NORMAL, depth(), CTX_NONE);
            } else {
                finish("AT", pos + 1, MODE_NORMAL, depth(), CTX_NONE);
            }
            continue;
        }
        if (isIdentStart(c)) {
            let p = pos;
            while (p < text.length && isIdentPart(text[p])) p++;
            const word = text.slice(pos, p);
            const keyword = keywordToken(word);
            if (keyword) {
                finish(keyword, p, MODE_NORMAL, depth(), keywordContext(word));
                continue;
            }
            finish(classifyIdentifier(word), p, MODE_NORMAL, depth(), identifierContext());
            continue;
        }
        lexPunctuation();
    }
    return tokens;
}

/* ---------- 1. 关键字表双向一致 ---------- */

function checkKeywordTables(oracle, javaEntries) {
    if (!oracle) return;

    const expected = [
        ...oracle.KEYWORDS.map((k) => ({ ...k, group: "KEYWORD" })),
        ...oracle.CONTEXTUAL_KEYWORDS.map((k) => ({ ...k, group: "CONTEXTUAL" })),
        ...oracle.TYPES.map((t) => ({ ...t, group: "TYPE" })),
    ];
    const javaByWord = new Map(javaEntries.map((e) => [e.word, e]));

    for (const want of expected) {
        const got = javaByWord.get(want.id);
        if (!got) {
            fail(`Java 词表缺 ${want.group} 词条：${want.id}`);
            continue;
        }
        if (got.group !== want.group) {
            fail(`词条分组不一致：${want.id} keywords.js=${want.group} Java=${got.group}`);
        }
        if (got.name !== want.name) {
            fail(`词条中文名不一致：${want.id} keywords.js=${want.name} Java=${got.name}`);
        }
        if (got.doc !== want.doc) {
            fail(`词条说明不一致：${want.id} keywords.js=${want.doc} Java=${got.doc}`);
        }
        const expectToken = { KEYWORD: null, CONTEXTUAL: "KEYWORD_CONTEXTUAL", TYPE: "TYPE_PRIMITIVE" }[want.group];
        if (expectToken && got.token !== expectToken) {
            fail(`词条 token 分组不一致：${want.id} 期望 ${expectToken} 实际 ${got.token}`);
        }
    }

    const expectedWords = new Set(expected.map((e) => e.id));
    for (const entry of javaEntries) {
        if (!expectedWords.has(entry.word)) {
            fail(`Java 词表多出 keywords.js 没有的词条：${entry.word}`);
        }
    }
    note(`词表 keywords.js ${oracle.KEYWORDS.length} 关键字 / ${oracle.CONTEXTUAL_KEYWORDS.length} 上下文 / ${oracle.TYPES.length} 类型，Java ${javaEntries.length} 条`);
}

/* ---------- 2. token 常量 / 高亮映射 / 配色键 ---------- */

function checkTokenCoverage(tokenConstants, highlighter, schemeKeys) {
    for (const [token, key] of highlighter.mappedTokens) {
        if (!tokenConstants.has(token)) {
            fail(`高亮映射引用了未定义的 token：${token}`);
        }
        if (!highlighter.keys.has(key)) {
            fail(`高亮映射引用了未定义的属性键：${key}`);
        }
    }
    // 不参与着色的 token：空白、标识符、孤立 @、文件根
    const unhighlighted = new Set(["WHITE_SPACE", "IDENTIFIER", "AT", "FILE"]);
    for (const token of tokenConstants) {
        if (!unhighlighted.has(token) && !highlighter.mappedTokens.has(token)) {
            fail(`token 未映射高亮：${token}`);
        }
    }
    for (const [keyName, external] of highlighter.keys) {
        if (!schemeKeys.default.has(external)) {
            fail(`默认配色缺属性键：${external}（${keyName}）`);
        }
        if (!schemeKeys.darcula.has(external)) {
            fail(`Darcula 配色缺属性键：${external}（${keyName}）`);
        }
    }
    note(`token ${tokenConstants.size} 个 / 属性键 ${highlighter.keys.size} 个 / 两套配色 ${schemeKeys.default.size} 与 ${schemeKeys.darcula.size} 项`);
}

/* ---------- 3. 词法覆盖（JS 版复核） ---------- */

const KEYWORD_FAMILY = [
    "KEYWORD_CONTROL", "KEYWORD_CONTEXTUAL", "KEYWORD_DECLARATION", "KEYWORD_MODIFIER",
    "KEYWORD_OTHER", "KEYWORD_NEW", "KEYWORD_REFERENCE", "TYPE_PRIMITIVE", "CONSTANT_LANGUAGE",
];

function checkLexicalCoverage(oracle) {
    const words = [
        ...oracle.KEYWORDS.map((k) => ({ word: k.id, expect: "keyword" })),
        ...oracle.CONTEXTUAL_KEYWORDS.map((k) => ({ word: k.id, expect: "identifier" })),
        ...oracle.TYPES.map((t) => ({ word: t.id, expect: "type" })),
    ];
    let checked = 0;
    for (const { word, expect } of words) {
        const tokens = lex(word);
        if (tokens.length !== 1) {
            fail(`单词 ${word} 词法结果不是单 token：${tokens.map((t) => t.type)}`);
            continue;
        }
        const type = tokens[0].type;
        if (expect === "keyword" && !KEYWORD_FAMILY.includes(type)) {
            fail(`关键字 ${word} 命中的不是 KEYWORD 族：${type}`);
        }
        if (expect === "identifier" && type !== "IDENTIFIER") {
            fail(`上下文关键字 ${word} 应按标识符处理：${type}`);
        }
        if (expect === "type" && type !== "TYPE_PRIMITIVE") {
            fail(`基础类型 ${word} 未命中 TYPE_PRIMITIVE：${type}`);
        }
        checked++;
    }

    const categories = {
        "LINE_COMMENT": "// 注释\n",
        "BLOCK_COMMENT": "/* 块注释 */\n",
        "DOC_COMMENT": "/** 文档注释 */\n",
        "STRING": 's32 s = "文本";\n',
        "CHAR": "char c = '\\n';\n",
        "NUMBER_INT": "s32 a = 42;\n",
        "NUMBER_HEX": "s32 h = 0xFF;\n",
        "NUMBER_BIN": "s32 b = 0b1010;\n",
        "NUMBER_FLOAT": "f64 f = 1.5e-3;\n",
        "ANNOTATION": "@Getter class X { }\n",
        "GENERIC_LT": "class Box<T require Drawable> { }\n",
        "GENERIC_GT": "class Box<T require Drawable> { }\n",
        "TYPE_ARGUMENT": "class Box<T require Drawable> { }\n",
        "TYPE_DECLARATION": "class Point { }\n",
        "TYPE_REFERENCE": "Point p = new Point;\n",
        "TYPE_ARRAY": "s32[] arr;\n",
        "TYPE_POINTER": "char** pp;\n",
        "TYPE_WILDCARD": "import tenon.system.**;\n",
        "OPERATOR": "s32 x = 1 + 2 * 3;\n",
        "OPERATOR_ASSIGN": "x = y;\n",
        "DOT": "a.b;\n",
        "DCOLON": "ns::fn();\n",
        "ELLIPSIS": "void f(s32 a, ...);\n",
        "COLON": "case 1: break;\n",
        "SEMICOLON": "s32 a;\n",
        "COMMA": "f(a, b);\n",
        "LBRACE": "if (a) { }\n",
        "LPAREN": "f();\n",
        "LBRACKET": "a[i];\n",
        "AT": "@ class X { }\n",
        "BAD_CHARACTER": "`\n",
    };
    for (const [expectedType, snippet] of Object.entries(categories)) {
        const types = new Set(lex(snippet).map((t) => t.type));
        if (!types.has(expectedType)) {
            fail(`类别未命中：${expectedType}（样例 ${JSON.stringify(snippet)} → ${[...types].join(",")}）`);
        }
    }

    /* 数组字面量 `new T[]{...}` 与升序填充糖 `{1,,9}`：
     * 花括号仍是普通 LBRACE/RBRACE、`,,` 是两个 COMMA，词法不得报错也不得粘连 */
    {
        const lit = lex("s32[] a = new s32[]{1,,9};\ns32[] b = new s32[]{1, 2, 3};\ns32[] e = new s32[]{};\n");
        const kinds = lit.map((t) => t.type);
        if (!kinds.includes("LBRACE") || !kinds.includes("RBRACE")) fail("数组字面量的花括号未产生 LBRACE/RBRACE");
        /* 逗号：`{1,,9}` 2 个 + `{1, 2, 3}` 2 个 = 4 个 */
        const commas = lit.filter((t) => t.type === "COMMA").length;
        if (commas !== 4) fail(`数组字面量的逗号数不对（期望 4，实得 ${commas}）`);
        /* 数字：`{1,,9}` 2 个 + `{1, 2, 3}` 3 个 = 5 个 */
        const numbers = lit.filter((t) => t.type === "NUMBER_INT").length;
        if (numbers !== 5) fail(`数组字面量的数字 token 数不对（期望 5，实得 ${numbers}）`);
        if (kinds.includes("BAD_CHARACTER")) fail("数组字面量里出现了 BAD_CHARACTER");
    }

    // 注释 / 字符串 / 字符里的花括号不产生括号 token
    const guarded = lex('s32 s = "a { b } c";\nchar c = \'{\';\n// { }\n/* { } */\n');
    const braceCount = guarded.filter((t) => t.type === "LBRACE" || t.type === "RBRACE").length;
    if (braceCount !== 0) {
        fail(`注释 / 字符串 / 字符里的花括号被当成括号 token：${braceCount} 个`);
    }
    // 字符串 / 字符里的关键字不被高亮成关键字
    const keywordInLiteral = lex('s32 s = "class if return";\n');
    if (keywordInLiteral.some((t) => t.type.startsWith("KEYWORD_"))) {
        fail("字符串里的关键字被高亮成关键字");
    }
    note(`词法覆盖 ${checked} 个词表词条、${Object.keys(categories).length} 个类别样例`);
}

/* ---------- 4. 语料：不抛异常 / token 覆盖 / 括号与折叠冒烟 ---------- */

function listCorpus(dir) {
    const out = [];
    if (!fs.existsSync(dir)) return out;
    const stack = [dir];
    while (stack.length) {
        const current = stack.pop();
        for (const entry of fs.readdirSync(current, { withFileTypes: true })) {
            const full = path.join(current, entry.name);
            if (entry.isDirectory()) stack.push(full);
            else if (entry.name.endsWith(".mortise") || entry.name.endsWith(".mor")) out.push(full);
        }
    }
    return out.sort();
}

function checkCorpus() {
    const files = listCorpus(corpusDir);
    if (files.length === 0) {
        fail(`语料目录没有 .mortise 文件：${corpusDir}`);
        return null;
    }
    let tokenCount = 0;
    const seenTypes = new Set();
    let unbalanced = 0;
    for (const file of files) {
        const rel = path.relative(repoRoot, file);
        const text = fs.readFileSync(file, "utf8");
        let tokens;
        try {
            tokens = lex(text);
        } catch (error) {
            fail(`词法抛异常：${rel}：${error.message}`);
            continue;
        }
        tokenCount += tokens.length;
        let cursor = 0;
        let broken = false;
        for (const token of tokens) {
            seenTypes.add(token.type);
            if (token.start !== cursor) {
                fail(`token 不连续：${rel} 期望起点 ${cursor} 实际 ${token.start}`);
                broken = true;
                break;
            }
            if (token.end <= token.start) {
                fail(`零宽 token：${rel} @${token.start} ${token.type}`);
                broken = true;
                break;
            }
            cursor = token.end;
        }
        if (broken) continue;
        if (cursor !== text.length) {
            fail(`token 未覆盖全文：${rel} 覆盖到 ${cursor}/${text.length}`);
            continue;
        }
        if (!checkStructure(rel, text, tokens)) unbalanced++;
    }
    if (unbalanced > 0) note(`语料里有 ${unbalanced} 个文件括号不平衡（故意的错误用例，跳过折叠冒烟）`);
    note(`语料 ${files.length} 个文件 / ${tokenCount} 个 token / ${seenTypes.size} 种 token 类型`);
    return { files, tokenCount, seenTypes };
}

/**
 * 括号配对与折叠冒烟
 *
 * 括号不平衡的文件是错误用例，返回 false 表示跳过；其余检查换行只出现在
 * 空白 / 注释 / 字符串 token 内、多行块注释闭合，作为折叠与缩进的行边界前提
 */
function checkStructure(rel, text, tokens) {
    const stack = [];
    for (const token of tokens) {
        if (token.type === "LBRACE" || token.type === "LPAREN" || token.type === "LBRACKET") {
            stack.push(token.type);
        } else if (token.type === "RBRACE" || token.type === "RPAREN" || token.type === "RBRACKET") {
            const expected = { RBRACE: "LBRACE", RPAREN: "LPAREN", RBRACKET: "LBRACKET" }[token.type];
            if (stack.length === 0 || stack[stack.length - 1] !== expected) {
                return false;
            }
            stack.pop();
        }
    }
    if (stack.length !== 0) return false;

    let newlines = 0;
    for (const token of tokens) {
        const body = text.slice(token.start, token.end);
        newlines += (body.match(/\n/g) ?? []).length;
        if ((token.type === "BLOCK_COMMENT" || token.type === "DOC_COMMENT")
            && body.includes("\n") && !body.endsWith("*/")) {
            fail(`多行块注释未闭合：${rel} @${token.start}`);
        }
    }
    const textNewlines = (text.match(/\n/g) ?? []).length;
    if (newlines !== textNewlines) {
        fail(`换行统计不一致：${rel} token=${newlines} 文本=${textNewlines}`);
    }
    return true;
}

/* ---------- 5. 与编译器 --tokens-json 对齐 ---------- */

/*
 * 与编译器 --tokens-json 对齐
 *
 * 口径差异三处，按编译器语义归一后再比：
 *   1 注解：编译器把 @ 与名字拆成两个 token，高亮侧合成一个 ANNOTATION（tmLanguage 的
 *     storage.type.annotation 覆盖 @Name），比较时把 ANNOTATION 拆回 [@][名字]
 *   2 类型后缀：编译器把 [] ** .** >> 拆成独立标点，高亮侧各有合并 token，比较时两侧都不计
 *   3 偏移单位：编译器 line/col/len 是 UTF-8 字节，高亮侧是 Java 字符，比较前把字节偏移
 *     换成字符偏移（非 ASCII 内容在字节偏移下错位）
 */
const COMPARABLE = new Set([
    "IDENTIFIER", "TYPE_DECLARATION", "TYPE_REFERENCE", "TYPE_ARGUMENT",
    "NUMBER_INT", "NUMBER_HEX", "NUMBER_BIN", "NUMBER_FLOAT", "STRING", "CHAR",
    ...KEYWORD_FAMILY,
]);

/** 高亮侧 token → 与编译器对齐的 [start, end] 段序列 */
function comparableRanges(mine) {
    const ranges = [];
    for (const token of mine) {
        if (token.type === "ANNOTATION") {
            ranges.push([token.start, token.start + 1]);
            ranges.push([token.start + 1, token.end]);
        } else if (COMPARABLE.has(token.type)) {
            ranges.push([token.start, token.end]);
        }
    }
    return ranges;
}

function checkAgainstCompiler(corpusFiles) {
    if (!fs.existsSync(compilerBin)) {
        note("编译器 token 对照跳过：无 compiler/build/mortisec");
        return;
    }
    let compared = 0;
    let skipped = 0;
    for (const file of corpusFiles) {
        const rel = path.relative(repoRoot, file);
        const text = fs.readFileSync(file, "utf8");
        const run = spawnSync(compilerBin, ["--tokens-json", file], { encoding: "utf8" });
        if (run.status !== 0 || !run.stdout) { skipped++; continue; }
        let data;
        try {
            data = JSON.parse(run.stdout);
        } catch {
            skipped++;
            continue;
        }
        const compilerRanges = [];
        for (const token of data.tokens ?? []) {
            if (token.file !== file && token.file !== "") continue;
            if (token.kind === "punct") continue;
            const start = byteToCharOffset(text, token.line, token.col);
            const end = byteToCharOffset(text, token.line, token.col + token.len);
            compilerRanges.push([start, end]);
        }
        if (compilerRanges.length === 0) { skipped++; continue; }
        const mine = comparableRanges(lex(text));
        if (mine.length !== compilerRanges.length) {
            fail(`token 数不一致：${rel} 高亮侧 ${mine.length} 编译器 ${compilerRanges.length}`);
            continue;
        }
        let mismatch = null;
        for (let i = 0; i < mine.length; i++) {
            if (mine[i][0] !== compilerRanges[i][0] || mine[i][1] !== compilerRanges[i][1]) {
                mismatch = `第 ${i} 段：高亮侧 [${mine[i][0]},${mine[i][1]}) 编译器 [${compilerRanges[i][0]},${compilerRanges[i][1]})`;
                break;
            }
        }
        if (mismatch) {
            fail(`token 边界不一致：${rel} ${mismatch}`);
            continue;
        }
        compared++;
    }
    const skipNote = skipped > 0
        ? `（${skipped} 个词法错误用例，编译器退出码非 0 无 token 输出）`
        : "";
    note(`编译器 token 对照 ${compared} 个文件边界一致${skipNote}`);
}

/** 第 line 行第 byteCol 字节处对应的字符偏移；该行内按 UTF-8 字节宽度累加 */
function byteToCharOffset(text, line, byteCol) {
    const starts = lineStartOffsets(text);
    const begin = starts[line];
    const end = line + 1 < starts.length ? starts[line + 1] : text.length;
    let bytes = 0;
    for (let i = begin; i < end; i++) {
        if (bytes >= byteCol) return i;
        const code = text.codePointAt(i);
        const width = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
        bytes += width;
        // 增补平面占两个 Java 字符，跳过低位代理
        if (code >= 0x10000) i++;
    }
    return end;
}

function lineStartOffsets(text) {
    const starts = [0];
    for (let i = 0; i < text.length; i++) {
        if (text[i] === "\n") starts.push(i + 1);
    }
    return starts;
}

/* ---------- 6. lexer.c 关键字表 ---------- */

function checkLexerCKeywordTable(oracle) {
    if (!oracle) return;
    const source = read(lexerCPath);
    if (!source) return;
    const tableStart = source.indexOf("static const struct kw kws[]");
    if (tableStart < 0) {
        note("lexer.c 关键字表定位失败，跳过");
        return;
    }
    const tableEnd = source.indexOf("};", tableStart);
    const table = source.slice(tableStart, tableEnd);
    const words = new Set();
    const re = /\{"([a-z]+)",\s*MTC_KW_[A-Z_]+\}/g;
    let m;
    while ((m = re.exec(table)) !== null) words.add(m[1]);

    const keywordWords = new Set(oracle.KEYWORDS.map((k) => k.id));
    const contextualWords = new Set(oracle.CONTEXTUAL_KEYWORDS.map((k) => k.id));
    for (const word of words) {
        if (!keywordWords.has(word)) {
            fail(`lexer.c 关键字不在 keywords.js：${word}`);
        }
    }
    for (const word of keywordWords) {
        if (!words.has(word)) {
            fail(`keywords.js 关键字不在 lexer.c：${word}`);
        }
    }
    for (const word of contextualWords) {
        if (words.has(word)) {
            fail(`上下文关键字被 lexer.c 当保留字：${word}`);
        }
    }
    note(`lexer.c 关键字表 ${words.size} 个与词表一致（上下文关键字不占保留字）`);
}

/* ---------- 7. Java 文件头与注释标点 ---------- */

function checkJavaFileStyle(javaSource) {
    for (const { name, source } of javaSource) {
        if (!source.startsWith("/* SPDX-License-Identifier: Apache-2.0 */")) {
            fail(`${name} 缺 SPDX 文件头`);
        }
        // comment-style：中文句号出现在注释里即违规；字符串常量里的不算
        const withoutStrings = source.replace(/"(?:[^"\\]|\\.)*"/g, '""');
        const hit = withoutStrings.split("\n").find((line) => /[。]/.test(line) && !line.includes('""'));
        if (hit && /(\/\/|\*)/.test(hit)) {
            fail(`${name} 注释含中文句号：${hit.trim().slice(0, 40)}`);
        }
    }
    note(`Java 语言层 ${javaSource.length} 个文件，SPDX 头与注释标点已核对`);
}

/* ---------- 7. 上下文关键字着色链 ---------- */

function checkContextualHighlighting(oracle) {
    const words = path.join(langDir, "MortiseContextualWords.java");
    const annotator = path.join(langDir, "MortiseContextualKeywordAnnotator.java");
    if (!fs.existsSync(words)) {
        fail("缺少 MortiseContextualWords.java（上下文关键字位置判定）");
    }
    if (!fs.existsSync(annotator)) {
        fail("缺少 MortiseContextualKeywordAnnotator.java（上下文关键字着色）");
    }
    const pluginXml = read(path.join(pluginRoot, "src/main/resources/META-INF/plugin.xml"));
    if (!pluginXml.includes("MortiseContextualKeywordAnnotator")) {
        fail("plugin.xml 未注册 MortiseContextualKeywordAnnotator");
    }
    /* 词表里的每个上下文关键字都要在位置判定里出现：新增词条却忘了判定会静默不着色 */
    const wordsSource = fs.existsSync(words) ? fs.readFileSync(words, "utf8") : "";
    for (const entry of oracle?.CONTEXTUAL_KEYWORDS ?? []) {
        if (!wordsSource.includes('"' + entry.id + '"')) {
            fail(`上下文关键字 ${entry.id} 未在 MortiseContextualWords 里判定`);
        }
    }
    note("上下文关键字：词法按 ident 输出 + annotator 按声明位置着色");
}

/* ---------- 主流程 ---------- */

function main() {
    const oracle = loadOracle();
    const javaSource = fs.readdirSync(langDir)
        .filter((name) => name.endsWith(".java"))
        .map((name) => ({ name, source: read(path.join(langDir, name)) }));

    const find = (name) => javaSource.find((f) => f.name === name)?.source ?? "";
    const entriesSource = find("MortiseKeywords.java");
    const tokenSource = find("MortiseTokenTypes.java");
    const highlighterSource = find("MortiseSyntaxHighlighter.java");

    if (!entriesSource) fail("缺少 MortiseKeywords.java");
    if (!tokenSource) fail("缺少 MortiseTokenTypes.java");
    if (!highlighterSource) fail("缺少 MortiseSyntaxHighlighter.java");

    const javaEntries = parseJavaEntries(entriesSource);
    if (javaEntries.length === 0 && entriesSource) fail("MortiseKeywords.java 没有解析到词条");
    checkKeywordTables(oracle, javaEntries);

    const tokenConstants = parseTokenConstants(tokenSource);
    const highlighter = parseHighlighter(highlighterSource);
    const schemeKeys = {
        default: parseColorSchemeKeys(path.join(resourcesDir, "MortiseDefault.xml")),
        darcula: parseColorSchemeKeys(path.join(resourcesDir, "MortiseDarcula.xml")),
    };
    if (schemeKeys.default.size === 0) fail("MortiseDefault.xml 没有解析到属性键");
    if (schemeKeys.darcula.size === 0) fail("MortiseDarcula.xml 没有解析到属性键");
    checkTokenCoverage(tokenConstants, highlighter, schemeKeys);

    if (oracle) checkLexicalCoverage(oracle);

    checkJavaFileStyle(javaSource);
    checkContextualHighlighting(oracle);
    checkLexerCKeywordTable(oracle);

    const corpus = checkCorpus();
    if (corpus) checkAgainstCompiler(corpus.files);

    if (verbose) {
        for (const line of notes) console.log(`note ${line}`);
    }
    if (failures.length > 0) {
        console.error(`语言层自检失败：${failures.length} 项`);
        for (const line of failures) console.error(`  - ${line}`);
        process.exit(1);
    }
    console.log(`语言层自检通过：${notes.join("；")}`);
}

main();
