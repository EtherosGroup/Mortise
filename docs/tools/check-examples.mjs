#!/usr/bin/env node
/*
 * 文档示例实测
 *
 * 从 docs/*.md 抽取 ```mortise 代码块交给编译器：
 *   普通块            → mortisec --check
 *   ```mortise run    → --check 后编译 ELF 并运行
 *   ```mortise error  → --check 失败，并核对块后的诊断引用
 * 失败按块报告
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
/* BIN 来自 Makefile；BIN=build/mortisec-cov 时本目标使用未插桩编译器，执行不计入覆盖率 */
const binEnv = process.env.BIN;
const mortisec = binEnv
    ? resolve(root, "compiler", binEnv)
    : resolve(root, "compiler", "build", "mortisec");
const work = "/tmp/mortise-docs";
/* 含标准库 import 的块追加 --stdlib */
const stdlibDir = resolve(root, "stdlib", "mortise");
const reportOnly = process.argv.includes("--report");
/* 两条编译路径：--elf 与 --emit + gcc -c + ld；退出码一致 */
const twoPaths = process.argv.includes("--two-paths");

if (!existsSync(mortisec)) {
    console.log(`错误：编译器不存在：${mortisec}`);
    process.exit(1);
}
mkdirSync(work, { recursive: true });

function blocks(path) {
    const out = [];
    const lines = readFileSync(path, "utf8").split("\n");
    let info = null, start = 0, buf = [];
    const structErrors = [];
    for (let i = 0; i < lines.length; i++) {
        const m = /^```(.*)$/.exec(lines[i]);
        if (m && info === null) { info = m[1].trim(); start = i + 1; buf = []; continue; }
        if (m && info !== null) {
            /* 闭合栅栏不带 info；带 info 表示前一个块未闭合 */
            if (m[1].trim() !== "") structErrors.push(`L${i + 1} 闭合位置出现带 info 的栅栏 \`${m[1].trim()}\`（前一个块未闭合？）`);
            out.push({ info, start, end: i, code: buf.join("\n") });
            info = null;
            continue;
        }
        if (info !== null) buf.push(lines[i]);
    }
    if (info !== null) structErrors.push(`L${start} 起的代码块没有闭合栅栏`);
    if (structErrors.length) {
        console.log(`${path.split("/").pop()}：栅栏结构错误`);
        for (const e of structErrors) console.log(`  ✗ ${e}`);
        process.exit(1);
    }
    return out;
}

