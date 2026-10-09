#!/usr/bin/env node
/*
 * 语法高亮自检
 *
 * 四步：
 *   1  grammar 声明的关键字 / 基础类型与 mortise-spec.md 的词法表逐字一致（双向：不多不少）
 *   2  按 grammar 的 pattern 顺序粗扫描样例，验证词、字面量、注释的 scope 归属
 *   3  注释 / 字符串 / 字符里的关键字不得被高亮（pattern 顺序回归）
 *   4  package.json / language-configuration.json 清单与样例文件存在性
 *
 * 用法：cd vscode-mortise && node tools/check-grammar.mjs
 */

import { existsSync, readdirSync, readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const specPath = resolve(root, "..", "mortise-spec.md");

const problems = [];
const notes = [];
const fail = (msg) => problems.push(msg);
const note = (msg) => notes.push(msg);

/* ---------- 读取与解析 ---------- */

/* 去掉 // 行注释（字符串外），便于将来给 grammar 加注释 */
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

/* ---------- grammar 里的词 ---------- */

/* 顶层 include 展开成规则表（本项目 grammar 只有一层） */
function allRules() {
    const rules = [];
    for (const entry of grammar.patterns) {
        const group = grammar.repository[entry.include.replace("#", "")];
        for (const rule of group.patterns) rules.push(rule);
    }
    return rules;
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
    for (const rule of allRules()) {
        check(rule.name ?? "(无名)", rule.match);
        check(rule.name ?? "(无名)", rule.begin);
        check(rule.name ?? "(无名)", rule.end);
    }
    return bad;
}

function wordsOfScope(prefix) {
    const words = [];
    for (const rule of allRules()) {
        const scope = rule.name ?? "";
        if (!scope.startsWith(prefix) || !rule.match) continue;
        const body = rule.match.replace(/\\b/g, " ");   /* 去掉 \b，避免 bnew 这类伪词 */
        for (const m of body.matchAll(/([a-z][a-z0-9_]*)/g)) words.push(m[1]);
    }
    return words;
}

const specKw = specKeywords();
const specTy = specTypes();
const grammarKw = [...new Set([
    ...wordsOfScope("keyword."),
    ...wordsOfScope("storage.type.class"),
    ...wordsOfScope("storage.modifier"),
    ...wordsOfScope("variable.language"),
    ...wordsOfScope("constant.language"),
])].sort();
const grammarTy = [...new Set(wordsOfScope("storage.type.primitive"))].sort();
const grammarKwAll = [...new Set([...grammarKw, ...grammarTy.filter((t) => specKeywords().includes(t))])].sort();

const missingKw = specKw.filter((k) => !grammarKwAll.includes(k));
const extraKw = grammarKwAll.filter((k) => !specKw.includes(k));
const missingTy = specTy.filter((t) => !grammarTy.includes(t));
const extraTy = grammarTy.filter((t) => !specTy.includes(t));
if (missingKw.length) fail(`关键字缺失：${missingKw.join(" ")}`);
if (extraKw.length) fail(`关键字多余（规范 §2.3 没有）：${extraKw.join(" ")}`);
if (missingTy.length) fail(`基础类型缺失：${missingTy.join(" ")}`);
if (extraTy.length) fail(`基础类型多余（规范 §3.1 没有）：${extraTy.join(" ")}`);
if (!problems.length) note(`规范关键字 ${specKw.length} 个、基础类型 ${specTy.length} 个，grammar 双向一致`);

/* ---------- 粗扫描 ---------- */

function compileRules() {
    const compiled = [];
    for (const rule of allRules()) {
        const scope = rule.name ?? "";
        if (rule.match) compiled.push({ kind: "match", scope, re: new RegExp(rule.match, "y") });
        else if (rule.begin && rule.end) {
            compiled.push({ kind: "span", scope, begin: new RegExp(rule.begin, "y"), end: new RegExp(rule.end, "g") });
        }
    }
    return compiled;
}

/* 同一位置多条命中时取先声明的那条（与 TextMate 兄弟 pattern 的语义一致） */
function scan(src) {
    const rules = compileRules();
    const spans = [];
    for (let i = 0; i < src.length; ) {
        let hit = null;
        for (const rule of rules) {
            if (rule.kind === "match") {
                rule.re.lastIndex = i;
                const m = rule.re.exec(src);
                if (m) { hit = { scope: rule.scope, end: i + m[0].length }; break; }
            } else {
                rule.begin.lastIndex = i;
                const m = rule.begin.exec(src);
                if (!m) continue;
                rule.end.lastIndex = i + m[0].length;
                const e = rule.end.exec(src);
                hit = { scope: rule.scope, end: e ? e.index + e[0].length : src.length };
                break;
            }
        }
        if (hit && hit.end > i) { spans.push({ start: i, end: hit.end, scope: hit.scope }); i = hit.end; }
        else i++;
    }
    return spans;
}

const KEYWORD_SCOPES = /^(keyword\.|storage\.type\.(class|primitive)\.|storage\.modifier\.|variable\.language\.|constant\.language\.)/;
const SKIP_SCOPES = /^(comment\.|string\.|constant\.character\.)/;

function checkSample(path) {
    const src = readFileSync(path, "utf8");
    const spans = scan(src);
    const covered = new Set();

    for (const word of [...specKw, ...specTy]) {
        for (const m of src.matchAll(new RegExp(`\\b${word}\\b`, "g"))) {
            const at = m.index;
            const span = spans.find((s) => s.start <= at && at < s.end);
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
    const r = checkSample(path);
    spanTotal += r.spans;
    for (const w of r.covered) coveredAll.add(w);
}

const uncovered = [...specKw, ...specTy].filter((w) => !coveredAll.has(w));
if (uncovered.length) fail(`样例未覆盖的词：${uncovered.join(" ")}`);
if (!problems.length) note(`样例覆盖全部词表，扫描 span ${spanTotal} 个`);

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

function walk(dir) {
    const out = [];
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
        const p = resolve(dir, entry.name);
        if (entry.isDirectory()) out.push(...walk(p));
        else out.push(p);
    }
    return out;
}

/* 位置 → span，二分（span 按 start 递增） */
function spanAt(spans, pos) {
    let lo = 0, hi = spans.length - 1, hit = null;
    while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        if (spans[mid].start <= pos) { hit = spans[mid]; lo = mid + 1; } else hi = mid - 1;
    }
    return hit && pos < hit.end ? hit : null;
}

if (process.argv.includes("--corpus")) {
    const testsDir = resolve(root, "..", "compiler", "tests");
    if (!existsSync(testsDir)) {
        note("语料目录不存在，跳过 --corpus");
    } else {
        const files = walk(testsDir).filter((f) => f.endsWith(".mortise"));
        let bad = 0, spanCount = 0;
        for (const file of files) {
            const src = readFileSync(file, "utf8");
            const spans = scan(src);
            spanCount += spans.length;
            for (const word of [...specKw, ...specTy]) {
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
