/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Node 运行时负载门禁
 *
 * 查四类事实：
 *   1 runtime/manifest.txt 里每条 src/ 条目在 ../vscode-mortise/src 下真实存在
 *   2 其余条目在 runtime/ 下真实存在
 *   3 清单覆盖 LSP 与 MCP 两个入口的 require 闭包（不漏文件）
 *   4 每个 JS/MJS 文件能通过 node --check
 */

import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..");
const manifestPath = path.join(root, "runtime/manifest.txt");
const vscodeSrc = path.resolve(root, "../vscode-mortise/src");
const localRuntime = path.join(root, "runtime");

const failures = [];
function fail(message) {
    failures.push(message);
}

const entries = fs
    .readFileSync(manifestPath, "utf8")
    .split("\n")
    .map((line) => line.trim())
    .filter((line) => line.length > 0 && !line.startsWith("#"));

function stripSrc(entry) {
    return entry.startsWith("src/") ? entry.slice("src/".length) : null;
}

/* 1 / 2：条目存在 */
const resolved = new Map(); // manifest entry -> absolute path
for (const entry of entries) {
    const relative = stripSrc(entry);
    const absolute = relative ? path.join(vscodeSrc, relative) : path.join(localRuntime, entry);
    if (!fs.existsSync(absolute)) fail(`清单条目不存在：${entry}`);
    resolved.set(entry, absolute);
}

/* 3：require 闭包 */
function closure(entryFile) {
    const seen = new Set();
    function visit(file) {
        if (seen.has(file) || !fs.existsSync(file)) return;
        seen.add(file);
        const source = fs.readFileSync(file, "utf8");
        for (const match of source.matchAll(/(?:require\(|from\s+)["'](\.{1,2}\/[^"']+)["']/g)) {
            const base = path.resolve(path.dirname(file), match[1]);
            const candidates = [base, base + ".js", base + ".mjs", path.join(base, "index.js")];
            const hit = candidates.find((candidate) => fs.existsSync(candidate));
            if (hit) visit(hit);
        }
        /* MCP 侧用 join(extensionRoot, "src", ...) 引用扩展目录里的文件 */
        for (const match of source.matchAll(
            /join\(\s*extensionRoot\s*,\s*"src"\s*,\s*"([^"]+)"(?:\s*,\s*"([^"]+)")?\s*\)/g,
        )) {
            const relative = path.join("src", match[1], match[2] ?? "");
            const candidates = [relative, relative + ".js", relative + ".mjs", path.join(relative, "index.js")];
            const hit = candidates.find((candidate) => fs.existsSync(path.join(vscodeSrc, candidate)));
            if (hit) visit(path.join(vscodeSrc, hit));
        }
    }
    visit(entryFile);
    return seen;
}

const lspEntry = resolved.get("src/lsp/server.js");
const mcpEntry = resolved.get("src/mcp/server.mjs");
if (!lspEntry) fail("清单没有 src/lsp/server.js");
if (!mcpEntry) fail("清单没有 src/mcp/server.mjs");

if (lspEntry && mcpEntry) {
    const required = new Set([...closure(lspEntry), ...closure(mcpEntry)]);
    const listed = new Set([...resolved.values()]);
    for (const file of required) {
        if (!listed.has(file)) {
            fail("清单漏掉 require 依赖：" + path.relative(root, file));
        }
    }
}

/* 4：node --check */
const nodeBinary = process.env.MORTISE_NODE || "node";
for (const entry of entries) {
    if (!entry.endsWith(".js") && !entry.endsWith(".mjs")) continue;
    const absolute = resolved.get(entry);
    try {
        execFileSync(nodeBinary, ["--check", absolute], { stdio: "pipe" });
    } catch (error) {
        const detail = (error.stderr || "").toString().trim().split("\n")[0] ?? String(error);
        fail(`node --check 失败：${entry}：${detail}`);
    }
}

/* 组装后的运行期目录：格式化 CLI 必须真的能跑（mortise_format 依赖它） */
const assembled = path.join(root, "build/generated/runtime-resources/mortise-runtime");
if (fs.existsSync(path.join(assembled, "cli", "format.mjs"))) {
    const sample = path.join(os.tmpdir(), "mortise-format-gate-" + process.pid + ".mor");
    try {
        fs.writeFileSync(sample, "package p;\ns32 main() {\nreturn 0;\n}\n", "utf8");
        const output = execFileSync(
            nodeBinary, [path.join(assembled, "cli", "format.mjs"), "--options", '{"tabSize":4}', sample],
            { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
        if (!/^ {4}return 0;/m.test(output)) {
            fail("组装后的格式化 CLI 没有产生 4 空格缩进：" + JSON.stringify(output.slice(0, 120)));
        } else {
            process.stdout.write("  ok  组装后的格式化 CLI 可运行\n");
        }
    } catch (error) {
        fail("组装后的格式化 CLI 运行失败：" + String(error.stderr || error.message).split("\n")[0]);
    } finally {
        try {
            fs.unlinkSync(sample);
        } catch {
            /* 清理失败不影响结论 */
        }
    }
} else {
    process.stdout.write("  skip 组装后的格式化 CLI（还没跑过构建）\n");
}

/* 运行期目录必须带 package.json（MCP 服务器读版本号） */
if (!entries.includes("package.json")) fail("清单缺少 package.json（MCP 服务器读取版本号）");

if (failures.length) {
    process.stderr.write("运行时负载检查失败：\n");
    for (const message of failures) process.stderr.write("  - " + message + "\n");
    process.exit(1);
}
process.stdout.write(`运行时负载检查通过：${entries.length} 个文件\n`);
