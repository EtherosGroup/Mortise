#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 扩展逻辑自检（纯 Node，不需要 VS Code）
 *
 * 1  关键字表与规范 §2.3 逐字一致；TYPES 与规范 §3.1 双向一致；关键字表 ∪ TYPES 覆盖 17 个基础类型
 * 2  图标 id 必须是真实 codicon（在 VS Code 安装目录里找 codicon.css 校验；找不到则跳过该项）
 * 3  本地语法规则诊断的单测 + 误报率（--corpus）
 * 4  docs 映射：每个关键字/上下文关键字/类型的 docs.file 存在、docs.heading 是文件里的真实标题行；docLinkUri 可解码
 * 5  编译器诊断解析单测（真实输出样本）；locateCompiler / buildArgs 单测
 * 6  真实编译器集成（二进制存在时）：坏样例、多错误、通过样例、脏缓冲区临时快照、CLI 级错误、samples/showcase.mortise
 * 7  package.json 一致性：10 个设置键与代码 SETTINGS / README 设置表一致、mortise.checkFile 命令与注册
 * 8  snippets/mortise.json 结构校验
 * 11 MCP 配置生成（mcpconfig.js）：入口存在、参数序列、JSON 可解析
 * 9  require 得动 src/ 下的模块（extension.js 不能在无 vscode 环境下崩溃）
 *
 * 用法：cd vscode-mortise && node tools/check-extension.mjs [--corpus]
 */

