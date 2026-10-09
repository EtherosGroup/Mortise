#!/usr/bin/env node
/*
 * 文档示例实测
 *
 * 把 docs/*.md 里 ```mortise 代码块抽出来交给编译器：
 *   普通块      → `mortisec --check` 必须通过
 *   ```mortise run    → 再编译成 ELF 并运行，报告退出码
 *   ```mortise error  → `--check` 必须失败（错误示例），并抄出第一行错误
 * 报错示例与片段示例难免失败，脚本按块报告，不用退出码压制细节
 *
 * 用法：node docs/tools/check-examples.mjs [--report]
 */

import { execFileSync } from "node:child_process";
import { existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..", "..");
const docsDir = resolve(root, "docs");
const mortisec = resolve(root, "compiler", "build", "mortisec");
const work = "/tmp/mortise-docs";
const reportOnly = process.argv.includes("--report");

if (!existsSync(mortisec)) {
    console.log(`错误：编译器不存在 ${mortisec}（先 cd compiler && make）`);
    process.exit(1);
}
mkdirSync(work, { recursive: true });

function blocks(path) {
    const out = [];
    const lines = readFileSync(path, "utf8").split("\n");
    let info = null, start = 0, buf = [];
    for (let i = 0; i < lines.length; i++) {
        const m = /^```(.*)$/.exec(lines[i]);
        if (m && info === null) { info = m[1].trim(); start = i + 1; buf = []; continue; }
        if (m && info !== null) { out.push({ info, start, code: buf.join("\n") }); info = null; continue; }
        if (info !== null) buf.push(lines[i]);
    }
    return out;
}

function run(args) {
    try {
        const stdout = execFileSync(args[0], args.slice(1), { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
        return { code: 0, out: stdout };
    } catch (e) {
        return { code: e.status ?? 1, out: `${e.stdout ?? ""}${e.stderr ?? ""}` };
    }
}

const files = readdirSync(docsDir).filter((f) => f.endsWith(".md")).sort();
let total = 0, ok = 0;
const failures = [];

for (const file of files) {
    const path = resolve(docsDir, file);
    const list = blocks(path).filter((b) => /^mortise\b/.test(b.info));
    if (!list.length) continue;
    const lines = [];
    for (const [i, b] of list.entries()) {
        total++;
        const tag = b.info.replace(/^mortise\s*/, "");
        const src = resolve(work, `${file.replace(/\.md$/, "")}-${i}.mortise`);
        writeFileSync(src, b.code + "\n");
        const check = run([mortisec, "--check", src]);
        if (tag.includes("error")) {
            if (check.code === 0) {
                failures.push(`${file}:${b.start} 标为 error 示例但 --check 通过`);
                lines.push(`  ✗ L${b.start} error 示例未报错`);
            } else {
                ok++;
                lines.push(`  · L${b.start} error 示例：${(check.out.trim().split("\n")[0] || "").slice(0, 90)}`);
            }
            continue;
        }
        if (check.code !== 0) {
            failures.push(`${file}:${b.start} --check 失败：${(check.out.trim().split("\n")[0] || "").slice(0, 120)}`);
            lines.push(`  ✗ L${b.start} --check 失败`);
            continue;
        }
        if (tag.includes("run")) {
            const elf = resolve(work, `${file.replace(/\.md$/, "")}-${i}.elf`);
            const build = run([mortisec, "--elf", src, "-o", elf]);
            if (build.code !== 0) {
                failures.push(`${file}:${b.start} 编译 ELF 失败`);
                lines.push(`  ✗ L${b.start} 编译失败`);
                continue;
            }
            try { execFileSync("chmod", ["+x", elf]); } catch { /* 无 chmod 时忽略 */ }
            const r = run([elf]);
            /* info 里写了 `exit=N` 就断言退出码：文档里「实测退出码 N」这类说法可机器核对 */
            const want = /\bexit=(\d+)/.exec(tag);
            if (want && r.code !== Number(want[1])) {
                failures.push(`${file}:${b.start} 运行退出码 ${r.code}，文档标注 ${want[1]}`);
                lines.push(`  ✗ L${b.start} 退出码 ${r.code} ≠ 标注 ${want[1]}`);
                continue;
            }
            lines.push(`  · L${b.start} 运行退出码 ${r.code}${want ? "（与标注一致）" : ""}`);
        }
        ok++;
    }
    console.log(`${file}：${list.length} 个 mortise 块`);
    for (const l of lines) console.log(l);
}

console.log(`\n合计 ${total} 个块，通过 ${ok}，失败 ${total - ok}`);
if (failures.length) {
    console.log("\n需处理：");
    for (const f of failures) console.log(`- ${f}`);
    if (!reportOnly) process.exit(1);
}
