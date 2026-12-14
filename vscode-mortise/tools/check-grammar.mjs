#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 语法高亮自检
 *
 * 步骤：
 *   1  grammar 声明的保留字 / 基础类型与 mortise-spec.md 的词法表逐字一致（双向：不多不少）；
 *      上下文关键字 transform / convert / move / finally / in 单独成常量核对（只在语法形态
 *      明确的位置高亮，见 §2.3 ）
 *   2  关键字表与 compiler/src/lexer.c 的 mc_keyword_lookup 一致（双向）
 *   3  运算符集合与 compiler/src/lexer.c 的 mc_punct_op_name 对齐：先把每个词法器符号放进上下文
 *      扫一遍（前向：每个符号都有 scope），再从 grammar 的运算符规则反推字面量（反向：多出的符号报错）
 *   4  按 grammar 的 pattern 顺序粗扫描样例，验证词、字面量、注释、泛型、类型后缀的 scope 归属
 *   5  注释 / 字符串 / 字符里的关键字不得被高亮（pattern 顺序回归）
 *   6  样例 ↔ 编译器：keywords 过 `--parse`、showcase 过 `--check`；顺手构建 --elf 并运行
 *   7  package.json / language-configuration.json 清单与样例文件存在性
 *   8  --corpus：拿 compiler/tests 下全部 .mortise 当语料，要求 0 处漏高亮
 *
 * 用法：cd vscode-mortise && node tools/check-grammar.mjs [--corpus]
 */

