#!/usr/bin/env node
/*
 * 文档链接校验
 *
 * 检查 docs/*.md 里的相对链接与页内锚点是否能落到实际文件
 *
 * 用法：node docs/tools/check-links.mjs
 */

import { existsSync, readdirSync, readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const docsDir = resolve(here, "..");
const root = resolve(docsDir, "..");

/* 规范的锚点：小节号 → GitHub 风格 slug，只做粗匹配 */
function anchorsOf(file) {
    if (!existsSync(file)) return null;
    const text = readFileSync(file, "utf8");
    const set = new Set();
    for (const m of text.matchAll(/^#{1,6}\s+(.*)$/gm)) {
        /* GitHub 的 slug 规则：去标点、每个空白换一个 '-'（连续空白保留为连续 '-'） */
        const slug = m[1].trim().toLowerCase()
            .replace(/[^\p{L}\p{N}\s_-]/gu, "")
            .replace(/\s/g, "-");
        set.add(slug);
    }
    return set;
}

const cache = new Map();
function anchors(file) {
    if (!cache.has(file)) cache.set(file, anchorsOf(file));
    return cache.get(file);
}

const problems = [];
let checked = 0;

for (const file of readdirSync(docsDir).filter((f) => f.endsWith(".md")).sort()) {
    const path = resolve(docsDir, file);
    const text = readFileSync(path, "utf8");
    for (const m of text.matchAll(/\[([^\]]*)\]\(([^)\s]+)\)/g)) {
        const [label, target] = [m[1], m[2]];
        if (/^[a-z]+:/i.test(target)) continue;   /* 外部链接不查 */
        checked++;
        /* **纯页内锚点**（`#53-实例成员访问`）必须查：这是表格里最常见的引用形式
         * 早先 `target.startsWith("#")` 直接 continue ⇒ 页内锚点从未被校验过 */
        let rel = "", anchor = "";
        if (target.startsWith("#")) anchor = target.slice(1);
        else {
            [rel, anchor = ""] = target.split("#");
            const abs0 = resolve(docsDir, rel);
            if (!existsSync(abs0)) {
                problems.push(`${file}: 链接目标不存在 ${label} → ${target}`);
                continue;
            }
        }
        if (anchor) {
            const abs = rel ? resolve(docsDir, rel) : path;
            const set = anchors(abs);
            const want = decodeURIComponent(anchor).toLowerCase();
            const hit = set && [...set].some((s) => s === want);
            if (!hit) problems.push(`${file}: 锚点未命中 ${label} → ${target}`);
        }
    }
    /* 根目录相对引用（../mortise-spec.md 之类） */
    for (const m of text.matchAll(/\]\((\.\.\/[^)\s#]+)/g)) {
        const abs = resolve(docsDir, m[1]);
        if (!existsSync(abs)) problems.push(`${file}: 上级链接目标不存在 ${m[1]}（解析为 ${abs}）`);
    }
}

console.log(`链接检查：${checked} 条，问题 ${problems.length} 条`);
for (const p of problems) console.log(`- ${p}`);
if (problems.length) process.exit(1);
console.log("文档链接检查通过");
