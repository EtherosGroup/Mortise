#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP 工具清单 ↔ README 一致性检查（无网络、不需要编译器）
 *
 *  ① `src/mcp/tools.mjs` 的 TOOL_DEFS 里每个工具都必须在 README「### 工具」表里有同名行；
 *  ② README 表里的每一行也必须是真实存在的工具（防止文档承诺不存在的工具）；
 *  ③ 数量一致；每个工具的**必填参数**名字必须出现在该行里（防止参数改了文档没改）；
 *  ④ 每个工具都要有 description / inputSchema / annotations / outputSchema
 *
 * 用法：cd vscode-mortise && node tools/check-mcp-docs.mjs
 */
import { readFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const readme = readFileSync(join(root, "README.md"), "utf8");
const { TOOL_DEFS } = await import(join(root, "src/mcp/tools.mjs"));

const problems = [];
const notes = [];
const fail = (m) => problems.push(m);

/* README 的 MCP 工具表：只取「### 工具」小节里的 `| \`mortise_...\` |` 行 */
const sectionStart = readme.indexOf("### 工具");
const sectionEnd = sectionStart < 0 ? -1 : readme.indexOf("\n### ", sectionStart + 5);
const section = sectionStart < 0 ? "" : readme.slice(sectionStart, sectionEnd < 0 ? readme.length : sectionEnd);
if (!section) fail("README 缺「### 工具」小节");

const rows = new Map();
for (const m of section.matchAll(/^\|\s*`(mortise_[a-z_]+)`\s*\|(.*)$/gm)) {
    rows.set(m[1], m[2]);
}

const names = TOOL_DEFS.map((t) => t.name);
for (const name of names) {
    if (!rows.has(name)) fail(`README MCP 工具表缺工具：${name}`);
}
for (const name of rows.keys()) {
    if (!names.includes(name)) fail(`README MCP 工具表多出未实现的工具：${name}`);
}
if (rows.size !== names.length) fail(`README 工具表 ${rows.size} 行 ≠ TOOL_DEFS ${names.length} 个工具`);

for (const tool of TOOL_DEFS) {
    const row = rows.get(tool.name);
    if (!row) continue;
    if (!String(tool.description ?? "").trim()) fail(`工具 ${tool.name} 缺 description`);
    if (!tool.inputSchema || tool.inputSchema.type !== "object") fail(`工具 ${tool.name} 缺 inputSchema`);
    if (!tool.annotations) fail(`工具 ${tool.name} 缺 annotations`);
    if (!tool.outputSchema) fail(`工具 ${tool.name} 缺 outputSchema`);
    for (const req of tool.inputSchema?.required ?? []) {
        if (!row.includes(req)) fail(`工具 ${tool.name} 的必填参数 '${req}' 未写进 README 该行`);
    }
    /* 行内出现的反引号参数名都应能对上 schema 的某个属性（宽松：允许 options.x 这类写法） */
    const props = Object.keys(tool.inputSchema?.properties ?? {});
    for (const m of row.matchAll(/`([A-Za-z_][A-Za-z0-9_.]*)`/g)) {
        const token = m[1];
        if (token === tool.name) continue;
        const base = token.split(".")[0];
        if (props.includes(base) || props.includes(token)) continue;
        if (["true", "false"].includes(token)) continue;
        /* 允许描述性文字里的代码片段（如 --warnings / mortisec 等）：只提示不判失败 */
        if (token.startsWith("--") || token.startsWith("mortise")) continue;
        fail(`工具 ${tool.name} 的 README 行提到 '\`${token}\`'，但 inputSchema 没有该参数`);
    }
}

if (problems.length === 0) {
    const readonly = TOOL_DEFS.filter((t) => t.annotations?.readOnlyHint).length;
    notes.push(`MCP 工具 ↔ README 一致（${TOOL_DEFS.length} 个工具，${readonly} 个只读；必填参数均已记录）`);
}

const passed = problems.length === 0;
console.log(`MCP 文档：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
