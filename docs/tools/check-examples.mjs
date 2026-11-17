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
/* 尊重 Makefile 传入的 `BIN=`（默认仍是普通构建）：否则 `make test BIN=build/mortisec-cov`
 * 下本目标仍跑**未插桩**编译器，其执行**不计入覆盖率**（查明 —— 与
 * check-determinism.py / check-codegen-parity.py / check-diagnostics.py 同源） */
const binEnv = process.env.BIN;
const mortisec = binEnv
    ? resolve(root, "compiler", binEnv)
    : resolve(root, "compiler", "build", "mortisec");
const work = "/tmp/mortise-docs";
/* 块里 import 了标准库命名空间时补 `--stdlib`（与 check-doc-claims.py 同规则） */
const stdlibDir = resolve(root, "stdlib", "mortise", "lang");
const reportOnly = process.argv.includes("--report");
/* --two-paths：`mortise run` 块除 `--elf`（内置汇编器）外，再走一遍 `--emit` + gcc -c + ld 链接
 * 套件对测试夹具是两条路径都跑，文档示例此前只有一条 —— 这里补上，
 * 避免某段示例只在一条路径上成立。两条路径的运行退出码必须一致 */
const twoPaths = process.argv.includes("--two-paths");

if (!existsSync(mortisec)) {
    console.log(`错误：编译器不存在 ${mortisec}（先 cd compiler && make）`);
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
            /* 闭合栅栏**不能带 info**：带 info 说明前面有个块没闭合（例如新段落插进了代码块内部），
             * 于是这个「mortise …」被当成了闭合符 —— 这个坑本轮踩过一次，必须报出来而不是静默错位 */
            if (m[1].trim() !== "") structErrors.push(`L${i + 1} 闭合位置出现带 info 的栅栏 \`${m[1].trim()}\`（前一个块未闭合？）`);
            out.push({ info, start, end: i, code: buf.join("\n") });
            info = null;
            continue;
        }
        if (info !== null) buf.push(lines[i]);
    }
    if (info !== null) structErrors.push(`L${start} 起的代码块没有闭合栅栏`);
    if (structErrors.length) {
        console.log(`${path.split("/").pop()}：栅栏结构有问题`);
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
        /* 允许在标签里追加**布尔旗标**（如 `mortise run --bounds-check exit=134`）：
         * 只有带 main 的块或错误块才会用到；旗标同时传给 --check / --elf / --emit，
         * 于是「需要开关才成立的行为」也能进机器验证 */
        const flags = [...tag.matchAll(/(?:^|\s)(--[A-Za-z0-9-]+)/g)].map((m) => m[1]);
        if (/import\s+mortise\.lang\./.test(b.code) && existsSync(stdlibDir))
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
                /* 文档通常在块后引用「第一条实测诊断」或行内「错误文本：`…`」：一并断言，
                 * 防的是诊断消息改了、文档里的引用没跟上 */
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
                /* 文档里常用 `…` 省略文件路径之类的具体值：按片段顺序匹配 */
                const hit = quoted
                    ? quoted.split(/…|\.\.\./).map((p) => p.trim()).filter(Boolean)
                          .reduce((pos, part) => {
                              const at = check.out.indexOf(part, pos);
                              return at < 0 ? -1 : at + part.length;
                          }, 0) >= 0
                    : true;
                if (quoted && !hit) {
                    failures.push(`${file}:${b.start} 实测诊断与文档引用的不一致\n    文档：${quoted}\n    实测：${first}`);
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
            try { execFileSync("chmod", ["+x", elf]); } catch { /* 无 chmod 时忽略 */ }
            const r = run([elf], work);
            /* 退出码断言：info 里的 `exit=N` 优先；读块后正文的「实测退出码 N」
             * 两者都让文档里的实测说法变成机器可核对，防的是「代码改了、文档没跟上」 */
            const want = /\bexit=(\d+)/.exec(tag);
            const after = mdLines.slice(b.end + 1, b.end + 4).join("\n");
            const claim = /实测退出码\s*`?(\d+)`?/.exec(after);
            const expect = want ? Number(want[1]) : claim ? Number(claim[1]) : null;
            const from = want ? `exit=${want[1]}` : claim ? `正文「实测退出码 ${claim[1]}」` : null;
            if (expect !== null && r.code !== expect) {
                failures.push(`${file}:${b.start} 运行退出码 ${r.code}，文档写着 ${from}`);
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
                    /* 与套件同构：`_start` 里的 hlt 换成 exit 系统调用；用户态跑会 SIGSEGV（陷阱 4） */
                    writeFileSync(sPath, asm.out.replace(/^    hlt$/m, "    mov edi, eax\n    mov eax, 60\n    syscall"));
                    const cc = run(["gcc", "-c", sPath, "-o", oPath]);
                    const ld = cc.code === 0 ? run(["ld", oPath, "-o", gElf]) : { code: 1 };
                    if (cc.code !== 0 || ld.code !== 0) {
                        failures.push(`${file}:${b.start} gcc/ld 第二条路径构建失败`);
                        lines.push(`  ✗ L${b.start} gcc/ld 构建失败`);
                    } else {
                        try { execFileSync("chmod", ["+x", gElf]); } catch { /* 无 chmod 时忽略 */ }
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
    console.log("\n需处理：");
    for (const f of failures) console.log(`- ${f}`);
    if (!reportOnly) process.exit(1);
}