import { spawnSync } from "node:child_process";
import {
    chmodSync,
    existsSync,
    mkdtempSync,
    readdirSync,
    readFileSync,
    rmSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const specPath = resolve(root, "..", "mortise-spec.md");
const lexerPath = resolve(root, "..", "compiler", "src", "lexer.c");
const compilerPath = resolve(root, "..", "compiler", "build", "mortisec");

const problems = [];
const notes = [];
const fail = (msg) => problems.push(msg);
const note = (msg) => notes.push(msg);

/* ---------- 读取与解析 ---------- */

/* 去掉 // 行注释（字符串外） */
function stripLineComments(text) {
    let out = "";
    let inStr = false;
    for (let i = 0; i < text.length; i++) {
        const c = text[i];
        if (inStr) {
            out += c;
            if (c === "\\") { out += text[++i] ?? ""; continue; }
            if (c === "\"") inStr = false;
            continue;
        }
        if (c === "\"") { inStr = true; out += c; continue; }
        if (c === "/" && text[i + 1] === "/") {
            while (i < text.length && text[i] !== "\n") i++;
            out += "\n";
            continue;
        }
        out += c;
    }
    return out;
}

const readJson = (path) => JSON.parse(stripLineComments(readFileSync(path, "utf8")));

const pkg = readJson(resolve(root, "package.json"));
const langConf = readJson(resolve(root, "language-configuration.json"));
const grammar = readJson(resolve(root, "syntaxes", "mortise.tmLanguage.json"));
const spec = readFileSync(specPath, "utf8");

/* ---------- 规范里的词表 ---------- */

function specKeywords() {
    const section = spec.slice(spec.indexOf("### 2.3 关键字"));
    const open = section.indexOf("```");
    const block = section.slice(open + 3, section.indexOf("```", open + 3));
    return block.split(/\s+/).filter(Boolean).sort();
}

function specTypes() {
    const section = spec.slice(spec.indexOf("### 3.1 基础类型"), spec.indexOf("### 3.2"));
    const names = [...section.matchAll(/^\|\s*`([a-z0-9]+)`\s*\|/gm)].map((m) => m[1]);
    for (const extra of ["uptr", "sptr"]) if (spec.includes(`\`${extra}\``)) names.push(extra);
    return [...new Set(names)].sort();
}

/* ---------- 词法器里的词表 / 运算符表（compiler/src/lexer.c） ---------- */

function lexerKeywords() {
    const src = readFileSync(lexerPath, "utf8");
    const body = src.slice(src.indexOf("mc_keyword_lookup"));
    return [...new Set([...body.matchAll(/\{"([a-z]+)", MTC_KW_/g)].map((m) => m[1]))].sort();
}

function lexerOperators() {
    const src = readFileSync(lexerPath, "utf8");
    const start = src.indexOf("mc_punct_op_name");
    const body = src.slice(start, src.indexOf("mc_keyword_lookup", start));
    return [...new Set([...body.matchAll(/case OP_[A-Z_]+:\s*return\s+"([^"]+)";/g)].map((m) => m[1]))].sort();
}

/* ---------- grammar 里的词 ---------- */

/* 顶层 include 展开成规则表（本项目 grammar 只有一层） */
function allRules() {
    const rules = [];
    for (const entry of grammar.patterns) {
        const group = grammar.repository[entry.include.replace("#", "")];
        if (!group) { note(`grammar 顶层引用了不存在的规则 ${entry.include}`); continue; }
        rules.push(...(group.patterns ?? [group]));
    }
    return rules;
}

/* 所有带正则的规则（含 begin/end 内层），供 Oniguruma 字符类 lint 用 */
function allRuleObjects() {
    const out = [];
    const walk = (rule) => {
        out.push(rule);
        for (const child of rule.patterns ?? []) walk(child);
    };
    for (const entry of Object.values(grammar.repository)) {
        if (entry.patterns) for (const rule of entry.patterns) walk(rule);
        else walk(entry);
    }
    return out;
}

/* 字符类里的裸 `[`：JS 正则当字面量接受，Oniguruma 直接判非法 —— 一条非法正则会让
 * 整份 grammar 编译失败，表现为「全文件都不着色」（真实踩过一次：`[(){}[\];,]`）
 * 这里对每个 match/begin/end 扫一遍，未转义的裸 `[` 报错 */
function lintCharClasses() {
    const bad = [];
    const check = (where, re) => {
        if (!re) return;
        let inClass = false;
        for (let i = 0; i < re.length; i++) {
            const c = re[i];
            if (c === "\\") { i++; continue; }
            if (!inClass) { if (c === "[") inClass = true; continue; }
            if (c === "]") { inClass = false; continue; }
            if (c === "[" && re[i + 1] !== ":") bad.push(`${where}: 字符类里有未转义的 '[' → ${re}`);
        }
    };
    for (const rule of allRuleObjects()) {
        check(rule.name ?? "(无名)", rule.match);
        check(rule.name ?? "(无名)", rule.begin);
        check(rule.name ?? "(无名)", rule.end);
    }
    return bad;
}

/* 从正则里取词：只认 \bword\b 与 \b(?:word|word|...)\b 两种形状
 * 严格解析是必须的 —— 上下文关键字规则带前瞻与字符类（transform <类型> {），宽松提取会把
 * 字符类里的 a-z 当成词，误报「关键字多余」；上下文规则另由 CONTEXTUAL 的存在性检查覆盖 */
function wordsOfScope(prefix) {
    const words = [];
    for (const rule of allRules()) {
        const scope = rule.name ?? "";
        if (!scope.startsWith(prefix) || !rule.match) continue;
        const single = /^\\b([a-z][a-z0-9_]*)\\b$/.exec(rule.match);
        if (single) { words.push(single[1]); continue; }
        const alternation = /^\\b\(\?:([a-z0-9_|]+)\)\\b$/.exec(rule.match);
        if (alternation) words.push(...alternation[1].split("|"));
    }
    return words;
}

/* 正则文本 → 词 token 集合（非字母数字都当分隔符）；用于上下文关键字的存在性检查 */
function wordsOfMatchText(match) {
    /* 先把 \b 去掉（"\btransform\b" 会拼成 btransform），再把其余非字母数字当分隔符 */
    return String(match ?? "").replace(/\\b/g, " ").replace(/[^A-Za-z0-9_]+/g, " ").split(/\s+/).filter(Boolean);
}

const docsDir = resolve(root, "..", "docs");

/* 递归列出目录下全部文件（docs/ 与 compiler/tests 共用） */
function walkFiles(dir) {
    const out = [];
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
        const p = resolve(dir, entry.name);
        if (entry.isDirectory()) out.push(...walkFiles(p));
        else out.push(p);
    }
    return out;
}

const specKw = specKeywords();
const specTy = specTypes();
/* 上下文关键字（§2.3 ）：from / transform / move / iteration / finally / in / require 不在保留字表里，
 * 只在语法形态明确的位置按关键字识别；grammar 用 keyword.control.contextual.mortise 单独高亮
 * （from/transform/iteration 带声明形态前瞻，require 只在泛型参数表里，move 只在 foreach 的 in 之后）；
 * 保留字表与 §2.3 一致 */
const CONTEXTUAL = ["from", "transform", "move", "iteration", "finally", "in", "require"].sort();

const grammarKw = [...new Set([
    /* 上下文关键字规则（finally|in 等简单交替）也落在 keyword.* 前缀下，从保留字集合里剔掉 */
    ...wordsOfScope("keyword.").filter((w) => !CONTEXTUAL.includes(w)),
    ...wordsOfScope("storage.type.class"),
    ...wordsOfScope("storage.modifier"),
    ...wordsOfScope("variable.language"),
    ...wordsOfScope("constant.language"),
])].sort();
const grammarTy = [...new Set(wordsOfScope("storage.type.primitive"))].sort();
const grammarKeywordWords = [...new Set([...grammarKw, ...grammarTy.filter((t) => specKw.includes(t))])].sort();
/* grammarKeywordWords 只含保留字（上下文规则是带前瞻的复杂正则，严格解析只覆盖简单交替形） */
const expectedKw = [...new Set(specKw)].sort();

/* 上下文关键字：在名称以 keyword.control.contextual 开头的规则的正则文本里找词 token */
const contextualRules = allRules().filter((rule) =>
    typeof rule.name === "string" && rule.name.startsWith("keyword.control.contextual") && rule.match);
const contextualTokens = new Set(contextualRules.flatMap((rule) => wordsOfMatchText(rule.match)));
const grammarContextual = [...new Set(CONTEXTUAL.filter((w) => contextualTokens.has(w)))].sort();
const kwOverlap = CONTEXTUAL.filter((w) => specKw.includes(w));
const contextualMissing = CONTEXTUAL.filter((w) => !grammarContextual.includes(w));
const contextualExtra = grammarContextual.filter((w) => !CONTEXTUAL.includes(w));
if (kwOverlap.length) fail(`上下文关键字不能同时是规范 §2.3 的保留字：${kwOverlap.join(" ")}`);
if (contextualMissing.length) fail(`grammar 缺上下文关键字规则：${contextualMissing.join(" ")}`);
if (contextualExtra.length) fail(`grammar 上下文关键字多余：${contextualExtra.join(" ")}`);
for (const word of CONTEXTUAL) {
    const re = new RegExp(`\\b${word}\\b`);
    if (!re.test(spec)) fail(`上下文关键字 ${word} 在 mortise-spec.md 里找不到`);
    const docsHit = existsSync(docsDir) && walkFiles(docsDir).some((f) => f.endsWith(".md") && re.test(readFileSync(f, "utf8")));
    if (!docsHit) fail(`上下文关键字 ${word} 在 docs/ 里找不到`);
}

const missingKw = expectedKw.filter((k) => !grammarKeywordWords.includes(k));
const extraKw = grammarKeywordWords.filter((k) => !expectedKw.includes(k));
const missingTy = specTy.filter((t) => !grammarTy.includes(t));
const extraTy = grammarTy.filter((t) => !specTy.includes(t));
if (missingKw.length) fail(`关键字缺失：${missingKw.join(" ")}`);
if (extraKw.length) fail(`关键字多余（不在 §2.3 保留字表或上下文关键字里）：${extraKw.join(" ")}`);
if (missingTy.length) fail(`基础类型缺失：${missingTy.join(" ")}`);
if (extraTy.length) fail(`基础类型多余（规范 §3.1 没有）：${extraTy.join(" ")}`);
if (!problems.length) note(`规范保留字 ${specKw.length} 个、上下文关键字 ${CONTEXTUAL.length} 个（${CONTEXTUAL.join(" ")}）、基础类型 ${specTy.length} 个，grammar 双向一致`);

/* new 之后的基础类型排除列表必须与规范 §3.1 同步（new s32 会把 s32 染成类型名） */
{
    const rule = grammar.repository.instantiations.patterns.find((r) => typeof r.match === "string" && r.match.includes("(?!"));
    const neg = rule?.match.match(/\(\?!\(\?:([a-z0-9|]+)\)\\b\)/);
    if (!rule) fail("instantiations 缺少排除基础类型的 new 规则");
    else if (!neg) fail("new 基础类型负向断言写法变了，check-grammar.mjs 需要同步");
    else {
        const list = neg[1].split("|").sort();
        if (list.length !== specTy.length || list.some((t, i) => t !== specTy[i])) {
            fail(`new 基础类型负向断言与规范 §3.1 不一致：${list.join(" ")}`);
        }
    }
}

/* ---------- 词法器 ↔ 规范 ---------- */

let lexerOps = null;
if (existsSync(lexerPath)) {
    const lexerKw = lexerKeywords();
    const lexerOpList = lexerOperators();
    lexerOps = new Set(lexerOpList);
    if (lexerKw.length !== specKw.length || lexerKw.some((k, i) => k !== specKw[i])) {
        fail(`lexer.c 关键字表与规范 §2.3 不一致：lexer ${lexerKw.length} 个 / 规范 ${specKw.length} 个`);
    }
    if (!lexerOpList.length) fail("lexer.c 里没解析到 mc_punct_op_name 的符号，检查解析逻辑");
    note(`lexer.c：关键字 ${lexerKw.length} 个、运算符/标点符号 ${lexerOpList.length} 个（解析成功）`);
} else {
    note("未找到 compiler/src/lexer.c，跳过词法器词表/运算符对齐");
}

/* ---------- 按 pattern 顺序粗扫描（模拟 TextMate：同位置先声明规则生效，支持捕获组与嵌套 begin/end） ---------- */

const captureScopes = (m, captures, out) => {
    if (!captures || !m.indices) return;
    for (const [key, cap] of Object.entries(captures)) {
        if (!cap || !cap.name) continue;
        const range = m.indices[Number(key)];
        if (!range) continue;
        out.push({ start: range[0], end: range[1], scope: cap.name });
    }
};

function compilePatterns(refs, depth = 0) {
    const rules = [];
    for (const ref of refs ?? []) {
        if (ref.include) {
            if (depth >= 8) continue;
            const entry = grammar.repository[ref.include.slice(1)];
            if (!entry) { note(`grammar 引用了不存在的规则 ${ref.include}`); continue; }
            rules.push(...compilePatterns(entry.patterns ?? [entry], depth + 1));
            continue;
        }
        rules.push(...compileRule(ref, depth));
    }
    return rules;
}

function compileRule(rule, depth) {
    if (rule.match) {
        return [{
            kind: "match",
            scope: rule.name ?? null,
            captures: rule.captures ?? null,
            re: new RegExp(rule.match, "ymd"),
        }];
    }
    if (rule.begin && rule.end) {
        return [{
            kind: "span",
            scope: rule.name ?? null,
            beginCaptures: rule.beginCaptures ?? null,
            endCaptures: rule.endCaptures ?? null,
            begin: new RegExp(rule.begin, "ymd"),
            end: new RegExp(rule.end, "gmd"),
            patterns: compilePatterns(rule.patterns, depth + 1),
        }];
    }
    return [];
}

const compiledTop = compilePatterns(grammar.patterns);

function scanRange(src, start, end, rules, spans) {
    let i = start;
    while (i < end) {
        let hit = null;
        for (const rule of rules) {
            if (rule.kind === "match") {
                rule.re.lastIndex = i;
                const m = rule.re.exec(src);
                if (m) { hit = { rule, m, matchEnd: i + m[0].length }; break; }
            } else {
                rule.begin.lastIndex = i;
                const b = rule.begin.exec(src);
                if (!b) continue;
                const contentStart = i + b[0].length;
                rule.end.lastIndex = contentStart;
                const e = rule.end.exec(src);
                hit = {
                    rule, b, matchEnd: e ? e.index + e[0].length : src.length,
                    contentStart, contentEnd: e ? e.index : src.length, e,
                };
                break;
            }
        }
        if (!hit) { i++; continue; }
        const { rule } = hit;
        if (rule.kind === "match") {
            if (rule.scope) spans.push({ start: i, end: hit.matchEnd, scope: rule.scope });
            else captureScopes(hit.m, rule.captures, spans);
            i = Math.max(hit.matchEnd, i + 1);
        } else {
            if (rule.scope) {
                spans.push({ start: i, end: hit.matchEnd, scope: rule.scope });
            } else {
                captureScopes(hit.b, rule.beginCaptures, spans);
                scanRange(src, hit.contentStart, hit.contentEnd, rule.patterns, spans);
                if (hit.e) captureScopes(hit.e, rule.endCaptures, spans);
            }
            i = Math.max(hit.matchEnd, i + 1);
        }
    }
}

function scan(src) {
    const spans = [];
    scanRange(src, 0, src.length, compiledTop, spans);
    spans.sort((a, b) => a.start - b.start || a.end - b.end);
    return spans;
}

/* 位置 → span，二分（span 按 start 递增，本 grammar 的 span 互不重叠） */
function spanAt(spans, pos) {
    let lo = 0, hi = spans.length - 1, hit = null;
    while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        if (spans[mid].start <= pos) { hit = spans[mid]; lo = mid + 1; } else hi = mid - 1;
    }
    return hit && pos < hit.end ? hit : null;
}

/* ---------- 回归用例 ---------- */

const KEYWORD_SCOPES = /^(keyword\.|storage\.type\.(class|primitive)\.|storage\.modifier\.|variable\.language\.|constant\.language\.)/;
const SKIP_SCOPES = /^(comment\.|string\.|constant\.character\.)/;

function expectScope(text, find, wanted, why) {
    const at = text.indexOf(find);
    if (at < 0) { fail(`回归用例构造错误：${JSON.stringify(text)} 里没有 ${JSON.stringify(find)}`); return; }
    const span = spanAt(scan(text), at);
    if (!span || !wanted.test(span.scope)) {
        fail(`${why ?? "scope"}：${JSON.stringify(text)} 的 ${JSON.stringify(find)} 落在 ${span ? span.scope : "无 scope"}，期望 ${wanted}`);
    }
}

/* 不应被当成关键字高亮（上下文关键字作普通标识符 / 声明形态不成立时） */
function expectNotKeyword(text, find, why) {
    const at = text.indexOf(find);
    if (at < 0) { fail(`回归用例构造错误：${JSON.stringify(text)} 里没有 ${JSON.stringify(find)}`); return; }
    const span = spanAt(scan(text), at);
    if (span && /^keyword\./.test(span.scope)) {
        fail(`${why}：${JSON.stringify(text)} 的 ${JSON.stringify(find)} 落在 ${span.scope}，不应高亮成关键字`);
    }
}

/* 注释：文档注释与块注释分开；三个字符的空块注释仍按普通块注释处理 */
expectScope("/** 文档 */", "/**", /^comment\.block\.documentation/, "文档注释");
expectScope("/****/", "/***", /^comment\.block\.documentation/, "文档注释（/****/）");
expectScope("/* 普通 */", "/*", /^comment\.block\.mortise$/, "块注释");
expectScope("/**/", "/**", /^comment\.block\.mortise$/, "空块注释");
expectScope("// 行注释", "//", /^comment\.line\.double-slash/, "行注释");

/* 转义：与 lexer.c 的 lex_escape 一致 */
{
    const escape = allRuleObjects().find((r) => r.name === "constant.character.escape.mortise");
    if (!escape) fail("grammar 缺少 constant.character.escape.mortise 规则");
    else {
        const re = new RegExp(`^(?:${escape.match})$`);
        for (const ok of ["\\n", "\\r", "\\t", "\\0", "\\\\", "\\'", "\\\"", "\\x4", "\\x41"]) {
            if (!re.test(ok)) fail(`转义：lexer.c 支持的 ${JSON.stringify(ok)} grammar 没匹配`);
        }
        for (const bad of ["\\x", "\\x123", "\\q"]) {
            if (re.test(bad)) fail(`转义：${JSON.stringify(bad)} 不在 lexer.c 的转义集合内，却匹配了`);
        }
    }
}

/* 冒号：case 标签与三元表达式都要单独 scope */
expectScope("case 1: break;", ":", /^punctuation\.separator\.colon/, "case 的冒号");
expectScope("a ? b : c", ":", /^punctuation\.separator\.colon/, "三元的冒号");
expectScope("a ? b : c", "?", /^keyword\.operator/, "三元的问号");
expectScope("Sized::size", "::", /^punctuation\.separator\.namespace/, "命名空间分隔符");
expectScope("foreach (s32 x in xs) {", "in", /^keyword\.control\.contextual\.mortise$/, "foreach 的 in");
expectScope("try { } finally { }", "finally", /^keyword\.control\.contextual\.mortise$/, "finally");
expectScope("try { } finally { }", "try", /^keyword\.control\.mortise$/, "try");

/* 上下文关键字：from / transform / iteration 只在声明形态、move 只在 foreach 的 in 之后 */
expectScope("transform s32 { return 1; }", "transform", /^keyword\.control\.contextual\.mortise$/, "transform 声明");
expectScope("public transform String { return this.s; }", "transform", /^keyword\.control\.contextual\.mortise$/, "带修饰符的 transform 声明");
expectScope("transform char[] { return this.text; }", "transform", /^keyword\.control\.contextual\.mortise$/, "transform 的数组目标类型");
expectScope("from char[] v { construct v; }", "from", /^keyword\.control\.contextual\.mortise$/, "from 声明");
expectScope("public from s32 v { construct v; }", "from", /^keyword\.control\.contextual\.mortise$/, "带修饰符的 from 声明");
expectScope("iteration s32 { return this.vs; }", "iteration", /^keyword\.control\.contextual\.mortise$/, "iteration 实现体声明");
expectScope("iteration s32;", "iteration", /^keyword\.control\.contextual\.mortise$/, "iteration 纯声明");
expectScope("override iteration s32 { return this.vs; }", "iteration", /^keyword\.control\.contextual\.mortise$/, "override iteration 声明");
expectScope("foreach (String s in move items) { }", "move", /^keyword\.control\.contextual\.mortise$/, "foreach 的 move");
expectScope("foreach (String s in move this.items) { }", "move", /^keyword\.control\.contextual\.mortise$/, "move 的 this 成员 place");
expectScope("foreach (String s in move *p) { }", "move", /^keyword\.control\.contextual\.mortise$/, "move 的解引用 place");
expectNotKeyword("s32 transform = 1;", "transform", "transform 作变量名");
expectNotKeyword("s32 from = 1;", "from", "from 作变量名");
expectNotKeyword("s32 iteration = 1;", "iteration", "iteration 作变量名");
expectNotKeyword("s32 transform(s32 x) { return x; }", "transform", "transform 作方法名");
expectNotKeyword("s32 from(s32 x) { return x; }", "from", "from 作方法名");
expectNotKeyword("foreach (String s in move) { }", "move", "move 作集合变量名");
expectNotKeyword("move(items);", "move", "move(...) 调用");
/* convert 自起不再是关键字（旧写法解析错误，也不应高亮） */
expectNotKeyword("convert s32 n { construct n; }", "convert", "convert 旧写法");

/* 类型后缀：[ ] 数组、* * 二级指针、.** import 通配符 */
expectScope("char[] text;", "[]", /^punctuation\.definition\.array/, "char[] 数组后缀");
expectScope("s32[] nums;", "[]", /^punctuation\.definition\.array/, "s32[] 数组后缀");
expectScope("char** argv", "**", /^storage\.modifier\.pointer/, "char** 二级指针");
expectScope("import tenon.system.**;", "**", /^punctuation\.definition\.wildcard/, "import 的 .** 通配符");
expectScope("import tenon.system.**;", ".", /^punctuation\.accessor/, "import 通配符的点号");
expectScope("a[i] = 0;", "[", /^punctuation\.section/, "数组下标不是类型后缀");

/* 泛型：声明头 / 类型参数 / 尖括号 / new 类型实参 */
expectScope("class Box<T> {", "Box", /^entity\.name\.type\.mortise$/, "泛型类名");
expectScope("class Box<T> {", "T", /^entity\.name\.type\.parameter\.mortise$/, "类型参数");
expectScope("class Box<T> {", "<", /^punctuation\.definition\.generic\.begin/, "泛型声明左尖括号");
expectScope("class Box<T> {", ">", /^punctuation\.definition\.generic\.end/, "泛型声明右尖括号");
expectScope("interface Sized<T> {", "Sized", /^entity\.name\.type\.mortise$/, "泛型接口名");
expectScope("copy class Box<T> {", "Box", /^entity\.name\.type\.mortise$/, "copy class 泛型类名");
expectScope("class Box<T extends Base> {", "extends", /^keyword\.other/, "泛型上界的 extends");
expectScope("new Box<s32>(5)", "Box", /^entity\.name\.type\.mortise$/, "new 的类型名");
expectScope("new Box<s32>(5)", "s32", /^storage\.type\.primitive/, "new 的类型实参");
expectScope("new Box<s32>(5)", "<", /^punctuation\.definition\.generic\.begin/, "new 的左尖括号");
expectScope("new Box<s32>(5)", ">", /^punctuation\.definition\.generic\.end/, "new 的右尖括号");

/* 比较表达式不得被当成泛型着色 */
for (const [text, symbol] of [["if (a < b) { }", "<"], ["if (x < y) { }", "<"], ["a < b > c", "<"], ["a < b > c", ">"], ["if (x > y) { }", ">"]]) {
    const at = text.indexOf(symbol);
    const span = spanAt(scan(text), at);
    if (!span || !/^keyword\.operator/.test(span.scope)) {
        fail(`比较表达式误判：${JSON.stringify(text)} 的 ${symbol} 落在 ${span ? span.scope : "无 scope"}，期望 keyword.operator`);
    }
    if (span && /generic|entity\.name\.type/.test(span.scope)) fail(`比较表达式被当成泛型：${JSON.stringify(text)}`);
}

/* 运算符全覆盖：每个词法器符号放进一个最小上下文，要求恰好一个 span 且 scope 正确 */
function lexerOpCases() {
    const cases = [
        [";", "a;"], [",", "f(1, 2)"], [".", "a . b"], [":", "a : b"], ["?", "a ? b"],
        ["{", "f() {"], ["}", "f() { }"], ["(", "f("], [")", "f()"], ["[", "a["], ["]", "a[0]"],
        ["::", "a::b"], ["...", "catch (...)"],
        ["*", "a * b"], ["&", "a & b"], ["|", "a | b"], ["^", "a ^ b"], ["~", "~a"],
        ["<<", "a << b"], [">>", "a >> b"], ["+", "a + b"], ["-", "a - b"],
        ["==", "a == b"], ["!=", "a != b"], ["<", "a < b"], [">", "a > b"],
        ["<=", "a <= b"], [">=", "a >= b"], ["&&", "a && b"], ["||", "a || b"], ["!", "!a"],
        ["++", "a++"], ["--", "a--"], ["=", "a = b"],
        ["+=", "a += b"], ["-=", "a -= b"], ["*=", "a *= b"], ["/=", "a /= b"], ["%=", "a %= b"],
        ["&=", "a &= b"], ["|=", "a |= b"], ["^=", "a ^= b"], ["<<=", "a <<= b"], [">>=", "a >>= b"],
        ["%", "a % b"], ["/", "a / b"],
    ];
    return cases.map(([symbol, text]) => ({ symbol, text, at: text.indexOf(symbol) }));
}

const OP_PUNCT = new Set([";", ",", "(", ")", "{", "}", "[", "]"]);
function expectedOpScope(sym) {
    if (sym === "...") return /^punctuation\.definition\.ellipsis/;
    if (sym === "::") return /^punctuation\.separator\.namespace/;
    if (sym === ".") return /^punctuation\.accessor/;
    if (sym === ":") return /^punctuation\.separator\.colon/;
    if (OP_PUNCT.has(sym)) return /^punctuation\.section/;
    if (/^(=|\+=|-=|\*=|\/=|%=|&=|\|=|\^=|<<=|>>=)$/.test(sym)) return /^keyword\.operator\.assignment/;
    return /^keyword\.operator\.mortise$/;
}

/* 前向：词法器每个符号都要在 grammar 里着色 */
const opCases = lexerOpCases();
if (lexerOps) {
    const covered = new Set(opCases.map((c) => c.symbol));
    for (const sym of lexerOps) {
        if (!covered.has(sym)) fail(`运算符前向检查缺少用例：词法器符号 ${JSON.stringify(sym)}`);
    }
    for (const sym of covered) {
        if (!lexerOps.has(sym)) fail(`运算符前向检查里有多余符号：${JSON.stringify(sym)} 不在 mc_punct_op_name 里`);
    }
}
for (const { symbol, text, at } of opCases) {
    if (at < 0) { fail(`运算符用例构造错误：${JSON.stringify(text)} 里没有 ${JSON.stringify(symbol)}`); continue; }
    const span = spanAt(scan(text), at);
    const want = expectedOpScope(symbol);
    if (!span || !want.test(span.scope)) {
        fail(`运算符 ${JSON.stringify(symbol)} 在 ${JSON.stringify(text)} 里落在 ${span ? span.scope : "无 scope"}，期望 ${want}`);
        continue;
    }
    if (span.start !== at || span.end !== at + symbol.length) {
        fail(`运算符 ${JSON.stringify(symbol)} 的 span 长度不对：${JSON.stringify(text.slice(span.start, span.end))}`);
    }
}

/* 反向：grammar 的运算符规则里出现的符号，必须在词法器集合内（=== / !== 这类会在这一步暴露） */
function splitAlternatives(re) {
    const parts = [];
    let cur = "";
    let inClass = false;
    for (let i = 0; i < re.length; i++) {
        const c = re[i];
        if (c === "\\") { cur += c + (re[++i] ?? ""); continue; }
        if (inClass) { cur += c; if (c === "]") inClass = false; continue; }
        if (c === "[") { inClass = true; cur += c; continue; }
        if (c === "|") { parts.push(cur); cur = ""; continue; }
        cur += c;
    }
    parts.push(cur);
    return parts;
}

/* 把只由「转义字面量 / 字符类」组成的运算符正则展开成符号串；遇到其它结构返回 null */
function literalAlternatives(re) {
    const out = [];
    for (const alt of splitAlternatives(re)) {
        if (alt.startsWith("[") && alt.endsWith("]")) {
            const body = alt.slice(1, -1);
            for (let i = 0; i < body.length;) {
                if (body[i] === "\\") { out.push(body[i + 1]); i += 2; continue; }
                if (body[i + 1] === "-") return null;   /* 范围不支持：返回 null 落回逐字检查 */
                out.push(body[i]);
                i++;
            }
            continue;
        }
        let lit = "";
        for (let i = 0; i < alt.length;) {
            if (alt[i] === "\\") {
                const d = alt[i + 1];
                if ("dwsbDWSB".includes(d) || d === "x") return null;
                lit += d; i += 2; continue;
            }
            if ("[](){}.*+?^$".includes(alt[i])) return null;
            lit += alt[i]; i++;
        }
        out.push(lit);
    }
    return out;
}

if (lexerOps) {
    const seen = new Set();
    for (const rule of grammar.repository.operators.patterns) {
        const lits = literalAlternatives(rule.match);
        if (!lits) { fail(`运算符规则写法太复杂，无法反查符号：${rule.match}`); continue; }
        for (const sym of lits) {
            seen.add(sym);
            if (!lexerOps.has(sym)) fail(`grammar 运算符 ${JSON.stringify(sym)} 不在 lexer.c 的 mc_punct_op_name 里`);
        }
    }
    for (const sym of seen) {
        if (!opCases.some((c) => c.symbol === sym)) fail(`grammar 运算符 ${JSON.stringify(sym)} 没有前向用例覆盖`);
    }
    note(`运算符对齐：词法器 ${lexerOps.size} 个符号，grammar 反查 ${seen.size} 个，两个方向一致`);
}

/* ---------- 粗扫描样例 ---------- */

function checkSample(name) {
    const path = resolve(root, "samples", name);
    const src = readFileSync(path, "utf8");
    const spans = scan(src);
    const covered = new Set();

    for (const word of [...specKw, ...specTy, ...CONTEXTUAL]) {
        for (const m of src.matchAll(new RegExp(`\\b${word}\\b`, "g"))) {
            const at = m.index;
            const span = spanAt(spans, at);
            if (span && SKIP_SCOPES.test(span.scope)) continue;          /* 注释/字符串里出现：不算高亮 */
            if (!span || !KEYWORD_SCOPES.test(span.scope)) {
                fail(`${path}: 词 ${word} 未按关键字高亮（位置 ${at}，scope ${span ? span.scope : "无"}）`);
                continue;
            }
            covered.add(word);
        }
    }

    /* 顺序回归：注释/字符串/字符里的关键字必须整体落在 SKIP scope 内 */
    for (const t of [
        { text: "// class interface enum override", scope: /^comment\./ },
        { text: "/* s32 f64 true null */", scope: /^comment\./ },
        { text: "/** class s32 true null */", scope: /^comment\.block\.documentation/ },
        { text: "\"class s32 true\"", scope: /^string\./ },
        { text: "'x'", scope: /^string\./ },
    ]) {
        const sp = scan(t.text).find((s) => s.start === 0);
        if (!sp || !t.scope.test(sp.scope)) {
            fail(`顺序回归：${JSON.stringify(t.text)} 落在 ${sp ? sp.scope : "无"}，期望 ${t.scope}`);
        }
    }

    /* 字面量识别抽样 */
    for (const [text, re] of [
        ["\"hello\"", /^string\.quoted\.double/],
        ["'a'", /^string\.quoted\.single/],
        ["0xFF", /^constant\.numeric\.hex/],
        ["0b1010", /^constant\.numeric\.binary/],
        ["3.14", /^constant\.numeric\.float/],
        ["1e10", /^constant\.numeric\.float/],
        ["1.5e-3", /^constant\.numeric\.float/],
        ["42", /^constant\.numeric\.integer/],
        ["// x", /^comment\.line/],
        ["@Getter", /^storage\.type\.annotation/],
    ]) {
        const sp = scan(text).find((s) => s.start === 0);
        if (!sp || !re.test(sp.scope)) fail(`字面量识别：${JSON.stringify(text)} 落在 ${sp ? sp.scope : "无"}`);
    }
    return { spans: spans.length, covered };
}

const sampleNames = ["keywords.mortise", "showcase.mortise"];
const coveredAll = new Set();
let spanTotal = 0;
for (const name of sampleNames) {
    const path = resolve(root, "samples", name);
    if (!existsSync(path)) { fail(`样例缺失：samples/${name}`); continue; }
    const r = checkSample(name);
    spanTotal += r.spans;
    for (const w of r.covered) coveredAll.add(w);

    /* keywords 样例自己必须覆盖全部词表（README/自检都按这个说法） */
    if (name === "keywords.mortise") {
        const missing = [...specKw, ...specTy].filter((w) => !r.covered.has(w));
        if (missing.length) fail(`samples/keywords.mortise 未覆盖：${missing.join(" ")}`);
    }
}

const uncovered = [...specKw, ...specTy].filter((w) => !coveredAll.has(w));
if (uncovered.length) fail(`样例未覆盖的词：${uncovered.join(" ")}`);
if (!problems.length) note(`样例覆盖全部词表，扫描 span ${spanTotal} 个`);

/* ---------- 样例 ↔ 编译器 ---------- */

function runCompiler(args) {
    return spawnSync(compilerPath, args, {
        cwd: resolve(root, ".."),
        encoding: "utf8",
        timeout: 120000,
        maxBuffer: 32 * 1024 * 1024,
    });
}

if (!existsSync(compilerPath)) {
    note(`未找到编译器 ${compilerPath}，跳过样例编译验证`);
} else {
    const cases = [
        { name: "keywords.mortise", mode: "--parse" },
        { name: "showcase.mortise", mode: "--check" },
    ];
    for (const { name, mode } of cases) {
        const file = resolve(root, "samples", name);
        const r = runCompiler([mode, file]);
        if (r.error) {
            fail(`${name} ${mode} 运行失败：${r.error.message}`);
        } else if (r.status !== 0) {
            const detail = `${r.stderr ?? ""}${r.stdout ?? ""}`.trim().split("\n").slice(0, 4).join(" | ");
            fail(`${name} 未通过 mortisec ${mode}（退出码 ${r.status}）：${detail}`);
        }
    }
    if (!problems.length) note("样例 ↔ 编译器：keywords 通过 --parse，showcase 通过 --check");

    /* 顺手构建 --elf 并运行：验证 showcase 是能跑的完整程序 */
    let dir = null;
    try { dir = mkdtempSync(join(tmpdir(), "mortise-grammar-")); } catch { /* 平台无临时目录 */ }
    if (!dir) {
        note("无法创建临时目录，跳过 showcase --elf 构建运行验证");
    } else {
        try {
            const elf = join(dir, "showcase.elf");
            const b = runCompiler(["--elf", resolve(root, "samples", "showcase.mortise"), "-o", elf]);
            if (b.status !== 0 || !existsSync(elf)) {
                fail(`showcase 未通过 mortisec --elf 构建（退出码 ${b.status}）：${(b.stderr ?? "").trim().slice(0, 300)}`);
            } else {
                chmodSync(elf, 0o755);
                const run = spawnSync(elf, [], { timeout: 30000 });
                if (run.status !== 0) fail(`showcase 构建后运行退出码 ${run.status}，期望 0`);
                else note("样例 ↔ 编译器：showcase 通过 --elf 构建并运行（退出码 0）");
            }
        } finally {
            rmSync(dir, { recursive: true, force: true });
        }
    }
}

/* ---------- Oniguruma 兼容性 lint ---------- */

for (const msg of lintCharClasses()) fail(`正则写法：${msg}`);
if (!problems.length) note("正则字符类写法通过 Oniguruma 兼容检查");

/* ---------- 清单自检 ---------- */

if (pkg.contributes.languages[0].id !== "mortise") fail("package.json 语言 id 不是 mortise");
if (grammar.scopeName !== "source.mortise") fail("scopeName 不是 source.mortise");
if (!pkg.contributes.grammars[0].path.endsWith("mortise.tmLanguage.json")) fail("grammar 路径不对");
for (const ext of [".mortise", ".mor"]) {
    if (!pkg.contributes.languages[0].extensions.includes(ext)) fail(`package.json 缺扩展名 ${ext}`);
}
if (langConf.comments.lineComment !== "//" || langConf.comments.blockComment[0] !== "/*") {
    fail("注释配置与规范 §2.1 不一致");
}
for (const file of [
    pkg.contributes.languages[0].configuration,
    pkg.contributes.grammars[0].path,
]) {
    if (!existsSync(resolve(root, file))) fail(`清单引用的文件不存在：${file}`);
}
if (!problems.length) note("package.json / language-configuration.json / grammar 清单一致");

/* ---------- 语料扫描（--corpus：拿编译器全部用例当输入） ---------- */

if (process.argv.includes("--corpus")) {
    const testsDir = resolve(root, "..", "compiler", "tests");
    if (!existsSync(testsDir)) {
        note("语料目录不存在，跳过 --corpus");
    } else {
        const files = walkFiles(testsDir).filter((f) => f.endsWith(".mortise"));
        let bad = 0, spanCount = 0;
        for (const file of files) {
            const src = readFileSync(file, "utf8");
            const spans = scan(src);
            spanCount += spans.length;
            for (const word of [...specKw, ...specTy, ...CONTEXTUAL]) {
                for (const m of src.matchAll(new RegExp(`\\b${word}\\b`, "g"))) {
                    const span = spanAt(spans, m.index);
                    if (span && SKIP_SCOPES.test(span.scope)) continue;
                    if (!span || !KEYWORD_SCOPES.test(span.scope)) {
                        bad++;
                        if (bad <= 5) fail(`语料 ${file.slice(testsDir.length + 1)}：词 ${word} 未按关键字高亮`);
                    }
                }
            }
        }
        note(`语料扫描：${files.length} 个用例、${spanCount} 个 span，未高亮词 ${bad} 处`);
    }
}

/* ---------- 输出 ---------- */

for (const n of notes) console.log(`· ${n}`);
if (problems.length) {
    for (const p of problems) console.log(`错误：${p}`);
    console.log(`语法高亮自检失败：${problems.length} 项`);
    process.exit(1);
}
console.log("语法高亮自检通过");