import { createRequire } from "node:module";
import { existsSync, readFileSync, readdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { dirname, isAbsolute, join, relative, resolve } from "node:path";
import { tmpdir } from "node:os";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const repoRoot = resolve(root, "..");
const docsDir = resolve(repoRoot, "docs");
const require = createRequire(import.meta.url);

const problems = [];
const notes = [];
const fail = (m) => problems.push(m);
const sectionDone = (before, message) => { if (problems.length === before) notes.push(message); };

const { KEYWORDS, CONTEXTUAL_KEYWORDS, TYPES, keywordOf, contextualOf, typeOf, docLinkUri } = require(resolve(root, "src/keywords.js"));
const { lintText } = require(resolve(root, "src/lint.js"));
const ext = require(resolve(root, "src/extension.js"));
const compiler = require(resolve(root, "src/compiler.js"));
const mcpconfig = require(resolve(root, "src/mcpconfig.js"));

/* ---------- 1 关键字表 vs 规范 §2.3 ---------- */

let before = problems.length;
const spec = readFileSync(resolve(repoRoot, "mortise-spec.md"), "utf8");
const sec = spec.slice(spec.indexOf("### 2.3 关键字"));
const specKw = sec.slice(sec.indexOf("```") + 3, sec.indexOf("```", sec.indexOf("```") + 3)).split(/\s+/).filter(Boolean);
const tableIds = KEYWORDS.map((k) => k.id);
const missing = specKw.filter((k) => !tableIds.includes(k));
const extra = tableIds.filter((k) => !specKw.includes(k));
if (missing.length) fail(`关键字表缺：${missing.join(" ")}`);
if (extra.length) fail(`关键字表多（规范 §2.3 没有）：${extra.join(" ")}`);
for (const kw of KEYWORDS) {
    for (const field of ["name", "icon", "kind", "doc", "spec"]) {
        if (!kw[field] || String(kw[field]).trim() === "") fail(`关键字 ${kw.id} 缺字段 ${field}`);
    }
    if (!/^[a-z0-9-]+$/.test(kw.icon)) fail(`关键字 ${kw.id} 的图标 id 形状不对：${kw.icon}`);
}
if (typeof keywordOf("class")?.name !== "string") fail("keywordOf 查询失败");
if (keywordOf("class")?.name !== "类") fail("class 的中文名不是「类」");
sectionDone(before, `关键字表 ${KEYWORDS.length} 个，与规范 §2.3 逐字一致`);

/* ---------- 1b 上下文关键字 vs §2.3 保留字表 ---------- */

before = problems.length;
const CONTEXTUAL = ["from", "transform", "move", "iteration", "require", "finally", "in"];
const contextualIds = CONTEXTUAL_KEYWORDS.map((k) => k.id);
if (JSON.stringify(contextualIds) !== JSON.stringify(CONTEXTUAL)) {
    fail(`CONTEXTUAL_KEYWORDS 期望 ${CONTEXTUAL.join(" ")}，实得 ${contextualIds.join(" ")}`);
}
const contextualOverlap = contextualIds.filter((id) => specKw.includes(id));
if (contextualOverlap.length) fail(`上下文关键字不应出现在规范 §2.3 保留字表：${contextualOverlap.join(" ")}`);
for (const kw of CONTEXTUAL_KEYWORDS) {
    for (const field of ["name", "icon", "kind", "doc", "spec", "docs"]) {
        if (!kw[field] || String(kw[field]).trim() === "") fail(`上下文关键字 ${kw.id} 缺字段 ${field}`);
    }
    if (!/^[a-z0-9-]+$/.test(kw.icon)) fail(`上下文关键字 ${kw.id} 的图标 id 形状不对：${kw.icon}`);
    if (kw.kind !== "keyword") fail(`上下文关键字 ${kw.id} 的 kind 应为 keyword`);
}
if (typeof contextualOf("transform")?.name !== "string") fail("contextualOf 查询失败");
if (contextualOf("transform")?.name !== "转换为") fail("transform 的中文名不是「转换为」");
if (CONTEXTUAL.some((id) => keywordOf(id))) fail("上下文关键字不应出现在 40 个保留字表里");
sectionDone(before, `上下文关键字 ${CONTEXTUAL_KEYWORDS.length} 个（${CONTEXTUAL.join(" / ")}），与规范 §2.3 保留字表不重叠`);

/* ---------- 2 TYPES vs 规范 §3.1 ---------- */

before = problems.length;
const sec31Start = spec.indexOf("### 3.1 基础类型");
const sec32Start = spec.indexOf("### 3.2", sec31Start);
if (sec31Start < 0 || sec32Start < 0) {
    fail("规范里找不到 §3.1 基础类型 / §3.2 的章节标题");
} else {
    const sec31 = spec.slice(sec31Start, sec32Start);
    const TYPE_SHAPE = /^(?:void|bool|char|u8|u16|u32|u64|s8|s16|s32|s64|f32|f64|usize|ssize|uptr|sptr)$/;
    const tableTypes = [...sec31.matchAll(/^\|\s*`([A-Za-z0-9_]+)`\s*\|/gm)].map((m) => m[1]);
    const inlineTypes = [...sec31.matchAll(/`([A-Za-z0-9_]+)`/g)].map((m) => m[1]).filter((id) => TYPE_SHAPE.test(id));
    const specTypes = [...new Set([...tableTypes, ...inlineTypes])];
    if (specTypes.length !== 17) fail(`规范 §3.1 解析出 ${specTypes.length} 个类型（期望 17）：${specTypes.join(" ")}`);

    const typesById = new Map(TYPES.map((t) => [t.id, t]));
    const specNonVoid = specTypes.filter((id) => id !== "void");
    const missingTypes = specNonVoid.filter((id) => !typesById.has(id));
    const extraTypes = [...typesById.keys()].filter((id) => !specNonVoid.includes(id));
    if (missingTypes.length) fail(`TYPES 缺规范 §3.1 类型：${missingTypes.join(" ")}`);
    if (extraTypes.length) fail(`TYPES 多出规范 §3.1 没有的类型：${extraTypes.join(" ")}`);
    if (typesById.has("void")) fail("TYPES 不应包含 void（void 在关键字表里）");

    for (const ty of TYPES) {
        for (const field of ["name", "width", "doc", "icon", "spec", "docs"]) {
            if (!ty[field] || String(ty[field]).trim() === "") fail(`类型 ${ty.id} 缺字段 ${field}`);
        }
        if (!/^[a-z][a-z0-9]*$/.test(ty.id)) fail(`类型 id 形状不对：${ty.id}`);
        if (!/^[a-z0-9-]+$/.test(ty.icon)) fail(`类型 ${ty.id} 的图标 id 形状不对：${ty.icon}`);
    }
    if (new Set(TYPES.map((t) => t.id)).size !== TYPES.length) fail("TYPES 有重复 id");
    if (typeof typeOf("s32")?.name !== "string") fail("typeOf 查询失败");
    if (typeOf("void") !== null) fail("typeOf 不应返回 void（void 在关键字表）");

    const kwTypeIds = KEYWORDS.filter((k) => specTypes.includes(k.id)).map((k) => k.id);
    if (kwTypeIds.length !== 1 || kwTypeIds[0] !== "void") {
        fail(`关键字表应只覆盖 void 这一个基础类型，实得：${kwTypeIds.join(" ") || "（空）"}`);
    }
    const union = [...new Set([...kwTypeIds, ...TYPES.map((t) => t.id)])];
    const unionMissing = specTypes.filter((id) => !union.includes(id));
    const unionExtra = union.filter((id) => !specTypes.includes(id));
    if (unionMissing.length) fail(`关键字表 ∪ TYPES 缺类型：${unionMissing.join(" ")}`);
    if (unionExtra.length) fail(`关键字表 ∪ TYPES 多类型：${unionExtra.join(" ")}`);
    sectionDone(before, `基础类型 ${TYPES.length} 个 + void（关键字表），与规范 §3.1 的 17 个类型双向一致`);
}

/* ---------- 3 docs 映射与文档链接 ---------- */

before = problems.length;
const headingCache = new Map();
function headingsOf(file) {
    if (typeof file !== "string" || file.trim() === "") return null;
    const full = resolve(docsDir, file);
    const rel = relative(docsDir, full);
    if (rel.startsWith("..") || isAbsolute(rel)) return null;
    if (!existsSync(full)) return null;
    if (!headingCache.has(full)) {
        const headings = readFileSync(full, "utf8").split(/\r?\n/)
            .map((line) => /^#{1,6}\s+(.*)$/.exec(line)?.[1].trim())
            .filter(Boolean);
        headingCache.set(full, new Set(headings));
    }
    return headingCache.get(full);
}

const LINK_PREFIX = "command:mortise.openDoc?";
const allEntries = [...KEYWORDS, ...CONTEXTUAL_KEYWORDS, ...TYPES];
for (const entry of allEntries) {
    const docs = entry.docs;
    const label = `${entry.id}`;
    if (!docs || typeof docs !== "object") { fail(`${label} 缺 docs 映射`); continue; }
    if (typeof docs.file !== "string" || !docs.file.endsWith(".md")) fail(`${label} 的 docs.file 形状不对：${docs.file}`);
    if (typeof docs.heading !== "string" || docs.heading.trim() === "") fail(`${label} 的 docs.heading 为空`);
    const headings = headingsOf(docs.file);
    if (!headings) fail(`${label} 的 docs.file 不存在：docs/${docs.file}`);
    else if (!headings.has(docs.heading)) fail(`${label} 的 docs.heading 不是 docs/${docs.file} 的标题行：${docs.heading}`);

    const uri = docLinkUri(docs);
    if (!uri.startsWith(LINK_PREFIX)) {
        fail(`${label} 的 docLinkUri 前缀不对：${uri}`);
    } else {
        let parsed = null;
        try {
            parsed = JSON.parse(decodeURIComponent(uri.slice(LINK_PREFIX.length)));
        } catch (err) {
            fail(`${label} 的 docLinkUri 无法 decode / 解析 JSON：${err.message}`);
        }
        const target = Array.isArray(parsed) ? parsed[0] : parsed;
        if (!target || target.file !== docs.file || target.heading !== docs.heading) {
            fail(`${label} 的 docLinkUri 参数与 docs 映射不一致：${JSON.stringify(target)}`);
        }
    }
}
sectionDone(before, `docs 映射 ${allEntries.length} 条（关键字 ${KEYWORDS.length} + 上下文 ${CONTEXTUAL_KEYWORDS.length} + 基础类型 ${TYPES.length}），file/heading 均真实存在，链接参数可解码`);

/* ---------- 4 图标 id 校验 ---------- */

before = problems.length;
function findCodiconCss(dir, depth = 0) {
    if (depth > 8) return null;
    let entries;
    try { entries = readdirSync(dir, { withFileTypes: true }); } catch { return null; }
    for (const e of entries) {
        const p = join(dir, e.name);
        if (e.isDirectory()) { const hit = findCodiconCss(p, depth + 1); if (hit) return hit; }
        else if (e.name === "codicon.css") return p;
    }
    return null;
}

const css = findCodiconCss("/usr/share/code/resources/app");
const icons = [...new Set(allEntries.map((entry) => entry.icon))];
if (css) {
    const ids = new Set([...readFileSync(css, "utf8").matchAll(/codicon-([a-z0-9-]+)/g)].map((m) => m[1]));
    const badIcons = icons.filter((i) => !ids.has(i));
    if (badIcons.length) fail(`图标 id 不是真实 codicon：${badIcons.join(" ")}`);
    sectionDone(before, `图标 ${icons.length} 个，均在 VS Code codicon 表内（${ids.size} 个 id）`);
} else {
    notes.push("未找到 VS Code codicon.css，跳过图标校验");
}

/* ---------- 5 本地语法规则单测 ---------- */

before = problems.length;
const cases = [
    { name: "return 之后又 return", src: "s32 f() {\n    return 1;\n    return 2;\n}\n", want: 1, line: 3, code: "unreachable-after-jump" },
    { name: "return 之后 break", src: "s32 f() {\n    return 1;\n    break;\n}\n", want: 1, line: 3, code: "unreachable-after-jump" },
    { name: "return 之后 throw", src: "s32 f() {\n    return 1;\n    throw 2;\n}\n", want: 1, line: 3, code: "unreachable-after-jump" },
    { name: "return 是块内最后一句", src: "s32 f() {\n    return 1;\n}\n", want: 0 },
    { name: "无花括号的 if 头（合法）", src: "s32 f(s32 c) {\n    if (c)\n        return 1;\n    return 2;\n}\n", want: 0 },
    { name: "同行 if（合法）", src: "s32 f(s32 c) { if (c) return 1; return 2; }\n", want: 0 },
    { name: "嵌套块内的 return（合法）", src: "s32 f() {\n    {\n        return 1;\n    }\n    s32 x = 1;\n    return x;\n}\n", want: 0 },
    { name: "注释里的 return（合法）", src: "s32 f() {\n    // return 1;\n    return 2;\n}\n", want: 0 },
    { name: "字符串里的 return（合法）", src: "char[] f() {\n    return \"return\";\n}\n", want: 0 },
    { name: "花括号未闭合", src: "s32 f() {\n    return 1;\n", want: 1, code: "unbalanced-brackets" },
];
for (const c of cases) {
    const got = lintText(c.src).filter((d) => (c.code ? d.code === c.code : true));
    if (got.length !== c.want) {
        fail(`诊断用例「${c.name}」期望 ${c.want} 条，实得 ${got.length} 条${got.length ? `：${got.map((d) => `${d.line}:${d.message}`).join(" / ")}` : ""}`);
        continue;
    }
    if (c.want > 0 && c.line && got[0].line !== c.line) fail(`诊断用例「${c.name}」行号期望 ${c.line}，实得 ${got[0].line}`);
}
sectionDone(before, `语法规则单测 ${cases.length} 条，全部符合预期`);

/* ---------- 5b 误报率（--corpus）：拿编译器真实用例当合法代码语料 ---------- */

if (process.argv.includes("--corpus")) {
    before = problems.length;
    const testsDir = resolve(repoRoot, "compiler", "tests");
    const walk = (dir) => readdirSync(dir, { withFileTypes: true }).flatMap((e) =>
        e.isDirectory() ? walk(join(dir, e.name)) : [join(dir, e.name)]);
    const files = walk(testsDir).filter((f) => f.endsWith(".mortise"));
    const hits = [];
    for (const f of files) {
        for (const d of lintText(readFileSync(f, "utf8"))) hits.push(`${f.slice(testsDir.length + 1)}:${d.line} ${d.code}`);
    }
    /* 预算：真实用例里允许的命中数（当前 1 条真阳性：ex1.mortise 的 throw 之后 return） */
    const budget = 1;
    if (hits.length > budget) {
        fail(`诊断在真实用例上命中 ${hits.length} 条，超过预算 ${budget}：${hits.slice(0, 5).join(" / ")}`);
    }
    sectionDone(before, `语料误报检查：${files.length} 个用例，命中 ${hits.length} 条（预算 ${budget}）`);
}

/* ---------- 5c grammar 的 keyword.control 覆盖上下文关键字 ---------- */

before = problems.length;
let grammarControl = null;
try {
    const grammar = JSON.parse(readFileSync(resolve(root, "syntaxes", "mortise.tmLanguage.json"), "utf8"));
    const keywordsRepo = grammar?.repository?.keywords?.patterns ?? [];
    const controlPatterns = keywordsRepo.filter((pattern) =>
        typeof pattern?.name === "string" && pattern.name.startsWith("keyword.control"));
    grammarControl = new Set(controlPatterns.flatMap((pattern) =>
        [...String(pattern?.match ?? "").replace(/\\b/g, " ").matchAll(/[A-Za-z_][A-Za-z0-9_]*/g)].map((m) => m[0])));
} catch (err) {
    fail(`syntaxes/mortise.tmLanguage.json 无法读取：${err.message}`);
}
if (grammarControl) {
    const missingCtx = contextualIds.filter((id) => !grammarControl.has(id));
    if (missingCtx.length) {
        fail(`grammar 的 keyword.control pattern 缺上下文关键字：${missingCtx.join(" ")}`);
    } else {
        sectionDone(before, `grammar keyword.control（含 contextual pattern）已包含 ${CONTEXTUAL.join(" / ")}`);
    }
}

/* ---------- 6 悬停 / 补全数据与光标取词 ---------- */

before = problems.length;
for (const entry of allEntries) {
    const md = ext.hoverMarkdown(entry);
    if (!md.value.includes(`$(${entry.icon})`) || !md.value.includes(entry.name)) fail(`${entry.id} 的悬停内容缺图标或名字`);
    if (!md.value.includes(entry.id)) fail(`${entry.id} 的悬停内容缺词条 id`);
    if (md.supportThemeIcons !== true) fail(`${entry.id} 的悬停没有开启主题图标`);
    if (md.isTrusted !== true) fail(`${entry.id} 的悬停没有开启 isTrusted（文档链接需要）`);
    if (!md.value.includes(docLinkUri(entry.docs))) fail(`${entry.id} 的悬停缺文档链接`);
}
const hit = ext.keywordAt("    construct 5", 6);
if (!hit || hit.kw.id !== "construct") fail("keywordAt 在词首位置失败");
const typeHit = ext.symbolAt("    usize n", 6);
if (!typeHit || typeHit.kind !== "type" || typeHit.entry.id !== "usize") fail("symbolAt 取基础类型失败");
if (ext.keywordAt("    usize n", 6) !== null) fail("keywordAt 不应把基础类型当关键字返回");
const inLine = ext.keywordsInLine("class A { } // class");
if (inLine.length !== 1) fail(`keywordsInLine 应只认出代码里的 class，实得 ${inLine.length} 个`);
const extSource = readFileSync(resolve(root, "src/extension.js"), "utf8");
if (!/TYPES\.map\(/.test(extSource)) fail("extension.js 的补全没有使用 TYPES");
if (!/KEYWORDS\.map\(/.test(extSource)) fail("extension.js 的补全没有使用 KEYWORDS");
if (!/CONTEXTUAL_KEYWORDS\.map\(/.test(extSource)) fail("extension.js 的补全没有使用 CONTEXTUAL_KEYWORDS");
const contextualHit = ext.symbolAt("finally { }", 2);
if (!contextualHit || contextualHit.kind !== "contextual" || contextualHit.entry.id !== "finally") {
    fail("symbolAt 取上下文关键字失败");
}
const transformText = "transform s32 { }";
const transformHit = ext.symbolAt(transformText, transformText.indexOf("transform"));
if (!transformHit || transformHit.kind !== "contextual" || transformHit.entry.id !== "transform") {
    fail("symbolAt 未把 transform 识别为上下文关键字");
}
const moveText = "foreach (String s in move items) { }";
const moveHit = ext.symbolAt(moveText, moveText.indexOf("move"));
if (!moveHit || moveHit.kind !== "contextual" || moveHit.entry.id !== "move") {
    fail("symbolAt 未把 move 识别为上下文关键字");
}
const fromText = "from char[] v { construct v; }";
const fromHit = ext.symbolAt(fromText, fromText.indexOf("from"));
if (!fromHit || fromHit.kind !== "contextual" || fromHit.entry.id !== "from") {
    fail("symbolAt 未把 from 识别为上下文关键字");
}
const iterationText = "iteration s32 { return this.vs; }";
const iterationHit = ext.symbolAt(iterationText, iterationText.indexOf("iteration"));
if (!iterationHit || iterationHit.kind !== "contextual" || iterationHit.entry.id !== "iteration") {
    fail("symbolAt 未把 iteration 识别为上下文关键字");
}
if (ext.keywordAt(transformText, transformText.indexOf("transform")) !== null) {
    fail("keywordAt 不应把上下文关键字 transform 当保留字返回");
}
if (ext.keywordAt(iterationText, iterationText.indexOf("iteration")) !== null) {
    fail("keywordAt 不应把上下文关键字 iteration 当保留字返回");
}
const inlayLine = ext.keywordsInLine("foreach (s32 x in xs) finally");
if (!inlayLine.some((hit) => hit.kw.id === "in") || !inlayLine.some((hit) => hit.kw.id === "finally")) {
    fail("keywordsInLine 未识别上下文关键字 in / finally");
}
const inlayMove = ext.keywordsInLine("foreach (s32 x in move xs) transform");
if (!inlayMove.some((hit) => hit.kw.id === "move") || !inlayMove.some((hit) => hit.kw.id === "transform")) {
    fail("keywordsInLine 未识别上下文关键字 move / transform");
}
const inlayFromIteration = ext.keywordsInLine("from char[] v { } iteration s32 { }");
if (!inlayFromIteration.some((hit) => hit.kw.id === "from") || !inlayFromIteration.some((hit) => hit.kw.id === "iteration")) {
    fail("keywordsInLine 未识别上下文关键字 from / iteration");
}
sectionDone(before, "悬停 / 补全数据与光标取词检查通过（含上下文关键字）");

/* ---------- 7 编译器诊断解析单测 ---------- */

before = problems.length;
function checkDiagnostics(label, output, expected) {
    const got = compiler.parseDiagnostics(output);
    if (got.length !== expected.length) {
        fail(`${label}：期望 ${expected.length} 条诊断，实得 ${got.length} 条：${JSON.stringify(got)}`);
        return;
    }
    expected.forEach((want, i) => {
        for (const key of Object.keys(want)) {
            if (got[i][key] !== want[key]) {
                fail(`${label} 第 ${i + 1} 条的 ${key} 期望 ${JSON.stringify(want[key])}，实得 ${JSON.stringify(got[i][key])}`);
            }
        }
    });
}

checkDiagnostics("lex 单条", "lex error: line 2 col 23: unexpected character", [
    { line: 1, col: 23, code: "lex", severity: "error", message: "unexpected character" },
]);
checkDiagnostics("parse 单条", "/tmp/x.mortise: parse error: unexpected token in expression (line 5 col 0)", [
    { line: 4, col: 0, code: "parse", severity: "error", message: "unexpected token in expression" },
]);
checkDiagnostics("sema 单条", "sema error: line 4 col 2: variable 'x' initializer type mismatch: expected 's32', got 'char[]'", [
    { line: 3, col: 2, code: "sema", severity: "error", message: "variable 'x' initializer type mismatch: expected 's32', got 'char[]'" },
]);
checkDiagnostics("CLI 级错误（无行列）", 'error: library "demo.lib.libgreet" not found (searched: /sys/lib)', [
    { line: 0, col: 0, code: "cli", severity: "error", message: 'error: library "demo.lib.libgreet" not found (searched: /sys/lib)' },
]);
checkDiagnostics("多错误 + 警告 + 空行 + 汇总行", [
    "warning: --libdir given without --lib (no library found for any import)",
    "",
    "sema error: line 2 col 4: variable 'a' initializer type mismatch: expected 's32', got 'char[]'",
    "sema error: line 3 col 4: variable 'b' initializer type mismatch: expected 's32', got 'bool'",
    "semantic check failed: 2 error(s)",
].join("\n"), [
    { line: 1, col: 4, code: "sema" },
    { line: 2, col: 4, code: "sema" },
]);
checkDiagnostics("semantic check passed 不是诊断", "semantic check passed\n", []);
checkDiagnostics("行号 0 被 clamp", "sema error: line 0 col 0: variable 'x' uninitialized", [
    { line: 0, col: 0, code: "sema" },
]);
checkDiagnostics("parse 首行 col 0", "a.mortise: parse error: expected identifier (line 1 col 0)", [
    { line: 0, col: 0, code: "parse" },
]);
sectionDone(before, "编译器诊断解析单测 9 组，行列 / severity / code 全部符合预期");

/* ---------- 8 locateCompiler / buildArgs 单测 + 无输出失败回退 ---------- */

before = problems.length;
const exe = compiler.BINARY_NAME;
const allExists = () => true;
let located = compiler.locateCompiler({
    configuredPath: "/custom/mortisec",
    workspaceFolders: ["/ws"],
    pathEntries: ["/bin"],
    existsFn: allExists,
});
if (!located || located.source !== "setting" || located.path !== "/custom/mortisec") {
    fail(`locateCompiler 设置路径优先失败：${JSON.stringify(located)}`);
}
located = compiler.locateCompiler({
    configuredPath: "/missing/mortisec",
    workspaceFolders: ["/ws"],
    pathEntries: ["/bin"],
    existsFn: (candidate) => candidate === join("/bin", exe),
});
if (!located || located.source !== "path" || located.path !== join("/bin", exe)) {
    fail(`locateCompiler PATH 回退失败：${JSON.stringify(located)}`);
}
located = compiler.locateCompiler({
    configuredPath: "",
    workspaceFolders: ["/ws"],
    pathEntries: ["/bin"],
    existsFn: (candidate) => candidate === join("/ws", "compiler", "build", exe),
});
if (!located || located.source !== "workspace" || located.path !== join("/ws", "compiler", "build", exe)) {
    fail(`locateCompiler 工作区回退失败：${JSON.stringify(located)}`);
}
located = compiler.locateCompiler({ configuredPath: "", workspaceFolders: [], pathEntries: [], existsFn: () => false });
if (located !== null) fail("locateCompiler 全部找不到时应返回 null");

const args = compiler.buildArgs("/tmp/a.mortise", ["--lib", "build/x.lib"]);
if (args.length !== 4 || args[0] !== "check" || args[1] !== "/tmp/a.mortise" || args[2] !== "--lib" || args[3] !== "build/x.lib") {
    fail(`buildArgs 期望 ["check", 文件, ...额外参数]，实得 ${JSON.stringify(args)}`);
}
if (compiler.buildArgs("/tmp/a.mortise").length !== 2) fail("buildArgs 无额外参数时应只有 2 项");

const tempPath1 = compiler.tempCheckPath("/w/src/foo.mortise", 3);
if (tempPath1 !== join("/w/src", ".mortise-check-foo-3.mortise")) fail(`tempCheckPath 结果不对：${tempPath1}`);
const tempPath2 = compiler.tempCheckPath("/w/src/bar.mor", 4);
if (tempPath2 !== join("/w/src", ".mortise-check-bar-4.mortise")) fail(`tempCheckPath .mor 结果不对：${tempPath2}`);
if (compiler.tempCheckPath("/w/a.mortise", 1) === compiler.tempCheckPath("/w/a.mortise", 2)) fail("tempCheckPath 序号不同应得到不同路径");
const replacedMessage = compiler.replaceTempPath("/t/.mortise-check-a-1.mortise: boom", "/t/.mortise-check-a-1.mortise", "/w/a.mortise");
if (replacedMessage !== "/w/a.mortise: boom") fail(`replaceTempPath 结果不对：${replacedMessage}`);
if (compiler.replaceTempPath("no temp", "/t/x", "/w/a") !== "no temp") fail("replaceTempPath 无命中时应原样返回");
if (compiler.replaceTempPath("a /t/x b /t/x", "/t/x", "/w/a") !== "a /w/a b /w/a") fail("replaceTempPath 应替换全部命中");

const unwritableRun = await compiler.runBufferCompiler(
    "/nonexistent/mortisec",
    join(tmpdir(), "mortise-no-such-dir-xyz", "a.mortise"),
    "s32 main() { return 0; }",
);
if (unwritableRun.writeError !== true || unwritableRun.diagnostics.length) {
    fail(`runBufferCompiler 写失败应返回 writeError 且不抛：${JSON.stringify(unwritableRun)}`);
}

const missingCompiler = await compiler.runCompiler(join(tmpdir(), "mortisec-does-not-exist-runtime-check"), "x.mortise", { timeout: 2000 });
if (missingCompiler.ok !== false) fail("runCompiler 对不存在的编译器应返回 ok=false");
if (!missingCompiler.diagnostics.length) fail("runCompiler 在无输出失败时应补一条文件级诊断");
else {
    const first = missingCompiler.diagnostics[0];
    if (first.code !== "cli" || first.line !== 0 || first.col !== 0 || !first.message) {
        fail(`runCompiler 文件级回退诊断形状不对：${JSON.stringify(first)}`);
    }
}
sectionDone(before, "locateCompiler / buildArgs / 临时路径纯函数单测与 runCompiler 无输出失败回退通过");

/* ---------- 9 真实编译器集成 ---------- */

before = problems.length;
const compilerExe = resolve(repoRoot, "compiler", "build", exe);
if (!existsSync(compilerExe)) {
    notes.push("未找到 compiler/build/mortisec，跳过真实编译器集成");
} else {
    const foundReal = compiler.locateCompiler({
        configuredPath: compilerExe,
        workspaceFolders: [repoRoot],
        pathEntries: [],
        existsFn: (candidate) => existsSync(candidate),
    });
    if (!foundReal || foundReal.source !== "setting") fail("locateCompiler 找不到真实 mortisec");

    const tempDir = mkdtempSync(join(tmpdir(), "mortise-ext-check-"));
    try {
        const badFile = join(tempDir, "bad.mortise");
        writeFileSync(badFile, "s32 main() {\n    s32 x = \"hi\";\n    return 0;\n}\n");
        const bad = await compiler.runCompiler(compilerExe, badFile, { timeout: 20000 });
        const semas = bad.diagnostics.filter((d) => d.code === "sema");
        if (bad.ok) fail("真实编译器集成：坏样例应返回 ok=false");
        if (!semas.length) fail(`真实编译器集成：坏样例没有 sema 诊断（raw：${bad.raw.trim()}）`);
        else if (semas[0].line !== 1 || semas[0].col !== 4) {
            fail(`真实编译器集成：坏样例首条 sema 期望 line 1 col 4，实得 line ${semas[0].line} col ${semas[0].col}`);
        }

        const multiFile = join(tempDir, "multi.mortise");
        writeFileSync(multiFile, "s32 main() {\n    s32 a = \"x\";\n    s32 b = true;\n    return 0;\n}\n");
        const multi = await compiler.runCompiler(compilerExe, multiFile, { timeout: 20000 });
        if (multi.diagnostics.filter((d) => d.code === "sema").length < 2) {
            fail(`真实编译器集成：双错误样例期望至少 2 条 sema，实得 ${JSON.stringify(multi.diagnostics)}`);
        }

        const okFile = join(tempDir, "ok.mortise");
        writeFileSync(okFile, "s32 main() {\n    return 0;\n}\n");
        const ok = await compiler.runCompiler(compilerExe, okFile, { timeout: 20000 });
        if (!ok.ok || ok.diagnostics.length) {
            fail(`真实编译器集成：通过样例期望 ok=true 且 0 诊断，实得 ${JSON.stringify(ok.diagnostics)}`);
        }

        const lexFile = join(tempDir, "lex.mortise");
        writeFileSync(lexFile, "s32 main() {\n    s32 x = $;\n    return 0;\n}\n");
        const lex = await compiler.runCompiler(compilerExe, lexFile, { timeout: 20000 });
        const lexDiag = lex.diagnostics.find((d) => d.code === "lex");
        if (lex.ok || !lexDiag || lexDiag.line !== 1 || lexDiag.col !== 12) {
            fail(`真实编译器集成：词法错误期望 lex line 1 col 12，实得 ${JSON.stringify(lex.diagnostics)}`);
        }

        const parseFile = join(tempDir, "parse.mortise");
        writeFileSync(parseFile, "s32 main() {\n    s32 x = @;\n    return 0;\n}\n");
        const parse = await compiler.runCompiler(compilerExe, parseFile, { timeout: 20000 });
        const parseDiag = parse.diagnostics.find((d) => d.code === "parse");
        if (parse.ok || !parseDiag || parseDiag.line !== 1 || parseDiag.col !== 12) {
            fail(`真实编译器集成：语法错误期望 parse line 1 col 12，实得 ${JSON.stringify(parse.diagnostics)}`);
        }

        const warn = await compiler.runCompiler(compilerExe, okFile, { timeout: 20000, extraArgs: ["--libdir", "build/lib"] });
        if (!warn.ok || warn.diagnostics.length) {
            fail(`真实编译器集成：warning 行不应成为诊断，实得 ${JSON.stringify(warn.diagnostics)}`);
        }

        /* 脏缓冲区：同目录临时快照检查，诊断位置与磁盘文件一致，结束后不留文件 */
        const bufferDiskFile = join(tempDir, "buffer.mortise");
        writeFileSync(bufferDiskFile, "s32 main() {\n    return 0;\n}\n");
        const dirtyText = "s32 main() {\n    s32 x = \"hi\";\n    return 0;\n}\n";
        const dirtyRun = await compiler.runBufferCompiler(compilerExe, bufferDiskFile, dirtyText, { timeout: 20000, seq: 101 });
        const dirtySema = dirtyRun.diagnostics.filter((d) => d.code === "sema");
        if (!dirtySema.length) fail(`脏缓冲区检查没有 sema 诊断：${JSON.stringify(dirtyRun.diagnostics)}`);
        if (dirtyRun.cleanupError) fail(`脏缓冲区检查删除临时文件失败：${dirtyRun.cleanupError}`);
        if (!dirtyRun.tempPath || existsSync(dirtyRun.tempPath)) fail(`脏缓冲区临时文件未删除：${dirtyRun.tempPath}`);
        if (dirtyRun.diagnostics.some((d) => d.message.includes(".mortise-check-")) || dirtyRun.raw.includes(".mortise-check-")) {
            fail("临时文件路径泄漏到诊断消息 / 原始输出");
        }

        const diskCompareFile = join(tempDir, "buffer-disk.mortise");
        writeFileSync(diskCompareFile, dirtyText);
        const diskCompare = await compiler.runCompiler(compilerExe, diskCompareFile, { timeout: 20000 });
        const diskSema = diskCompare.diagnostics.filter((d) => d.code === "sema");
        if (!diskSema.length || !dirtySema.length || dirtySema[0].line !== diskSema[0].line || dirtySema[0].col !== diskSema[0].col) {
            fail(`脏缓冲区诊断位置与磁盘文件不一致：buffer=${JSON.stringify(dirtySema[0])} disk=${JSON.stringify(diskSema[0])}`);
        }
        if (dirtySema[0] && (dirtySema[0].line !== 1 || dirtySema[0].col !== 4)) {
            fail(`脏缓冲区首条 sema 期望 line 1 col 4，实得 line ${dirtySema[0].line} col ${dirtySema[0].col}`);
        }

        const cleanBufferRun = await compiler.runBufferCompiler(compilerExe, bufferDiskFile, "s32 main() {\n    return 0;\n}\n", { timeout: 20000, seq: 102 });
        if (!cleanBufferRun.ok || cleanBufferRun.diagnostics.length) {
            fail(`脏缓冲区通过样例期望 ok=true 且 0 诊断，实得 ${JSON.stringify(cleanBufferRun.diagnostics)}`);
        }
        if (cleanBufferRun.tempPath && existsSync(cleanBufferRun.tempPath)) fail(`脏缓冲区通过样例临时文件未删除：${cleanBufferRun.tempPath}`);

        const tempLeftovers = readdirSync(tempDir).filter((name) => name.startsWith(".mortise-check-"));
        if (tempLeftovers.length) fail(`临时检查文件残留：${tempLeftovers.join(" ")}`);

        const cli = await compiler.runCompiler(compilerExe, okFile, { timeout: 20000, extraArgs: ["--lib", "demo.lib.libgreet"] });
        const cliDiag = cli.diagnostics.find((d) => d.code === "cli");
        if (cli.ok || !cliDiag || cliDiag.line !== 0 || cliDiag.col !== 0) {
            fail(`真实编译器集成：缺库参数应得到 cli 文件级诊断，实得 ${JSON.stringify(cli.diagnostics)}`);
        }

        const showcase = resolve(root, "samples", "showcase.mortise");
        if (!existsSync(showcase)) fail("samples/showcase.mortise 不存在");
        else {
            const res = await compiler.runCompiler(compilerExe, showcase, { timeout: 30000, cwd: repoRoot });
            if (!res.ok || res.diagnostics.length) {
                const detail = res.diagnostics.map((d) => `${d.code}@${d.line + 1}:${d.col + 1} ${d.message}`).join(" / ");
                fail(`samples/showcase.mortise 编译器检查未通过（期望 0 诊断）：${detail || res.stderr.trim()}`);
            }
        }
        sectionDone(before, "真实编译器集成：sema / 词法 / 语法 / 多错误 / warning 忽略 / 脏缓冲区临时快照 / 缺库 CLI 级错误 / showcase.mortise 全部符合预期");
    } finally {
        rmSync(tempDir, { recursive: true, force: true });
    }
}

/* ---------- 9b 形参名行内提示纯逻辑（src/inlay.js） ---------- */

{
    const before = problems.length;
    const { parameterHints } = require(resolve(root, "src/inlay.js"));
    const text = [
        "package a;",
        "s32 twice(s32 x) { return x * 2; }",
        "s32 f(s32 base, s32 step) { return base; }",
        "s32 main() { return twice(2) + f(1, 3); }",
        "",
    ].join("\n");
    const hints = parameterHints(text, [
        { name: "twice", params: ["x"] },
        { name: "f", params: ["base", "step"] },
    ]);
    const callLine = 3;
    const want = [
        { line: callLine, label: "x:" },
        { line: callLine, label: "base:" },
        { line: callLine, label: "step:" },
    ];
    if (hints.length !== want.length) fail(`parameterHints 数量不对：${JSON.stringify(hints)}`);
    for (const w of want) {
        if (!hints.some((h) => h.line === w.line && h.label === w.label))
            fail(`parameterHints 缺 ${w.label}（行 ${w.line}）`);
    }
    if (hints.some((h) => h.line === 1 || h.line === 2)) fail("parameterHints 不应在函数定义处提示");
    if (parameterHints("package a;\ns32 main() { return 1; }\n", [{ name: "twice", params: ["x"] }]).length !== 0)
        fail("parameterHints 对未出现的函数不应提示");
    if (parameterHints("", [{ name: "f", params: ["x"] }]).length !== 0) fail("parameterHints 空文本应为空");
    /* 实参个数不匹配不提示 */
    if (parameterHints("package a;\ns32 main() { return f(1); }\n", [{ name: "f", params: ["a", "b"] }]).length !== 0)
        fail("parameterHints 实参个数不匹配时不应提示");
    /* 实参文本与形参名相同不提示 */
    if (parameterHints("package a;\ns32 main() { s32 x = 1; return f(x); }\n", [{ name: "f", params: ["x"] }]).length !== 0)
        fail("parameterHints 实参名等于形参名时不应提示");
    sectionDone(before, "形参名行内提示纯逻辑合法（调用点提示 / 定义处与不匹配不提示）");
}

/* ---------- 10 package.json 一致性 ---------- */

before = problems.length;
let pkg = null;
try {
    pkg = JSON.parse(readFileSync(resolve(root, "package.json"), "utf8"));
} catch (err) {
    fail(`package.json 无法解析：${err.message}`);
}
if (pkg) {
    const props = pkg?.contributes?.configuration?.properties ?? {};
    const codeSettings = Array.isArray(ext.SETTINGS) ? ext.SETTINGS : [];
    if (!codeSettings.length) fail("extension.js 未导出 SETTINGS");
    for (const key of codeSettings) {
        if (!(key in props)) fail(`package.json contributes.configuration.properties 缺设置项 ${key}（待 packaging-docs 完成）`);
    }
    for (const key of Object.keys(props)) {
        if (!codeSettings.includes(key)) fail(`extension.js 的 SETTINGS 未覆盖 package.json 的设置项 ${key}`);
    }
    const commands = (pkg?.contributes?.commands ?? []).map((cmd) => cmd.command);
    if (!commands.includes("mortise.checkFile")) fail("package.json contributes.commands 缺 mortise.checkFile");
    if (!ext.COMMANDS.includes("mortise.checkFile")) fail("extension.js 的 COMMANDS 缺 mortise.checkFile");
    if (!ext.COMMANDS.includes("mortise.openDoc")) fail("extension.js 的 COMMANDS 缺 mortise.openDoc");
    for (const id of ext.COMMANDS) {
        /* 用户可见命令（非内部）必须出现在 contributes.commands 里 */
        if (id === "mortise.openDoc" || id === "mortise.showReferences") continue;
        if (!commands.includes(id)) fail(`package.json contributes.commands 缺 ${id}`);
    }
    for (const id of ext.COMMANDS) {
        if (!extSource.includes(`registerCommand("${id}"`)) fail(`extension.js 没有注册命令 ${id}`);
    }
    /* README 的「设置」表必须与 package.json / 代码 SETTINGS 一一对应（键名与数量一致） */
    const readmeSource = readFileSync(resolve(root, "README.md"), "utf8");
    /* 只取「## 设置」到下一个二级标题之间的表格，避免把「命令与状态栏」等其它表里的
     * `mortise.xxx` 误当成设置项（新增命令表后暴露） */
    const settingsStart = readmeSource.indexOf("## 设置");
    const settingsEnd = settingsStart < 0 ? -1 : readmeSource.indexOf("\n## ", settingsStart + 4);
    const settingsSection = settingsStart < 0 ? "" : readmeSource.slice(settingsStart, settingsEnd < 0 ? readmeSource.length : settingsEnd);
    const readmeSettings = [...settingsSection.matchAll(/^\|\s*`(mortise\.[A-Za-z0-9_.]+)`\s*\|/gm)]
        .map((m) => m[1]);
    if (readmeSettings.length !== codeSettings.length) {
        fail(`README「设置」表 ${readmeSettings.length} 项，与代码 SETTINGS ${codeSettings.length} 项不一致`);
    }
    /* README 的「命令与状态栏」表必须与代码 COMMANDS 一一对应：
     * 一行可以写多个命令（如 `mortise.openDoc` / `mortise.showReferences`），逐个抽取后双向比对 */
    const cmdStart = readmeSource.indexOf("## 命令与状态栏");
    const cmdEnd = cmdStart < 0 ? -1 : readmeSource.indexOf("\n## ", cmdStart + 4);
    const cmdSection = cmdStart < 0 ? "" : readmeSource.slice(cmdStart, cmdEnd < 0 ? readmeSource.length : cmdEnd);
    const readmeCommands = [];
    for (const line of cmdSection.split("\n")) {
        if (!line.startsWith("|")) continue;
        for (const m of line.matchAll(/`(mortise\.[A-Za-z0-9_]+)`/g)) readmeCommands.push(m[1]);
    }
    if (!cmdSection) fail("README 缺「## 命令与状态栏」小节");
    const uniqReadmeCommands = [...new Set(readmeCommands)];
    for (const id of ext.COMMANDS) {
        if (!uniqReadmeCommands.includes(id)) fail(`README「命令与状态栏」表缺命令 ${id}`);
    }
    for (const id of uniqReadmeCommands) {
        if (!ext.COMMANDS.includes(id)) fail(`README「命令与状态栏」表多出代码没有的命令 ${id}`);
    }
    /* 每个用户可见命令（非内部）还要出现在 package.json contributes.commands 里（上面已查），
     * 并确认 README 该命令所在行里有命令面板标题（`Mortise: ...`）或明确标注内部命令 */
    for (const line of cmdSection.split("\n")) {
        if (!line.startsWith("|")) continue;
        const ids = [...line.matchAll(/`(mortise\.[A-Za-z0-9_]+)`/g)].map((m) => m[1]);
        const isInternal = /内部命令/.test(line);
        if (ids.length && !ids.some((id) => id === "mortise.openDoc" || id === "mortise.showReferences") &&
            !/Mortise:/.test(line) && !isInternal) {
            fail(`README 命令表行缺少命令面板标题（Mortise: …）：${line.slice(0, 60)}…`);
        }
    }

    for (const key of codeSettings) {
        if (!readmeSettings.includes(key)) fail(`README「设置」表缺 ${key}`);
    }
    for (const key of readmeSettings) {
        if (!codeSettings.includes(key)) fail(`README「设置」表多出代码没有的 ${key}`);
    }
    sectionDone(before, `package.json 设置 ${Object.keys(props).length} 项与代码 SETTINGS、README「设置」表一致，命令 mortise.checkFile / openDoc 已注册`);
}

/* ---------- 11 snippets 结构校验 ---------- */

before = problems.length;
const snippetsFile = resolve(root, "snippets", "mortise.json");
if (!existsSync(snippetsFile)) {
    fail("snippets/mortise.json 缺失（待 C 完成）");
} else {
    let snippets = null;
    try {
        snippets = JSON.parse(readFileSync(snippetsFile, "utf8"));
    } catch (err) {
        fail(`snippets/mortise.json 不是合法 JSON：${err.message}`);
    }
    if (snippets) {
        const entries = Object.entries(snippets);
        if (!entries.length) fail("snippets/mortise.json 没有任何片段");
        for (const [name, snippet] of entries) {
            if (!snippet || typeof snippet !== "object" || Array.isArray(snippet)) {
                fail(`片段 ${name} 不是对象`);
                continue;
            }
            const prefixOk = typeof snippet.prefix === "string" && snippet.prefix !== "" ||
                Array.isArray(snippet.prefix) && snippet.prefix.length > 0 && snippet.prefix.every((p) => typeof p === "string" && p !== "");
            if (!prefixOk) fail(`片段 ${name} 的 prefix 必须是字符串或字符串数组`);
            const bodyOk = typeof snippet.body === "string" ||
                Array.isArray(snippet.body) && snippet.body.length > 0 && snippet.body.every((line) => typeof line === "string");
            if (!bodyOk) fail(`片段 ${name} 的 body 必须是字符串或字符串数组`);
            if (typeof snippet.description !== "string" || snippet.description.trim() === "") {
                fail(`片段 ${name} 缺 description`);
            }
        }
        sectionDone(before, `snippets/mortise.json ${entries.length} 条片段结构合法`);
    } else {
        fail("snippets/mortise.json 内容为空（待 C 完成）");
    }
}

/* ---------- 11b import 补全数据（src/imports.js） ---------- */

{
    const before = problems.length;
    const { STDLIB_NAMESPACES, importPathPrefix, filterNamespaces } = require(resolve(root, "src/imports.js"));
    if (!Array.isArray(STDLIB_NAMESPACES) || STDLIB_NAMESPACES.length === 0) {
        fail("imports.js 的 STDLIB_NAMESPACES 为空");
    } else {
        const dup = STDLIB_NAMESPACES.filter((n, i) => STDLIB_NAMESPACES.indexOf(n) !== i);
        if (dup.length) fail(`STDLIB_NAMESPACES 有重复项：${dup.join(", ")}`);
        /* 条目允许多段：标准库按 Java 风格分层（`mortise.util.concurrent.executor`、`mortise.net.socket`）；
         * 一个库 = 一个文件（net 不拆：拆开会让 --gc 的类裁剪失效） */
        for (const ns of STDLIB_NAMESPACES)
            if (!/^mortise(\.[a-z][a-z0-9]*)+$/.test(ns))
                fail(`STDLIB_NAMESPACES 项格式不对：${ns}`);
        /* 仓库内核对：与 `stdlib/mortise` 下（各层子目录里）全部 .mortise 的 `package` + `library namespace` 一一对应 */
        const stdlibDir = resolve(repoRoot, "stdlib/mortise");
        if (existsSync(stdlibDir)) {
            /* 递归扫描（标准库可分层）：命名空间由文件里的 `package` + `library namespace` 决定 */
            const actual = [];
            const walk = (dir) => {
                for (const ent of readdirSync(dir, { withFileTypes: true })) {
                    if (ent.name.startsWith(".")) continue;
                    const full = join(dir, ent.name);
                    if (ent.isDirectory()) { walk(full); continue; }
                    if (!ent.isFile() || !ent.name.endsWith(".mortise")) continue;
                    const text = readFileSync(full, "utf8");
                    const pkg = /^\s*package\s+([A-Za-z0-9_.]+)\s*;/m.exec(text);
                    const ns = /^\s*library\s+namespace\s+([A-Za-z0-9_]+)\s*;/m.exec(text);
                    /* 同一 namespace 可以分布在多个文件（接口拆分是正常写法，如
                     * `util/iterable.mortise` 与 `util/collection.mortise` 同属一个 package+namespace）：
                     * 这里按**去重后的命名空间集合**比对，不能按文件数比对 */
                    if (pkg && ns) actual.push(`${pkg[1]}.${ns[1]}`);
                }
            };
            walk(stdlibDir);
            const uniq = (list) => [...new Set(list)].sort();
            const actualNames = uniq(actual);
            const declared = uniq(STDLIB_NAMESPACES);
            actual.length = 0;
            actual.push(...actualNames);
            if (actual.join("|") !== declared.join("|"))
                fail(`STDLIB_NAMESPACES 与 stdlib 不一致：缺 [${actual.filter((x) => !declared.includes(x)).join(", ")}]，多 [${declared.filter((x) => !actual.includes(x)).join(", ")}]`);
        }
        /* 纯函数行为 */
        if (importPathPrefix("import mortise.util.m") !== "mortise.util.m") fail("importPathPrefix 未识别 import 前缀");
        if (importPathPrefix("import mortise.util.concurrent.executor::*;") !== null) fail("importPathPrefix 不应匹配已到 :: 的行");
        if (importPathPrefix("s32 main() {") !== null) fail("importPathPrefix 不应匹配普通代码行");
        /* 前缀过滤：`mortise.util.m` 只该命中 map（math 在核心层，迁移后不再共享前缀） */
        const f1 = filterNamespaces([...STDLIB_NAMESPACES, "ws.mlib"], "mortise.util.m");
        if (f1.join("|") !== "mortise.util.map") fail(`filterNamespaces 前缀过滤不对：${f1.join(", ")}`);
        /* 分层前缀：`mortise.io.` 命中全部 3 个 I/O 库，且不混入工作区命名空间 */
        const f2 = filterNamespaces([...STDLIB_NAMESPACES, "ws.mlib"], "mortise.io.");
        if (f2.join("|") !== "mortise.io.fs|mortise.io.path|mortise.io.stdio") fail(`filterNamespaces 分层前缀不对：${f2.join(", ")}`);
        /* 顶层前缀 `mortise.` 命中整张表（去重后数量一致） */
        const f3 = filterNamespaces([...STDLIB_NAMESPACES, "ws.mlib", "mortise.util.map"], "mortise.");
        if (f3.length !== STDLIB_NAMESPACES.length) fail(`filterNamespaces 顶层前缀应命中 ${STDLIB_NAMESPACES.length} 项，实得 ${f3.length}`);
        if (f3.includes("ws.mlib")) fail("filterNamespaces 顶层前缀不应混入工作区命名空间");
        /* 核心层不含迁移前的旧路径（`mortise.lang.util.*` / `mortise.lang.io`） */
        const coreNames = STDLIB_NAMESPACES.filter((ns) => ns.startsWith("mortise.lang.")).sort();
        const wantCore = ["mortise.lang.arrays", "mortise.lang.bits", "mortise.lang.buffer", "mortise.lang.math", "mortise.lang.std", "mortise.lang.system"];
        if (coreNames.join("|") !== wantCore.join("|")) fail(`mortise.lang 层应为 ${wantCore.length} 个核心库，实得：${coreNames.join(", ")}`);
        const f4 = filterNamespaces(["a.b", "a.b", "a.c"], "a.");
        if (f4.join("|") !== "a.b|a.c") fail(`filterNamespaces 去重/排序不对：${f4.join(", ")}`);
        sectionDone(before, `import 补全数据合法（${STDLIB_NAMESPACES.length} 个标准库命名空间，前缀/去重行为已测）`);
    }
}

/* ---------- 11 MCP 配置生成（纯函数） ---------- */

before = problems.length;
{
    const server = mcpconfig.mcpServerPath(root);
    if (!server.endsWith(join("src", "mcp", "server.mjs"))) fail(`mcpServerPath 形状不对：${server}`);
    if (!existsSync(server)) fail(`MCP 服务器入口不存在：${server}`);
    const base = mcpconfig.buildMcpConfig({ extensionRoot: root });
    const baseArgs = base?.mcpServers?.mortise?.args ?? [];
    if (base?.mcpServers?.mortise?.command !== process.execPath) fail("默认 command 不是当前 Node 可执行文件");
    if (baseArgs.length !== 1 || baseArgs[0] !== server) fail(`默认参数应只有服务器入口：${JSON.stringify(baseArgs)}`);
    const full = mcpconfig.buildMcpConfig({
        extensionRoot: root, root: "/tmp/ws", compiler: "/tmp/compiler/build/mortisec", nodePath: "/usr/bin/node",
    });
    const args = full?.mcpServers?.mortise?.args ?? [];
    const expect = [server, "--root", "/tmp/ws", "--compiler", "/tmp/compiler/build/mortisec"];
    if (args.join("\u0000") !== expect.join("\u0000")) fail(`带 root/compiler 的参数序列不符：${JSON.stringify(args)}`);
    if (full.mcpServers.mortise.command !== "/usr/bin/node") fail("nodePath 覆盖未生效");
    const json = mcpconfig.buildMcpConfigJson({ extensionRoot: root, root: "/tmp/ws" });
    let parsed = null;
    try { parsed = JSON.parse(json); } catch (err) { fail(`buildMcpConfigJson 输出不是合法 JSON：${err.message}`); }
    if (!parsed?.mcpServers?.mortise) fail("buildMcpConfigJson 缺 mcpServers.mortise");
    sectionDone(before, "MCP 配置生成 OK（默认/带 root+compiler/JSON 可解析）");
}

/* ---------- 12 输出 ---------- */

if (typeof ext.activate !== "function" || typeof ext.deactivate !== "function") {
    fail("extension.js 未导出 activate / deactivate");
} else if (problems.length === 0) {
    notes.push("src/ 模块在无 vscode 环境下可 require，activate / deactivate 已导出");
}

for (const n of notes) console.log(`· ${n}`);
if (problems.length) {
    for (const p of problems) console.log(`错误：${p}`);
    console.log(`扩展自检失败：${problems.length} 项`);
    process.exit(1);
}
console.log("扩展自检通过");
