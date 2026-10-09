#!/usr/bin/env node
/*
 * 扩展逻辑自检（纯 Node，不需要 VS Code）
 *
 * 1  关键字表与规范 §2.3 逐字一致（多一个少一个都报错），且每项都有中文名 / 图标 / 语义 / 规范出处
 * 2  图标 id 必须是真实 codicon（在 VS Code 安装目录里找 codicon.css 校验；找不到则跳过该项）
 * 3  简单语法规则诊断的单测：跳转之后的不可达语句、括号不平衡，含不该报的合法写法
 * 4  require 得动 src/ 下的模块（extension.js 不能在无 vscode 环境下崩溃）
 *
 * 用法：cd vscode-mortise && node tools/check-extension.mjs
 */

import { createRequire } from "node:module";
import { existsSync, readFileSync, readdirSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);

const problems = [];
const notes = [];
const fail = (m) => problems.push(m);

const { KEYWORDS, keywordOf } = require(resolve(root, "src/keywords.js"));
const { lintText } = require(resolve(root, "src/lint.js"));
const ext = require(resolve(root, "src/extension.js"));

/* ---------- 1 关键字表 vs 规范 ---------- */

const spec = readFileSync(resolve(root, "..", "mortise-spec.md"), "utf8");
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
if (typeof keywordOf("transform")?.name !== "string") fail("keywordOf 查询失败");
if (keywordOf("transform")?.name !== "转换为") fail("transform 的中文名不是「转换为」");
if (!problems.length) notes.push(`关键字表 ${KEYWORDS.length} 个，与规范 §2.3 逐字一致`);

/* ---------- 2 图标 id 校验 ---------- */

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
if (css) {
    const ids = new Set([...readFileSync(css, "utf8").matchAll(/codicon-([a-z0-9-]+)/g)].map((m) => m[1]));
    const badIcons = [...new Set(KEYWORDS.map((k) => k.icon))].filter((i) => !ids.has(i));
    if (badIcons.length) fail(`图标 id 不是真实 codicon：${badIcons.join(" ")}`);
    else notes.push(`图标 ${new Set(KEYWORDS.map((k) => k.icon)).size} 个，均在 VS Code codicon 表内（${ids.size} 个 id）`);
} else {
    notes.push("未找到 VS Code codicon.css，跳过图标校验");
}

/* ---------- 3 语法规则单测 ---------- */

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
if (!problems.length) notes.push(`语法规则单测 ${cases.length} 条，全部符合预期`);

/* ---------- 3b 误报率（--corpus）：拿编译器真实用例当合法代码语料 ---------- */

if (process.argv.includes("--corpus")) {
    const testsDir = resolve(root, "..", "compiler", "tests");
    const walk = (dir) => readdirSync(dir, { withFileTypes: true }).flatMap((e) =>
        e.isDirectory() ? walk(join(dir, e.name)) : [join(dir, e.name)]);
    const files = walk(testsDir).filter((f) => f.endsWith(".mortise"));
    const hits = [];
    for (const f of files) {
        for (const d of lintText(readFileSync(f, "utf8"))) hits.push(`${f.slice(testsDir.length + 1)}:${d.line} ${d.code}`);
    }
    /* 预算：真实用例里允许的命中数（当前 1 条真阳性：ex1.mortise 的 throw 之后 return） */
    const budget = 1;
    notes.push(`语料误报检查：${files.length} 个用例，命中 ${hits.length} 条（预算 ${budget}）`);
    if (hits.length > budget) {
        fail(`诊断在真实用例上命中 ${hits.length} 条，超过预算 ${budget}：${hits.slice(0, 5).join(" / ")}`);
    }
}

/* ---------- 4 悬停 / 补全数据 + 模块可用性 ---------- */

for (const kw of KEYWORDS) {
    const md = ext.hoverMarkdown(kw);
    if (!md.value.includes(`$(${kw.icon})`) || !md.value.includes(kw.name)) fail(`关键字 ${kw.id} 的悬停内容缺图标或名字`);
    if (md.supportThemeIcons !== true) fail(`关键字 ${kw.id} 的悬停没有开启主题图标`);
}
const hit = ext.keywordAt("    transform 5", 6);
if (!hit || hit.kw.id !== "transform") fail("keywordAt 在词首位置失败");
const inLine = ext.keywordsInLine("class A { } // class");
if (inLine.length !== 1) fail(`keywordsInLine 应只认出代码里的 class，实得 ${inLine.length} 个`);
if (!problems.length) notes.push("悬停 / 补全数据与光标取词检查通过");

/* ---------- 输出 ---------- */

for (const n of notes) console.log(`· ${n}`);
if (problems.length) {
    for (const p of problems) console.log(`错误：${p}`);
    console.log(`扩展自检失败：${problems.length} 项`);
    process.exit(1);
}
console.log("扩展自检通过");
