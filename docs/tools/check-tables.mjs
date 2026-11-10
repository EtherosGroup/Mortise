#!/usr/bin/env node
/*
 * 文档与 的**表格结构校验**
 *
 * 检查项：
 *   - 每张 markdown 表的表头 / 分隔行 / 数据行列数一致（`\|` 转义与反引号内的 `|` 不计）；
 *   - 分隔行形状合法（`| --- | --- |`）；
 * - 的编号行必须是**恰好 5 根竖线**（4 列：轮次｜内容｜备注｜验证）——
 *     历史上有两轮因为单元格里写了半角 `|` 把整行写坏，肉眼很难发现
 *
 * 用法：node docs/tools/check-tables.mjs
 */
import { readdirSync, readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const docsDir = resolve(here, "..");
const root = resolve(docsDir, "..");

/* 把一行拆成单元格（忽略 `\|` 与反引号内的 `|`） */
function cells(line) {
    const out = [];
    let cur = "";
    let inCode = false;
    for (let i = 0; i < line.length; i++) {
        const c = line[i];
        if (c === "\\" && line[i + 1] === "|") { cur += "|"; i++; continue; }
        if (c === "`") {
            let run = 1;
            while (line[i + run] === "`") run++;
            if (run < 3) inCode = !inCode;   /* 3 个以上反引号是普通文本（如 ` ```mortise ` 标签名） */
            cur += "`".repeat(run);
            i += run - 1;
            continue;
        }
        if (c === "|" && !inCode) { out.push(cur); cur = ""; continue; }
        cur += c;
    }
    out.push(cur);
    return out;
}

/* 未转义竖线计数（`\|` 不算；反引号内的 `|` 仍计入 —— 表格里也必须转义） */
function unescapedPipes(line) {
    let n = 0;
    for (let i = 0; i < line.length; i++) {
        if (line[i] === "\\" && line[i + 1] === "|") { i++; continue; }
        if (line[i] === "|") n++;
    }
    return n;
}

const problems = [];
let tables = 0;

function checkTable(file, startLine, rows) {
    tables++;
    const sep = rows[1];
    const n = cells(rows[0]).length;
    if (!/^\s*\|?\s*:?-{3,}:?\s*(\|\s*:?-{3,}:?\s*)+\|?\s*$/.test(sep)) {
        problems.push(`${file}:${startLine + 1} 表格缺少合法分隔行（第二行应为 | --- | --- |）`);
    }
    rows.forEach((r, i) => {
        const c = cells(r).length;
        if (c !== n)
            problems.push(`${file}:${startLine + i} 列数 ${c} ≠ 表头 ${n}：${r.trim().slice(0, 60)}`);
    });
}

for (const f of readdirSync(docsDir).filter((x) => x.endsWith(".md")).sort()) {
    const path = resolve(docsDir, f);
    const lines = readFileSync(path, "utf8").split("\n");
    let buf = [];
    let start = 0;
    let fence = false;
    lines.forEach((l, i) => {
        if (l.trim().startsWith("```")) fence = !fence;
        if (!fence && l.trim().startsWith("|")) {
            if (!buf.length) start = i;
            buf.push(l);
        } else if (buf.length) { checkTable(f, start, buf); buf = []; }
    });
    if (buf.length) checkTable(f, start, buf);
}

/* 编号行：恰好 5 根竖线 */
const handoff = resolve;
const hlines = readFileSync(handoff, "utf8").split("\n");
/* 只校验**以后**的行：更早的行里有一批是历史遗留的跨行/少列格式
 * （无法在不猜测作者意图的前提下安全重建），只计数提示。400 轮之后的行必须
 * 单行、以 `|` 结尾、恰好 5 根竖线 —— 这正是历史上反复写坏的那批 */
const STRICT_FROM = 400;
let legacy = 0;
hlines.forEach((l, i) => {
    const m = /^\|\s*(\d+)\s*\|/.exec(l);
    if (!m) return;
    if (Number(m[1]) < STRICT_FROM) { legacy++; return; }
    if (!l.trimEnd().endsWith("|")) {
        problems.push（${i + 1} 编号行未以 '|' 结尾：${l.slice(0, 60)}…`);
        return;
    }
    const c = unescapedPipes(l);
    if (c !== 5)
        problems.push（${i + 1} 编号行竖线 ${c} 根（应为 5）：${l.slice(0, 60)}…`);
});

if (legacy) console.log;
console.log(`表格检查：${tables} 张表，问题 ${problems.length} 条`);
for (const p of problems) console.log(`- ${p}`);
if (problems.length) process.exit(1);
console.log;
