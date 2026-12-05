#!/usr/bin/env node
/*
 * 文档的**表格结构校验**
 *
 * 检查项：
 *   - 每张 markdown 表的表头 / 分隔行 / 数据行列数一致（`\|` 转义与反引号内的 `|` 不计）；
 *   - 分隔行形状合法（`| --- | --- |`）；
 *   - 轮次表的编号行必须单行、以 `|` 结尾、恰好 5 根竖线（4 列：轮次｜内容｜备注｜验证）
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

/* 轮次表的编号行（`| <数字> | …` 且行内提到「轮」）：单行、以 `|` 结尾、恰好 5 根竖线 */
const numbered = [];
for (const f of readdirSync(docsDir).filter((x) => x.endsWith('.md'))) {
    readFileSync(resolve(docsDir, f), 'utf8').split('\n').forEach((l, i) => {
        if (/^\|\s*\d+\s*\|/.test(l) && /\d+\s*轮/.test(l)) numbered.push([f, i + 1, l]);
    });
}
for (const [f, lineNo, l] of numbered) {
    if (!l.trimEnd().endsWith('|')) {
        problems.push(`${f}:${lineNo} 轮次行未以 '|' 结尾：${l.slice(0, 60)}…`);
        continue;
    }
    const c = unescapedPipes(l);
    if (c !== 5) problems.push(`${f}:${lineNo} 轮次行竖线 ${c} 根（应为 5）：${l.slice(0, 60)}…`);
}
console.log(`表格检查：${tables} 张表，问题 ${problems.length} 条`);
for (const p of problems) console.log(`- ${p}`);
if (problems.length) process.exit(1);
console.log("文档表格结构检查通过");
