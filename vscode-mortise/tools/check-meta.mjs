#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 自检体系自身的元检查（防止「新增一个检查工具却忘了接进门禁」）
 *
 *  1 tools/check-*.mjs 与 src/mcp/server.mjs / src/lsp/server.js 之外，每个 check-*.mjs
 *     都必须有对应的 `check:<name>` npm 脚本；
 *  2 每个 `check:<name>` 脚本必须出现在 `check` 聚合脚本里（少数**有意排除**的除外，
 *     如 check:corpus / check:engine —— 它们更重或需要外部环境）；
 *  3 README 的「自检」小节必须列出这些脚本（`npm run check:<name>` 形式的行）；
 *  4 `check` 聚合链里出现的每个 tools/check-*.mjs 都必须真实存在
 *
 * 用法：cd vscode-mortise && node tools/check-meta.mjs
 */
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");

const problems = [];
const notes = [];
const fail = (m) => problems.push(m);

const pkg = JSON.parse(readFileSync(join(root, "package.json"), "utf8"));
const scripts = pkg.scripts ?? {};
const aggregate = String(scripts.check ?? "");
if (!aggregate) fail("package.json 缺 check 聚合脚本");

/* 只做「更重或依赖外部环境」的检查，允许不进默认门禁 */
const INTENTIONALLY_EXCLUDED = new Set(["corpus", "engine"]);
/* 文件名与脚本名不一致的历史别名（工具名 → 脚本名） */
const SCRIPT_ALIAS = { "with-vscode-engine": "engine", "stdlib-detect": "stdlib" };
/* 组合脚本：没有独立工具文件（是对其它工具带不同参数的再组合） */
const COMPOSITE_SCRIPTS = new Set(["corpus"]);

const checkTools = readdirSync(join(root, "tools"))
    .filter((f) => /^check-.*\.mjs$/.test(f))
    .map((f) => f.replace(/^check-/, "").replace(/\.mjs$/, ""))
    .sort();
if (!checkTools.length) fail("tools/ 下没有 check-*.mjs");

/* 1 工具 ↔ 脚本 */
const scriptNameOf = (toolName) => SCRIPT_ALIAS[toolName] ?? toolName;
const toolNameOfScript = (scriptName) => {
    for (const [tool, script] of Object.entries(SCRIPT_ALIAS)) if (script === scriptName) return tool;
    return scriptName;
};
for (const name of checkTools) {
    const script = `check:${scriptNameOf(name)}`;
    if (!scripts[script]) fail(`tools/check-${name}.mjs 没有对应的 npm 脚本 ${script}`);
}
for (const key of Object.keys(scripts)) {
    if (!key.startsWith("check:")) continue;
    const short = key.slice("check:".length);
    if (COMPOSITE_SCRIPTS.has(short)) continue;
    const tool = toolNameOfScript(short);
    if (!checkTools.includes(tool)) fail(`脚本 ${key} 没有对应的 tools/check-${tool}.mjs`);
}

/* 2 脚本 ↔ 聚合链 */
for (const name of checkTools) {
    if (INTENTIONALLY_EXCLUDED.has(scriptNameOf(name))) continue;
    const tool = `tools/check-${name}.mjs`;
    if (!aggregate.includes(tool)) fail(`check 聚合脚本未包含 ${tool}（若有意排除，请加入 check-meta.mjs 的 INTENTIONALLY_EXCLUDED）`);
}

/* 3 README 自检小节列出脚本 */
const readme = readFileSync(join(root, "README.md"), "utf8");
/* 只用**恰好二级**的标题定位（README 里还有 MCP 小节的「### 自检」，indexOf 会误命中） */
const headingMatch = /^## 自检$/m.exec(readme);
const start = headingMatch ? headingMatch.index : -1;
const end = start < 0 ? -1 : readme.indexOf("\n## ", start + 4);
const section = start < 0 ? "" : readme.slice(start, end < 0 ? readme.length : end);
if (!section) fail("README 缺「## 自检」小节");
/* README 自检小节要提到每个工具文件（表格里的 `npm run check` 那一行列了完整链路），
 * 以及聚合命令本身——不求逐个列 `npm run check:xxx`（那属于「怎么单独跑」的可选说明） */
if (!section.includes("npm run check")) fail("README「自检」小节未提到 `npm run check`");
for (const name of checkTools) {
    const tool = `tools/check-${name}.mjs`;
    if (!section.includes(tool) && !section.includes(`check:${scriptNameOf(name)}`))
        fail(`README「自检」小节既没提 ${tool} 也没提 check:${scriptNameOf(name)}`);
}

/* 4 聚合链里引用的工具文件必须存在 */
for (const m of aggregate.matchAll(/tools\/(check-[A-Za-z0-9_-]+\.mjs)/g)) {
    if (!existsSync(join(root, "tools", m[1]))) fail(`check 聚合脚本引用了不存在的文件：tools/${m[1]}`);
}

if (problems.length === 0) {
    const inAggregate = checkTools.filter((n) => aggregate.includes(`tools/check-${n}.mjs`)).length;
    notes.push(`自检体系一致（${checkTools.length} 个 check 工具，${inAggregate} 个在默认门禁里，${INTENTIONALLY_EXCLUDED.size} 个有意排除）`);
}

const passed = problems.length === 0;
console.log(`自检元检查：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