function run(args, cwd) {
    try {
        const stdout = execFileSync(args[0], args.slice(1),
            { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], ...(cwd ? { cwd } : {}) });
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
    const mdLines = readFileSync(path, "utf8").split("\n");
    const list = blocks(path).filter((b) => /^mortise\b/.test(b.info));
    if (!list.length) continue;
    const lines = [];
    for (const [i, b] of list.entries()) {
        total++;
        const tag = b.info.replace(/^mortise\s*/, "");
        /* 标签里的 --flag 同时传给 --check / --elf / --emit */
        const flags = [...tag.matchAll(/(?:^|\s)(--[A-Za-z0-9-]+)/g)].map((m) => m[1]);
        if (/import\s+mortise\./.test(b.code) && existsSync(stdlibDir))
            flags.push("--stdlib", stdlibDir);
        const src = resolve(work, `${file.replace(/\.md$/, "")}-${i}.mortise`);
        writeFileSync(src, b.code + "\n");
        const check = run([mortisec, "--check", ...flags, src]);
        if (tag.includes("error")) {
            if (check.code === 0) {
                failures.push(`${file}:${b.start} 标为 error 示例但 --check 通过`);
                lines.push(`  ✗ L${b.start} error 示例未报错`);
            } else {
                ok++;
                /* 块后的「第一条实测诊断」或「错误文本：…」与实测对齐 */
                const after = mdLines.slice(b.end + 1, b.end + 8);
                let quoted = null;
                for (let k = 0; k < after.length; k++) {
                    const fence = /^```$/.exec(after[k].trim());
                    if (fence && /^(sema|parse|lex) error:/.test((after[k + 1] || "").trim())) {
                        quoted = after[k + 1].trim();
                        break;
                    }
                    const inline = /错误文本[：:]\s*`([^`]+)`/.exec(after[k]);
                    if (inline) { quoted = inline[1].trim(); break; }
                }
                const first = check.out.trim().split("\n")[0] || "";
                /* … 按片段顺序匹配 */
                const hit = quoted
                    ? quoted.split(/…|\.\.\./).map((p) => p.trim()).filter(Boolean)
                          .reduce((pos, part) => {
                              const at = check.out.indexOf(part, pos);
                              return at < 0 ? -1 : at + part.length;
                          }, 0) >= 0
                    : true;
                if (quoted && !hit) {
                    failures.push(`${file}:${b.start} 实测诊断与文档引用不一致\n    文档：${quoted}\n    实测：${first}`);
                    lines.push(`  ✗ L${b.start} 实测诊断 ≠ 文档引用：${quoted.slice(0, 70)}`);
                } else {
                    lines.push(`  · L${b.start} error 示例：${first.slice(0, 90)}${quoted ? "（与文档引用一致）" : ""}`);
                }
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
            const build = run([mortisec, "--elf", ...flags, src, "-o", elf]);
            if (build.code !== 0) {
                failures.push(`${file}:${b.start} 编译 ELF 失败`);
                lines.push(`  ✗ L${b.start} 编译失败`);
                continue;
            }
            try { execFileSync("chmod", ["+x", elf]); } catch { /* chmod 失败忽略 */ }
            const r = run([elf], work);
/* 退出码：info 的 exit=N 优先，其次块后正文的「实测退出码 N」 */
            const want = /\bexit=(\d+)/.exec(tag);
            const after = mdLines.slice(b.end + 1, b.end + 4).join("\n");
            const claim = /实测退出码\s*`?(\d+)`?/.exec(after);
            const expect = want ? Number(want[1]) : claim ? Number(claim[1]) : null;
            const from = want ? `exit=${want[1]}` : claim ? `正文「实测退出码 ${claim[1]}」` : null;
            if (expect !== null && r.code !== expect) {
                failures.push(`${file}:${b.start} 运行退出码 ${r.code}，文档值 ${from}`);
                lines.push(`  ✗ L${b.start} 退出码 ${r.code} ≠ 文档 ${from}`);
                continue;
            }
            lines.push(`  · L${b.start} 运行退出码 ${r.code}${from ? `（与 ${from} 一致）` : ""}`);
            if (twoPaths) {
                const asm = run([mortisec, "--emit", ...flags, src]);
                const sPath = resolve(work, `${file.replace(/\.md$/, "")}-${i}.s`);
                const oPath = resolve(work, `${file.replace(/\.md$/, "")}-${i}.o`);
                const gElf = resolve(work, `${file.replace(/\.md$/, "")}-${i}.gcc.elf`);
                let gcode = null;
                if (asm.code !== 0) {
                    failures.push(`${file}:${b.start} --emit 失败（第二条路径）`);
                    lines.push(`  ✗ L${b.start} --emit 失败`);
                } else {
                    /* _start 的 hlt 换成 exit 系统调用；用户态执行 SIGSEGV */
                    writeFileSync(sPath, asm.out.replace(/^    hlt$/m, "    mov edi, eax\n    mov eax, 60\n    syscall"));
                    const cc = run(["gcc", "-c", sPath, "-o", oPath]);
                    const ld = cc.code === 0 ? run(["ld", oPath, "-o", gElf]) : { code: 1 };
                    if (cc.code !== 0 || ld.code !== 0) {
                        failures.push(`${file}:${b.start} gcc/ld 第二路径构建失败`);
                        lines.push(`  ✗ L${b.start} gcc/ld 构建失败`);
                    } else {
                        try { execFileSync("chmod", ["+x", gElf]); } catch { /* chmod 失败忽略 */ }
                        const g = run([gElf], work);
                        gcode = g.code;
                        if (g.code !== r.code) {
                            failures.push(`${file}:${b.start} 两条路径退出码不一致：--elf ${r.code}，gcc ${g.code}`);
                            lines.push(`  ✗ L${b.start} 两路径退出码不一致：--elf ${r.code} / gcc ${g.code}`);
                        } else {
                            lines.push(`  · L${b.start} gcc 路径退出码 ${g.code}（与 --elf 一致）`);
                        }
                    }
                }
            }
        }
        ok++;
    }
    console.log(`${file}：${list.length} 个 mortise 块`);
    for (const l of lines) console.log(l);
}

console.log(`\n合计 ${total} 个块，通过 ${ok}，失败 ${total - ok}`);
if (failures.length) {
    console.log("\n失败项：");
    for (const f of failures) console.log(`- ${f}`);
    if (!reportOnly) process.exit(1);
}
