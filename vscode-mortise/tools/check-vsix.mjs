#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 打包产物自检：把 `dist/*.vsix` 真的解开，验证**包里的文件能跑**
 *
 *  ① 解压到临时目录，确认 `extension/` 下的关键文件齐全（package.json / main / icon /
 *     CHANGELOG / LICENSE / NOTICE / MCP 与 LSP 服务器入口）；
 *  ② 包内 package.json 可解析，`main` / `contributes` 里的路径都真实存在；
 *  ③ **从解压目录**启动 MCP 服务器并跑 initialize + tools/list（验证相对 require 链完整）；
 *  ④ **从解压目录**启动 LSP 服务器并跑 initialize + shutdown；
 *  ⑤ 用 fake vscode 从解压目录 `require` 扩展入口并 activate/deactivate（验证包内模块图自洽）
 *
 * 用法：cd vscode-mortise && node tools/check-vsix.mjs   （缺 dist/*.vsix 时自动先打包）
 */
import { execFileSync } from "node:child_process";
import { existsSync, mkdtempSync, readdirSync, readFileSync, rmSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

import { installVscode, makeFakeVscode } from "./fake-vscode.mjs";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const repoRoot = resolve(root, "..");
const require = createRequire(import.meta.url);

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

/* ---------- 1 找到（或构建）VSIX ---------- */
const distDir = join(root, "dist");
if (!existsSync(distDir) || !readdirSync(distDir).some((f) => f.endsWith(".vsix"))) {
    try {
        execFileSync("python3", [join(root, "tools", "build-vsix.py")], { cwd: root, encoding: "utf8", timeout: 60000 });
    } catch (err) {
        console.log(`SKIP(vsix): 打包失败，先手动跑 npm run build（${err?.stderr ?? err?.message ?? err}）`);
        process.exit(0);
    }
}
const vsix = readdirSync(distDir).filter((f) => f.endsWith(".vsix")).map((f) => join(distDir, f)).pop();
const extract = mkdtempSync(join(tmpdir(), "mortise-vsix-"));
let restore = () => { /* ignore */ };

try {
    execFileSync("unzip", ["-q", vsix, "-d", extract], { encoding: "utf8", timeout: 60000 });
    const extRoot = existsSync(join(extract, "extension")) ? join(extract, "extension") : extract;

    /* ---------- 2 关键文件与 package.json ---------- */
    let before = problems.length;
    const required = [
        "package.json", "README.md", "CHANGELOG.md", "LICENSE", "NOTICE", "icon.png", "icon.svg",
        "src/extension.js", "src/mcp/server.mjs", "src/mcp/tools.mjs", "src/mcp/compiler-bridge.mjs",
        "src/lsp/server.js", "src/lspclient.js", "src/lspwiring.js", "src/lspconvert.js",
        "syntaxes/mortise.tmLanguage.json",
    ];
    for (const rel of required) if (!existsSync(join(extRoot, rel))) fail(`VSIX 里缺 ${rel}`);
    let pkg = null;
    try { pkg = JSON.parse(readFileSync(join(extRoot, "package.json"), "utf8")); } catch (err) { fail(`包内 package.json 解析失败：${err.message}`); }
    if (pkg) {
        if (pkg.name !== "mortise-language") fail(`包内 name 异常：${pkg.name}`);
        const main = String(pkg.main ?? "").replace(/^\.\//, "");
        if (!main || !existsSync(join(extRoot, main))) fail(`包内 main 指向不存在的文件：${pkg.main}`);
        for (const cmd of pkg.contributes?.commands ?? []) {
            if (!cmd.command || !cmd.title) fail(`commands 条目缺 command/title：${JSON.stringify(cmd)}`);
        }
        for (const bin of Object.values(pkg.bin ?? {})) {
            const rel = String(bin).replace(/^\.\//, "");
            if (!existsSync(join(extRoot, rel))) fail(`包内 bin 指向不存在的文件：${bin}`);
        }
        for (const grammar of pkg.contributes?.grammars ?? []) {
            const rel = String(grammar.path ?? "").replace(/^\.\//, "");
            if (rel && !existsSync(join(extRoot, rel))) fail(`包内 grammar 指向不存在的文件：${grammar.path}`);
        }
    }
    if (problems.length === before) {
        notes.push(`解包 OK（${required.length} 个关键文件齐全，package.json 的 main/bin/grammar 路径都存在）`);
    }

    /* ---------- 3 从解压目录跑 MCP 服务器 ---------- */
    before = problems.length;
    {
        const compiler = join(repoRoot, "compiler", "build", "mortisec");
        const child = (await import("node:child_process")).spawn(
            process.execPath,
            [join(extRoot, "src", "mcp", "server.mjs"), "--root", repoRoot, "--compiler", compiler],
            { cwd: repoRoot, stdio: ["pipe", "pipe", "pipe"] },
        );
        let buf = "";
        const pending = new Map();
        let nextId = 1;
        child.stdout.on("data", (d) => {
            buf += d.toString("utf8");
            let i;
            while ((i = buf.indexOf("\n")) >= 0) {
                const line = buf.slice(0, i);
                buf = buf.slice(i + 1);
                if (!line.trim()) continue;
                let msg;
                try { msg = JSON.parse(line); } catch { continue; }
                const p = pending.get(msg.id);
                if (!p) continue;
                pending.delete(msg.id);
                msg.error ? p.reject(new Error(`${msg.error.code} ${msg.error.message}`)) : p.resolve(msg.result);
            }
        });
        let stderr = "";
        child.stderr.on("data", (d) => { stderr += d.toString("utf8"); });
        const request = (method, params) => new Promise((res, rej) => {
            const id = nextId++;
            const timer = setTimeout(() => { pending.delete(id); rej(new Error(`超时：${method}`)); }, 15000);
            pending.set(id, { resolve: (v) => { clearTimeout(timer); res(v); }, reject: (e) => { clearTimeout(timer); rej(e); } });
            child.stdin.write(JSON.stringify({ jsonrpc: "2.0", id, method, params }) + "\n");
        });
        try {
            const init = await request("initialize", { protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "vsix", version: "1" } });
            if (init?.serverInfo?.name !== "mortise-mcp") fail(`包内 MCP 服务器 initialize 异常：${JSON.stringify(init)?.slice(0, 160)}`);
            const list = await request("tools/list");
            const count = Array.isArray(list?.tools) ? list.tools.length : 0;
            if (count < 13) fail(`包内 MCP 服务器工具数异常：${count}`);
            await request("tools/call", { name: "mortise_version", arguments: {} });
        } catch (err) {
            fail(`包内 MCP 服务器启动/调用失败：${err?.message ?? err}${stderr ? `（stderr: ${stderr.slice(0, 200)}）` : ""}`);
        } finally {
            child.stdin.end();
            await sleep(200);
            try { child.kill(); } catch { /* ignore */ }
        }
    }
    if (problems.length === before) notes.push("包内 MCP 服务器 OK（从解压目录启动 / initialize / tools/list / 调一次工具）");

    /* ---------- 4 从解压目录跑 LSP 服务器 ---------- */
    before = problems.length;
    {
        const { LspClient } = require(join(extRoot, "src", "lspclient.js"));
        const client = new LspClient({ serverPath: join(extRoot, "src", "lsp", "server.js"), cwd: repoRoot, requestTimeoutMs: 20000 });
        try {
            const init = await client.initialize({
                processId: process.pid,
                rootUri: pathToFileURL(repoRoot).href,
                workspaceFolders: [],
                capabilities: { textDocument: {} },
                initializationOptions: { compilerPath: join(repoRoot, "compiler", "build", "mortisec") },
            });
            if (init?.serverInfo?.name !== "mortise-lsp") fail(`包内 LSP 服务器 initialize 异常：${JSON.stringify(init)?.slice(0, 160)}`);
            if (!init?.capabilities?.hoverProvider) fail("包内 LSP 服务器 capabilities 缺 hoverProvider");
        } catch (err) {
            fail(`包内 LSP 服务器启动失败：${err?.message ?? err}`);
        } finally {
            try { await client.shutdown({ timeoutMs: 3000 }); } catch { /* ignore */ }
            try { client.kill(); } catch { /* ignore */ }
        }
    }
    if (problems.length === before) notes.push("包内 LSP 服务器 OK（从解压目录启动 / initialize / shutdown）");

    /* ---------- 5 从解压目录 activate 扩展 ---------- */
    before = problems.length;
    {
        const fake = makeFakeVscode({ lspEnabled: false, workspaceFolders: [] });
        restore = installVscode(fake.vscode);
        try {
            const ext = require(join(extRoot, "src", "extension.js"));
            const ctx = { subscriptions: [], extensionPath: extRoot, extension: { packageJSON: { version: pkg?.version ?? "0.0.0" } } };
            ext.activate(ctx);
            await sleep(150);
            if (!fake.record.collections.length) fail("包内扩展 activate 未创建诊断集合");
            if (fake.record.commands.size < 8) fail(`包内扩展注册命令数异常：${fake.record.commands.size}`);
            ext.deactivate();
        } catch (err) {
            fail(`包内扩展 activate 失败：${err?.stack ?? err}`);
        } finally {
            restore();
            restore = () => { /* ignore */ };
        }
    }
    if (problems.length === before) notes.push("包内扩展 OK（从解压目录 require + activate/deactivate）");
} catch (err) {
    fail(`解包/检查异常：${err?.stack ?? err}`);
} finally {
    try { restore(); } catch { /* ignore */ }
    try { rmSync(extract, { recursive: true, force: true }); } catch { /* ignore */ }
}

const passed = problems.length === 0;
console.log(`打包产物：${passed ? "PASS" : "FAIL"}（${vsix.split("/").pop()}）`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
