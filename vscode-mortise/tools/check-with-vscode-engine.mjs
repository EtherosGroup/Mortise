#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 用 VS Code 自带的 TextMate + Oniguruma 引擎验证 grammar
 *
 * 为什么需要它：JS 正则与 Oniguruma 不等价 —— 一条 Oniguruma 判非法的正则会让**整份 grammar**
 * 编译失败，症状是「全文件都不着色」，而只按 JS 正则模拟的自检看不出来（真实踩过：`[(){}[\];,]`）
 *
 * 引擎从 VS Code 安装目录的 `node_modules.asar` 里就地抽出（不联网、不装依赖），
 * 找不到 VS Code 时打印「跳过」并以 0 退出
 *
 * 检查内容：样例 + 语料的关键字覆盖（--corpus）、以及一组高亮回归
 * （文档注释 / 冒号 / 数组后缀 / 二级指针 / import 通配符 / 泛型 / 比较表达式 / 运算符全覆盖）
 *
 * 用法：node tools/check-with-vscode-engine.mjs [--corpus]
 */

import { createRequire } from "node:module";
import { existsSync, mkdirSync, readFileSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);

/* ---------- 定位 VS Code 的引擎 ---------- */

const APP_CANDIDATES = [
    "/usr/share/code/resources/app",
    "/usr/lib/code/resources/app",
    "/opt/visual-studio-code/resources/app",
    join(process.env.HOME ?? "", ".local/share/code/resources/app"),
    "/Applications/Visual Studio Code.app/Contents/Resources/app",
];

function findEngine() {
    for (const app of APP_CANDIDATES) {
        const asar = join(app, "node_modules.asar");
        if (existsSync(asar)) return { app, asar };
    }
    return null;
}

