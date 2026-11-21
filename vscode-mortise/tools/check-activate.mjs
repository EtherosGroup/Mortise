#!/usr/bin/env node
/*
 * 扩展激活冒烟自检（fake vscode，不需要 VS Code）
 *
 * 用共享 fake `vscode`（tools/fake-vscode.mjs）真实调用 extension.activate(context) / deactivate()：
 *  1 默认模式（mortise.lsp.enabled=false）：注册自研 4 类 provider + 6 个命令 + 状态栏 + 诊断集合
 *  2 LSP 开关切换：提示「需要重载窗口」+ 「立即重载」按钮 → 执行 workbench.action.reloadWindow
 *  3 LSP 模式（mortise.lsp.enabled=true）：真实拉起 src/lsp/server.js，注册 23 类 provider
 *    （含 semanticTokens）、自研 hover 不重复注册；deactivate 收尾
 *
 * 用法：cd vscode-mortise && node tools/check-activate.mjs
 */
import { createRequire } from "node:module";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

import { installVscode, makeFakeVscode } from "./fake-vscode.mjs";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const makeContext = () => ({ subscriptions: [], extensionPath: root, extension: { packageJSON: { version: "0.2.0" } } });

/* 注入 fake vscode 后再 require 扩展；activate 内部每次都会 require("vscode")，故 patch 需常驻 */
let fake = makeFakeVscode({ lspEnabled: false });
let restore = installVscode(fake.vscode);
const ext = require(resolve(root, "src", "extension.js"));

/* ---------- 1 默认模式 ---------- */

let before = problems.length;
{
    const context = makeContext();
    try { ext.activate(context); } catch (err) { fail(`默认模式 activate 抛异常：${err?.stack ?? err}`); }
    const types = new Set(fake.record.providers.map((p) => p.type));
    for (const t of ["hover", "completion", "inlayHint"]) if (!types.has(t)) fail(`默认模式缺 provider：${t}（got ${[...types].join(",")}）`);
    if (types.has("semanticTokens")) fail("默认模式不应注册 LSP semanticTokens");
    for (const id of ["mortise.checkFile", "mortise.checkWorkspace", "mortise.openDoc", "mortise.showReferences", "mortise.showOutput", "mortise.copyMcpConfig"])
        if (!fake.record.commands.has(id)) fail(`默认模式未注册命令：${id}`);
    if (!fake.record.collections.length) fail("默认模式未创建诊断集合");
    if (!fake.record.statusBars[0]?.shown) fail("默认模式状态栏未 show");
    if (problems.length === before) {
        notes.push(`默认模式 activate/deactivate OK（${fake.record.providers.length} 个自研 provider、${fake.record.commands.size} 个命令、${fake.record.collections.length} 个诊断集合）`);
    }

    /* 2 LSP 开关切换：提示重载窗口 + 执行 reloadWindow */
    before = problems.length;
    const executedBefore = (fake.record.executed ?? []).length;
    fake.configValues["lsp.enabled"] = true;
    fake.record.listeners.config?.({ affectsConfiguration: (k) => String(k).startsWith("mortise") });
    await sleep(120);
    const reloadMsg = fake.record.messages.find((m) => /重载窗口/.test(m.message));
    if (!reloadMsg) fail("LSP 开关切换未提示需要重载窗口");
    else if (!(reloadMsg.items ?? []).includes("立即重载")) fail("重载提示缺「立即重载」按钮");
    const executed = (fake.record.executed ?? []).slice(executedBefore).map((e) => e.id);
    if (!executed.includes("workbench.action.reloadWindow"))
        fail(`未执行 workbench.action.reloadWindow（实得 ${executed.join(",") || "无"}）`);
    if (problems.length === before) notes.push("LSP 开关切换 OK（提示重载窗口 + 立即重载按钮 → reloadWindow）");
    fake.configValues["lsp.enabled"] = false;

    try { ext.deactivate(); } catch (err) { fail(`默认模式 deactivate 抛异常：${err?.stack ?? err}`); }
}

/* ---------- 3 LSP 模式（真实拉起 src/lsp/server.js） ---------- */

before = problems.length;
{
    restore();
    fake = makeFakeVscode({ lspEnabled: true });
    restore = installVscode(fake.vscode);
    const context = makeContext();
    try { ext.activate(context); } catch (err) { fail(`LSP 模式 activate 抛异常：${err?.stack ?? err}`); }
    const startedAt = Date.now();
    while (Date.now() - startedAt < 8000) {
        if (fake.record.providers.some((p) => p.type === "semanticTokens")) break;
        await sleep(100);
    }
    const types = new Set(fake.record.providers.map((p) => p.type));
    if (!types.has("hover")) fail(`LSP 模式缺 hover provider（got ${[...types].join(",")}）`);
    if (!types.has("semanticTokens")) fail("LSP 模式缺 semanticTokens provider（server 已声明 legend）");
    const hovers = fake.record.providers.filter((p) => p.type === "hover").length;
    if (hovers !== 1) fail(`LSP 模式应只有 LSP 的 hover provider（got ${hovers}）`);
    for (const id of ["mortise.checkFile", "mortise.checkWorkspace", "mortise.copyMcpConfig"])
        if (!fake.record.commands.has(id)) fail(`LSP 模式未注册命令：${id}`);
    if (!fake.record.collections.length) fail("LSP 模式未创建诊断集合");
    try { ext.deactivate(); } catch (err) { fail(`LSP 模式 deactivate 抛异常：${err?.stack ?? err}`); }
    for (const sub of context.subscriptions) { try { sub?.dispose?.(); } catch { /* ignore */ } }
    await sleep(600);
    if (problems.length === before) {
        notes.push(`LSP 模式 activate/deactivate OK（真实 LSP 服务器；${fake.record.providers.length} 类 provider、含 semanticTokens）`);
    } else if (fake.record.outputLines.length) {
        notes.push(`输出通道尾部：\n${fake.record.outputLines.slice(-8).join("\n")}`);
    }
}

restore();

const passed = problems.length === 0;
console.log(`激活冒烟：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
