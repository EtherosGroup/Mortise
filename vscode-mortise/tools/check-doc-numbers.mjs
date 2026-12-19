#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 文档里的数字 ↔ 实现一致性
 *
 * 只校验「能从代码/测试里算出来的」那几个数字，避免文档写着旧值：
 *  ① MCP 工具数（`TOOL_DEFS.length`）
 *  ② MCP prompts 数（`server.mjs` 里 PROMPTS 条目数）
 *  ③ MCP 端到端组数（`tools/check-mcp.mjs` 里 `sectionDone(` 的调用数）
 *  ④ LSP 方法数（`src/lsp/server.js` 的 dispatch 分支数；与 `check-lsp-docs` 口径一致）
 *  ⑤ `docs/09` §2.4 的单行 bullet 长度（≤ 500 字符，防止又堆成长句）
 * 出现在 `docs/09-实现状态与路线图.md`、`docs/10-性能、体积与质量基线.md`、
 * `vscode-mortise/README.md` 里的「**N 个工具**」「**N 组端到端**」「**N 个内置 prompts**」
 * 「**N 个 LSP 方法**」都要与实算值一致
 *
 * 用法：cd vscode-mortise && node tools/check-doc-numbers.mjs
 */
import { readFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const repoRoot = resolve(root, "..");

const problems = [];
const notes = [];
const fail = (m) => problems.push(m);

const { TOOL_DEFS } = await import(join(root, "src", "mcp", "tools.mjs"));
const serverSrc = readFileSync(join(root, "src", "mcp", "server.mjs"), "utf8");
const mcpTestSrc = readFileSync(join(root, "tools", "check-mcp.mjs"), "utf8");
const lspServerSrc = readFileSync(join(root, "src", "lsp", "server.js"), "utf8");

/* ① 工具数 */
const toolCount = TOOL_DEFS.length;

/* ② prompts 数：PROMPTS 数组里 `name: "..."` 的个数（只数 PROMPTS 块） */
const promptsBlock = /const PROMPTS = \[([\s\S]*?)\n\];/.exec(serverSrc);
const promptCount = promptsBlock ? (promptsBlock[1].match(/^\s{8}name: "/gm) ?? []).length : 0;

/* ③ MCP 端到端组数：check-mcp.mjs 里 sectionDone(的出现次数 */
const mcpGroups = (mcpTestSrc.match(/sectionDone\(/g) ?? []).length;

/* ④ LSP 方法数：server.js 的 dispatch（if (method === "...") 与 case "..."） */
const dispatch = new Set();
for (const m of lspServerSrc.matchAll(/if \(method === "([^"]+)"\)/g)) dispatch.add(m[1]);
for (const m of lspServerSrc.matchAll(/case "([^"]+)":/g)) dispatch.add(m[1]);
const lspMethods = dispatch.size;

if (!toolCount) fail("算不出 MCP 工具数");
if (!promptCount) fail("算不出 prompts 数（PROMPTS 块结构变了？）");
if (!mcpGroups) fail("算不出 MCP 端到端组数");
if (!lspMethods) fail("算不出 LSP 方法数");

const docs = [
    ["docs/09-实现状态与路线图.md", join(repoRoot, "docs", "09-实现状态与路线图.md")],
    ["docs/10-性能、体积与质量基线.md", join(repoRoot, "docs", "10-性能、体积与质量基线.md")],
    ["vscode-mortise/README.md", join(root, "README.md")],
];

/* 每个口径：{ 文件模式，实算值，标签，正则 } */
/* 每种口径允许多种写法（不同文档的句式不同，例如 docs/10 表里是 `**23 组**（**13 工具** …`） */
const METRICS = [
    { label: "MCP 工具数", value: toolCount, patterns: [/\*\*(\d+) 个工具\*\*/g, /\*\*(\d+) 工具\*\*/g] },
    { label: "MCP 端到端组数", value: mcpGroups, patterns: [/\*\*(\d+) 组端到端\*\*/g, /端到端 \| \*\*(\d+) 组\*\*/g] },
    { label: "prompts 数", value: promptCount, patterns: [/\*\*(\d+) 个内置 prompts\*\*/g] },
    { label: "LSP 方法数", value: lspMethods, patterns: [/(\d+) 个 LSP 方法/g] },
];

const seen = new Set();
for (const [rel, abs] of docs) {
    const text = readFileSync(abs, "utf8");
    for (const metric of METRICS) {
        for (const pattern of metric.patterns) {
            pattern.lastIndex = 0;
            let m;
            while ((m = pattern.exec(text)) !== null) {
                const claimed = Number(m[1]);
                seen.add(metric.label);
                if (claimed !== metric.value) fail(`${rel}：${metric.label} 写作 ${claimed}，实际 ${metric.value}`);
            }
        }
    }
}
for (const metric of METRICS) {
    if (!seen.has(metric.label)) fail(`三份文档里都没出现「${metric.label}」的声明（无法校验）`);
}

/* ⑤ 可读性：docs/09 §2.4 的单行 bullet 不得超过 500 字符（防止再次堆积成 2000 字符的长句） */
{
    const doc09 = readFileSync(join(repoRoot, "docs", "09-实现状态与路线图.md"), "utf8");
    const secStart = doc09.indexOf("### 2.4 工具链/编辑器侧");
    const secEnd = secStart < 0 ? -1 : doc09.indexOf("\n## ", secStart);
    if (secStart < 0) fail("docs/09 缺「### 2.4 工具链/编辑器侧」小节");
    else {
        const section = doc09.slice(secStart, secEnd < 0 ? doc09.length : secEnd);
        for (const line of section.split("\n")) {
            if (!line.startsWith("- ")) continue;
            if (line.length > 500) fail(`docs/09 §2.4 单行 bullet 过长（${line.length} 字符 > 500）：${line.slice(0, 60)}…`);
        }
    }
}

if (problems.length === 0) {
    notes.push(`文档数字一致（${toolCount} 工具 / ${promptCount} prompts / ${mcpGroups} 组 MCP 端到端 / ${lspMethods} 个 LSP 方法，三份文档均一致）`);
    notes.push("docs/09 §2.4 单行 bullet 均 ≤ 500 字符（可读性）");
}

const passed = problems.length === 0;
console.log(`文档数字：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
