#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 工作区诊断扁平化自检（纯函数，无 VS Code）
 *
 * 覆盖 src/workspacediag.js：
 *  1 有诊断的 full 项 → byUri 扁平条目（0-based 行列、length 优先取 range 宽度，缺省取符号名长度）
 *  2 无诊断项 / unchanged 项被过滤；统计字段正确
 *  3 severity 夹取到 0..3；source 缺省 mortise、code 转字符串
 *  4 summarize 文案（含 truncated）
 *
 * 用法：cd vscode-mortise && node tools/check-workspacediag.mjs
 */
import { createRequire } from "node:module";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);
const w = require(resolve(root, "src", "workspacediag.js"));

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);
const sectionDone = (before, message) => { if (problems.length === before) notes.push(message); };

let before = problems.length;
{
    const report = {
        items: [
            {
                uri: "file:///a.mortise", kind: "full", version: 3,
                diagnostics: [
                    { range: { start: { line: 1, character: 2 }, end: { line: 1, character: 8 } }, severity: 0, message: "undefined identifier 'nope'", code: 42 },
                    { range: { start: { line: 4, character: 0 }, end: { line: 5, character: 0 } }, severity: 1, message: "未使用变量 x" },
                ],
            },
            { uri: "file:///b.mortise", kind: "full", diagnostics: [] },
            { uri: "file:///c.mortise", kind: "unchanged", resultId: "r1" },
        ],
    };
    const flat = w.reportToDiagnostics(report);
    if (flat.fileCount !== 3) fail(`fileCount 应为 3，实得 ${flat.fileCount}`);
    if (flat.diagnosticCount !== 2) fail(`diagnosticCount 应为 2，实得 ${flat.diagnosticCount}`);
    if (flat.filesWithDiagnostics !== 1) fail(`filesWithDiagnostics 应为 1，实得 ${flat.filesWithDiagnostics}`);
    if (flat.byUri.length !== 1 || flat.byUri[0].uri !== "file:///a.mortise") fail("byUri 只应含 a.mortise");
    const [d0, d1] = flat.byUri[0].diagnostics;
    if (!eq(d0, { line: 1, col: 2, length: 6, severity: 0, message: "undefined identifier 'nope'", source: "mortise", code: "42" }))
        fail(`首条诊断转换不对：${JSON.stringify(d0)}`);
    if (d1.length !== 1) fail(`跨行 range 的 length 应回退到符号名长度（无引号 → 1），实得 ${d1.length}`);
    if (d1.severity !== 1) fail(`severity 映射不对：${d1.severity}`);
    if (d1.code !== undefined) fail("无 code 的诊断不应带 code");
}
sectionDone(before, "扁平化 OK（0-based 行列 / length 取宽或符号名 / 过滤 unchanged 与无诊断项 / 统计）");

before = problems.length;
{
    if (w.symbolLength("undefined function 'add'") !== 3) fail("symbolLength 取符号名失败");
    if (w.symbolLength("no quotes here") !== 1) fail("symbolLength 无符号时应为 1");
    const sev = w.toFlatDiagnostic({ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } }, severity: 99, message: "m" });
    if (sev.severity !== 3) fail(`severity 应夹到 3，实得 ${sev.severity}`);
    const neg = w.toFlatDiagnostic({ range: { start: { line: -5, character: -2 }, end: { line: -5, character: 0 } }, severity: -1, message: "m" });
    if (neg.line !== 0 || neg.col !== 0 || neg.severity !== 0) fail(`负行列/severity 应夹到 0：${JSON.stringify(neg)}`);
}
sectionDone(before, "边界处理 OK（severity 夹取 / 负行列归零 / symbolLength 回退）");

before = problems.length;
{
    const report = { items: [
        { uri: "file:///a.mortise", kind: "full", diagnostics: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 3 } }, severity: 0, message: "bad" }] },
        { uri: "file:///b.mortise", kind: "full", diagnostics: [] },
    ] };
    const text = w.summarize(report);
    if (!text.includes("2 个文件") || !text.includes("1 条诊断") || !text.includes("1 个文件有诊断")) fail(`summarize 文案不对：${text}`);
    if (w.summarize(report, { truncated: true }).includes("已截断") === false) fail("summarize truncated 未体现");
    if (w.summarize(null) !== "工作区 0 个文件、0 条诊断（0 个文件有诊断）") fail(`空报告文案不对：${w.summarize(null)}`);
}
sectionDone(before, "summarize OK（常规 / truncated / 空报告）");

before = problems.length;
{
    const a = { uri: "file:///a", diagnostics: [{ line: 0, col: 0, length: 1, severity: 0, message: "a", source: "mortise" }] };
    const b = { uri: "file:///b", diagnostics: [{ line: 0, col: 0, length: 1, severity: 0, message: "b", source: "mortise" }] };
    const base = [a, b];
    const replaced = w.upsertEntry(base, "file:///a", [{ line: 2, col: 1, length: 3, severity: 1, message: "a2", source: "mortise" }]);
    if (replaced.length !== 2) fail(`upsert 替换应保持 2 条，实得 ${replaced.length}`);
    if (replaced[0].uri !== "file:///a" || replaced[0].diagnostics[0].message !== "a2") fail("upsert 未在原位置替换");
    if (replaced[1].uri !== "file:///b") fail("upsert 替换影响到了其它条目");
    if (base[0].diagnostics[0].message !== "a") fail("upsert 不应修改入参数组");
    const removed = w.upsertEntry(base, "file:///a", []);
    if (removed.length !== 1 || removed[0].uri !== "file:///b") fail("upsert 空诊断应删除该条目");
    const added = w.upsertEntry(base, "file:///c", [{ line: 0, col: 0, length: 1, severity: 0, message: "c", source: "mortise" }]);
    if (added.length !== 3 || added[2].uri !== "file:///c") fail("upsert 新 uri 应追加到末尾");
    if (w.upsertEntry(null, "file:///x", []).length !== 0) fail("upsert 空列表应返回空数组");
}
sectionDone(before, "upsertEntry OK（原位置替换 / 空诊断删除 / 新增追加 / 不改入参）");

const passed = problems.length === 0;
console.log(`工作区诊断扁平化：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