/* asar：头 16 字节里第 2 个 uint32 是 pickle 大小，JSON 从 offset 16 开始，内容基址 8 + pickle */
function extractFromAsar(asarPath, wanted, outDir) {
    const data = readFileSync(asarPath);
    const pickleSize = data.readUInt32LE(4);
    const jsonLen = data.readUInt32LE(12);
    const tree = JSON.parse(data.subarray(16, 16 + jsonLen).toString("utf8"));
    const base = 8 + pickleSize;
    const found = [];
    const walk = (node, prefix) => {
        for (const [name, child] of Object.entries(node.files ?? {})) {
            const p = `${prefix}/${name}`;
            if (child.files) { walk(child, p); continue; }
            if (!wanted.some((w) => p.includes(w))) continue;
            if (typeof child.offset !== "string") continue;   /* unpacked：另有目录 */
            const dest = join(outDir, p.replace(/^\//, ""));
            mkdirSync(dirname(dest), { recursive: true });
            writeFileSync(dest, data.subarray(base + Number(child.offset), base + Number(child.offset) + child.size));
            found.push(dest);
        }
    };
    walk(tree, "");
    return found;
}

const engine = findEngine();
if (!engine) {
    console.log("跳过：未找到 VS Code 安装目录（node_modules.asar）");
    process.exit(0);
}

const work = "/tmp/mortise-grammar-engine";
rmSync(work, { recursive: true, force: true });
mkdirSync(work, { recursive: true });
const files = extractFromAsar(engine.asar, ["vscode-textmate/release/main.js", "vscode-oniguruma/release/main.js"], work);
if (files.length < 2) {
    console.log(`跳过：asar 里没有完整引擎（找到 ${files.length} 个文件）`);
    process.exit(0);
}
const wasmPath = [
    join(engine.app, "node_modules.asar.unpacked/vscode-oniguruma/release/onig.wasm"),
    join(work, "vscode-oniguruma/release/onig.wasm"),
].find((p) => existsSync(p));
if (!wasmPath) {
    console.log("跳过：找不到 onig.wasm");
    process.exit(0);
}

const vsctm = require(join(work, "vscode-textmate/release/main.js"));
const onig = require(join(work, "vscode-oniguruma/release/main.js"));

/* ---------- 规范词表 ---------- */

const spec = readFileSync(resolve(root, "..", "mortise-spec.md"), "utf8");
const kwSection = spec.slice(spec.indexOf("### 2.3 关键字"));
const specKw = kwSection
    .slice(kwSection.indexOf("```") + 3, kwSection.indexOf("```", kwSection.indexOf("```") + 3))
    .split(/\s+/).filter(Boolean);
const tySection = spec.slice(spec.indexOf("### 3.1 基础类型"), spec.indexOf("### 3.2"));
const specTy = [...new Set([...tySection.matchAll(/^\|\s*`([a-z0-9]+)`\s*\|/gm)].map((m) => m[1]).concat(["uptr", "sptr"]))];

/* 上下文关键字：§2.3 保留字表漏收，但 §11（foreach ... in ...）/§12（finally）与 docs/04 有语法；
 * grammar 用 keyword.control.contextual.mortise 单独高亮（与 check-grammar.mjs 的 CONTEXTUAL 一致） */
const CONTEXTUAL = ["finally", "in"];

/* ---------- 加载 grammar ---------- */

const GRAMMAR = resolve(root, "syntaxes/mortise.tmLanguage.json");
const KEYWORD = /^(keyword|storage\.type|storage\.modifier|constant\.language|variable\.language)/;
const SKIP = /^(comment|string|constant\.character)/;

const wasm = readFileSync(wasmPath);
await onig.loadWASM(wasm.buffer.slice(wasm.byteOffset, wasm.byteOffset + wasm.byteLength));
const registry = new vsctm.Registry({
    onigLib: Promise.resolve({
        createOnigScanner: (patterns) => new onig.OnigScanner(patterns),
        createOnigString: (s) => new onig.OnigString(s),
    }),
    loadGrammar: async () => vsctm.parseRawGrammar(readFileSync(GRAMMAR, "utf8"), GRAMMAR),
});
const grammar = await registry.loadGrammar("source.mortise");
if (!grammar) {
    console.log("错误：grammar 加载失败");
    process.exit(1);
}

/* ---------- 分词 ---------- */

function tokenizeText(text) {
    const lines = text.split("\n");
    const starts = [];
    let at = 0;
    for (const line of lines) { starts.push(at); at += line.length + 1; }
    const spans = [];
    let stack = vsctm.INITIAL;
    lines.forEach((line, i) => {
        const r = grammar.tokenizeLine(line, stack);
        stack = r.ruleStack;
        for (const t of r.tokens) spans.push({ start: starts[i] + t.startIndex, end: starts[i] + t.endIndex, scopes: t.scopes.slice(1) });
    });
    return { text, spans };
}

function tokenize(path) {
    return tokenizeText(readFileSync(path, "utf8"));
}

function spanAt(spans, pos) {
    let lo = 0, hi = spans.length - 1, hit = null;
    while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        if (spans[mid].start <= pos) { hit = spans[mid]; lo = mid + 1; } else hi = mid - 1;
    }
    return hit && pos < hit.end ? hit : null;
}

const problems = [];
const note = (msg) => console.log(`· ${msg}`);

/* ---------- 一段文本里的 scope 断言 ---------- */

function expectScope(text, find, wanted, why, opts = {}) {
    const at = text.indexOf(find);
    if (at < 0) { problems.push(`回归用例构造错误：${JSON.stringify(text)} 里没有 ${JSON.stringify(find)}`); return; }
    const span = spanAt(tokenizeText(text).spans, at);
    const scope = span ? span.scopes.join(" ") : "";
    if (!span || !wanted.test(scope)) {
        problems.push(`${why ?? "scope"}：${JSON.stringify(text)} 的 ${JSON.stringify(find)} 落在 ${scope || "(无 scope)"}，期望 ${wanted}`);
        return;
    }
    if (opts.exact && (span.start !== at || span.end !== at + find.length)) {
        problems.push(`${why ?? "scope"}：${JSON.stringify(text)} 的 ${JSON.stringify(find)} span 长度不对（${JSON.stringify(text.slice(span.start, span.end))}）`);
    }
}

function expectNotScope(text, find, unwanted, why) {
    const at = text.indexOf(find);
    if (at < 0) { problems.push(`回归用例构造错误：${JSON.stringify(text)} 里没有 ${JSON.stringify(find)}`); return; }
    const span = spanAt(tokenizeText(text).spans, at);
    const scope = span ? span.scopes.join(" ") : "";
    if (unwanted.test(scope)) problems.push(`${why ?? "scope"}：${JSON.stringify(text)} 的 ${JSON.stringify(find)} 落在 ${scope}，不应出现 ${unwanted}`);
}

/* 注释：文档注释与块注释分开；空块注释仍按块注释处理 */
expectScope("/** 文档 */", "/**", /^comment\.block\.documentation\.mortise$/, "文档注释");
expectScope("/****/", "/***", /^comment\.block\.documentation\.mortise$/, "文档注释（/****/）");
expectScope("/* 普通 */", "/*", /^comment\.block\.mortise$/, "块注释");
expectScope("/**/", "/**", /^comment\.block\.mortise$/, "空块注释");
expectScope("// 行注释", "//", /^comment\.line\.double-slash\.mortise$/, "行注释");
expectScope("/** class s32 */", "class", /^comment\./, "文档注释里的关键字不单独着色");
expectScope("\"class s32\"", "class", /^string\./, "字符串里的关键字不单独着色");
expectScope("'c'", "'c'", /^string\.quoted\.single\.mortise$/, "字符字面量");

/* 转义：与 lexer.c 的 lex_escape 一致 */
for (const ok of ["\\n", "\\r", "\\t", "\\0", "\\\\", "\\'", "\\\"", "\\x4", "\\x41"]) {
    expectScope(`"a${ok}b"`, ok, /constant\.character\.escape\.mortise/, `字符串转义 ${JSON.stringify(ok)}`);
}
expectScope("'\\n'", "\\n", /constant\.character\.escape\.mortise/, "字符转义");

/* 冒号：case 标签与三元表达式都要单独 scope */
expectScope("case 1: break;", ":", /^punctuation\.separator\.colon\.mortise$/, "case 的冒号");
expectScope("a ? b : c", ":", /^punctuation\.separator\.colon\.mortise$/, "三元的冒号");
expectScope("a ? b : c", "?", /^keyword\.operator\.mortise$/, "三元的问号");
expectScope("Sized::size", "::", /^punctuation\.separator\.namespace\.mortise$/, "命名空间分隔符");
expectScope("foreach (s32 x in xs) {", "in", /^keyword\.control\.contextual\.mortise$/, "foreach 的 in");
expectScope("try { } finally { }", "finally", /^keyword\.control\.contextual\.mortise$/, "finally");
expectScope("try { } finally { }", "try", /^keyword\.control\.mortise$/, "try");

/* 类型后缀：[] 数组、** 二级指针、.** import 通配符 */
expectScope("char[] text;", "[]", /^punctuation\.definition\.array\.mortise$/, "char[] 数组后缀");
expectScope("s32[] nums;", "[]", /^punctuation\.definition\.array\.mortise$/, "s32[] 数组后缀");
expectScope("char** argv", "**", /^storage\.modifier\.pointer\.mortise$/, "char** 二级指针");
expectScope("import tenon.system.**;", "**", /^punctuation\.definition\.wildcard\.mortise$/, "import 的 .** 通配符");
expectScope("import tenon.system.**;", ".", /^punctuation\.accessor\.mortise$/, "import 通配符的点号");
expectScope("a[i] = 0;", "[", /^punctuation\.section\.mortise$/, "数组下标不是类型后缀");
expectNotScope("import tenon.system.**;", "**", /pointer/, "import 通配符不是二级指针");

/* 泛型：声明头 / 类型参数 / 尖括号 / new 类型实参 */
expectScope("class Box<T> {", "Box", /^entity\.name\.type\.mortise$/, "泛型类名");
expectScope("class Box<T> {", "T", /^entity\.name\.type\.parameter\.mortise$/, "类型参数");
expectScope("class Box<T> {", "<", /^punctuation\.definition\.generic\.begin\.mortise$/, "泛型声明左尖括号");
expectScope("class Box<T> {", ">", /^punctuation\.definition\.generic\.end\.mortise$/, "泛型声明右尖括号");
expectScope("class Box<T extends A> {", "extends", /^keyword\.other\.mortise$/, "泛型上界的 extends");
expectScope("interface Sized<T> {", "Sized", /^entity\.name\.type\.mortise$/, "泛型接口名");
expectScope("copy class Box<T> {", "Box", /^entity\.name\.type\.mortise$/, "copy class 泛型类名");
expectScope("new Box<s32>(5)", "Box", /^entity\.name\.type\.mortise$/, "new 的类型名");
expectScope("new Box<s32>(5)", "s32", /^storage\.type\.primitive\.mortise$/, "new 的类型实参");
expectScope("new Box<s32>(5)", "<", /^punctuation\.definition\.generic\.begin\.mortise$/, "new 的左尖括号");
expectScope("new Box<s32>(5)", ">", /^punctuation\.definition\.generic\.end\.mortise$/, "new 的右尖括号");
expectScope("new Pair<Box<s32>, s32>(1)", "Box", /^entity\.name\.type\.argument\.mortise$/, "嵌套泛型参数名");
expectScope("new Pair<Box<s32>, s32>(1)", "s32", /^storage\.type\.primitive\.mortise$/, "嵌套泛型里的基础类型");
expectScope("new s32[4]", "s32", /^storage\.type\.primitive\.mortise$/, "new 基础类型数组的 s32");
expectScope("@Marked class Box<T> {", "Marked", /^storage\.type\.annotation\.mortise$/, "注解名");

/* 比较表达式不得被当成泛型着色 */
for (const [text, symbol] of [["if (a < b) { }", "<"], ["if (x < y) { }", "<"], ["a < b > c", "<"], ["a < b > c", ">"], ["if (x > y) { }", ">"]]) {
    expectScope(text, symbol, /^keyword\.operator\.mortise$/, "比较表达式");
    expectNotScope(text, symbol, /generic|entity\.name\.type/, "比较表达式不是泛型");
}

/* 运算符全覆盖：每个词法器符号放进一个最小上下文，逐个核对真实引擎的 scope */
const OP_PUNCT = new Set([";", ",", "(", ")", "{", "}", "[", "]"]);
function expectedOpScope(sym) {
    if (sym === "...") return /^punctuation\.definition\.ellipsis\.mortise$/;
    if (sym === "::") return /^punctuation\.separator\.namespace\.mortise$/;
    if (sym === ".") return /^punctuation\.accessor\.mortise$/;
    if (sym === ":") return /^punctuation\.separator\.colon\.mortise$/;
    if (OP_PUNCT.has(sym)) return /^punctuation\.section\.mortise$/;
    if (/^(=|\+=|-=|\*=|\/=|%=|&=|\|=|\^=|<<=|>>=)$/.test(sym)) return /^keyword\.operator\.assignment\.mortise$/;
    return /^keyword\.operator\.mortise$/;
}
const OP_CASES = [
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
for (const [symbol, text] of OP_CASES) expectScope(text, symbol, expectedOpScope(symbol), `运算符 ${JSON.stringify(symbol)}`, { exact: true });
note(`高亮回归：${OP_CASES.length} 个运算符符号 + 注释/冒号/类型后缀/泛型/比较表达式/上下文关键字（finally、in）全部核对`);

/* ---------- 样例与语料的关键字覆盖 ---------- */

function check(path, { coverage }) {
    const { text, spans } = tokenize(path);
    const scoped = spans.filter((s) => s.scopes.length > 0).length;
    if (scoped === 0) {
        problems.push(`${path}: 整份文件没有任何 token 命中（grammar 很可能编译失败）`);
        return 0;
    }
    let covered = 0;
    for (const word of [...specKw, ...specTy, ...CONTEXTUAL]) {
        for (const m of text.matchAll(new RegExp(`\\b${word}\\b`, "g"))) {
            const span = spanAt(spans, m.index);
            const scope = span ? span.scopes.join(" ") : "";
            if (SKIP.test(scope)) continue;
            if (!KEYWORD.test(scope)) {
                problems.push(`${path}: 词 ${word} 落在 ${scope || "(无 scope)"}`);
                continue;
            }
            covered++;
        }
    }
    if (coverage && covered === 0) problems.push(`${path}: 没有任何规范词被高亮`);
    return scoped;
}

const sampleDir = resolve(root, "samples");
const sampleFiles = readdirSync(sampleDir).filter((f) => f.endsWith(".mortise")).sort();
let scoped = 0;
for (const f of sampleFiles) scoped += check(resolve(sampleDir, f), { coverage: true });
note(`样例：${sampleFiles.length} 个文件，命中 token ${scoped}`);

if (process.argv.includes("--corpus")) {
    const testsDir = resolve(root, "..", "compiler", "tests");
    const walk = (dir) => readdirSync(dir, { withFileTypes: true }).flatMap((e) =>
        e.isDirectory() ? walk(join(dir, e.name)) : [join(dir, e.name)]);
    const corpusFiles = walk(testsDir).filter((f) => f.endsWith(".mortise"));
    let n = 0;
    for (const f of corpusFiles) n += check(f, { coverage: false });
    note(`语料：${corpusFiles.length} 个用例，命中 token ${n}`);
}

if (problems.length) {
    for (const p of problems.slice(0, 10)) console.log(`错误：${p}`);
    console.log(`真实引擎校验失败：${problems.length} 项`);
    process.exit(1);
}
console.log("真实引擎校验通过（VS Code 自带 textmate + oniguruma）");
