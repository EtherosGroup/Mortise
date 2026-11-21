#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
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
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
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
    for (const id of ["mortise.checkFile", "mortise.checkWorkspace", "mortise.openDoc", "mortise.showReferences", "mortise.showOutput", "mortise.copyMcpConfig", "mortise.restartLsp"])
        if (!fake.record.commands.has(id)) fail(`默认模式未注册命令：${id}`);
    /* 非 LSP 模式下执行 restartLsp → 应提示「未启用」而不是抛异常 */
    {
        const before = problems.length;
        fake.record.messages.length = 0;
        await fake.record.commands.get("mortise.restartLsp")();
        await sleep(80);
        const warned = fake.record.messages.find((m) => m.kind === "warn" && /LSP 客户端未启用/.test(m.message));
        if (!warned) fail(`非 LSP 模式执行 restartLsp 应给出「未启用」提示（got ${JSON.stringify(fake.record.messages).slice(0, 200)}）`);
        if (problems.length === before) notes.push("restartLsp 在非 LSP 模式 OK（提示未启用，不抛异常）");
    }
    /* 状态栏菜单：默认模式 4 项（无「重启语言服务器」），选中项会被 executeCommand 执行 */
    {
        const before = problems.length;
        fake.record.quickPicks.length = 0;
        const executedBefore = (fake.record.executed ?? []).length;
        fake.record.quickPickChoice = 0;
        await fake.record.commands.get("mortise.statusMenu")();
        await sleep(80);
        const pick = fake.record.quickPicks[0];
        if (!pick) fail("状态栏菜单未调用 showQuickPick");
        else {
            const commands = (pick.items ?? []).map((i) => i.command);
            for (const id of ["mortise.showOutput", "mortise.checkFile", "mortise.checkWorkspace", "mortise.copyMcpConfig"])
                if (!commands.includes(id)) fail(`状态栏菜单缺 ${id}（got ${commands.join(",")}）`);
            if (commands.includes("mortise.restartLsp")) fail("非 LSP 模式的状态栏菜单不应含「重启语言服务器」");
            const executed = (fake.record.executed ?? []).slice(executedBefore).map((e) => e.id);
            if (!executed.includes("mortise.showOutput")) fail(`状态栏菜单未执行选中项（executed=${executed.join(",") || "无"}）`);
        }
        /* 取消选择（undefined）时不应执行任何命令 */
        const executedBefore2 = (fake.record.executed ?? []).length;
        fake.record.quickPickChoice = null;
        await fake.record.commands.get("mortise.statusMenu")();
        await sleep(80);
        if ((fake.record.executed ?? []).length !== executedBefore2) fail("取消状态栏菜单后不应执行命令");
        fake.record.quickPickChoice = 0;
        if (problems.length === before) notes.push("状态栏菜单 OK（默认 4 项 / 选中项被执行 / 取消不执行）");
    }
    if (!fake.record.collections.length) fail("默认模式未创建诊断集合");
    if (!fake.record.statusBars[0]?.shown) fail("默认模式状态栏未 show");
    /* 标准库结论必须写进输出通道（用户自查入口） */
    {
        const line = fake.record.outputLines.find((l) => l.includes("[stdlib]"));
        if (!line) fail(`启动时未把标准库结论写进输出通道（got ${JSON.stringify(fake.record.outputLines.slice(0, 3))}）`);
        else if (!/标准库：|未找到标准库/.test(line)) fail(`[stdlib] 行格式不对：${line}`);
    }
    if (problems.length === before) {
        notes.push(`默认模式 activate/deactivate OK（${fake.record.providers.length} 个自研 provider、${fake.record.commands.size} 个命令、${fake.record.collections.length} 个诊断集合）`);
    }

    /* 2 LSP 开关切换：提示重载窗口 + 执行 reloadWindow */
    before = problems.length;
    const executedBefore = (fake.record.executed ?? []).length;
    fake.configValues["lsp.enabled"] = true;
    fake.record.fire("config", { affectsConfiguration: (k) => String(k).startsWith("mortise") });
    await sleep(120);
    const reloadMsg = fake.record.messages.find((m) => m.kind === "info" && /重载窗口/.test(m.message));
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
    /* 多根工作区：两个文件夹 → 每个根一个 LSP 客户端（semanticTokens provider 应出现 2 次） */
    const rootA = mkdtempSync(join(tmpdir(), "mortise-rootA-"));
    const rootB = mkdtempSync(join(tmpdir(), "mortise-rootB-"));
    writeFileSync(join(rootA, "a.mortise"), "package a;\ns32 main() { return 0; }\n", "utf8");
    writeFileSync(join(rootB, "b.mortise"), "package b;\ns32 b() { return 1; }\n", "utf8");
    fake = makeFakeVscode({
        lspEnabled: true,
        workspaceFolders: [
            { uri: { toString: () => `file://${rootA}`, fsPath: rootA }, name: "rootA", index: 0 },
            { uri: { toString: () => `file://${rootB}`, fsPath: rootB }, name: "rootB", index: 1 },
        ],
    });
    restore = installVscode(fake.vscode);
    const context = makeContext();
    try { ext.activate(context); } catch (err) { fail(`LSP 模式 activate 抛异常：${err?.stack ?? err}`); }
    const startedAt = Date.now();
    while (Date.now() - startedAt < 15000) {
        if (fake.record.providers.filter((p) => p.type === "semanticTokens").length >= 2) break;
        await sleep(100);
    }
    const types = new Set(fake.record.providers.map((p) => p.type));
    if (!types.has("hover")) fail(`LSP 模式缺 hover provider（got ${[...types].join(",")}）`);
    if (!types.has("semanticTokens")) fail("LSP 模式缺 semanticTokens provider（server 已声明 legend）");
    /* 起：多根通过**客户端路由**（createClientRouter）只注册**一套** provider，
     * 由路由按文档 URI 分派到对应根的 LSP 客户端 → provider 数量应为 1 套（23 类） */
    const hovers = fake.record.providers.filter((p) => p.type === "hover").length;
    if (hovers !== 1) fail(`路由模式下应只有 1 套 provider（got ${hovers} 个 hover）`);
    const semCount = fake.record.providers.filter((p) => p.type === "semanticTokens").length;
    if (semCount !== 1) fail(`路由模式下应只有 1 个 semanticTokens provider（got ${semCount}）`);
    const providerTypes = new Set(fake.record.providers.map((p) => p.type));
    if (providerTypes.size < 20) fail(`路由模式下 provider 种类过少：${providerTypes.size}`);
    const startedLines = fake.record.outputLines.filter((l) => l.includes("客户端已启动"));
    if (startedLines.length !== 2) fail(`应有两个「客户端已启动」日志（got ${startedLines.length}）`);

    /* stdlib.path 变化：应让本地缓存失效并重启语言服务器（配置经 didChangeConfiguration 转发） */
    {
        const before = problems.length;
        const startedBefore = fake.record.outputLines.filter((l) => l.includes("客户端已启动")).length;
        fake.configValues["stdlib.path"] = join(rootA, "stdlib", "mortise", "lang");
        fake.record.fire("config", { affectsConfiguration: (k) => String(k).startsWith("mortise") });
        const startedAt = Date.now();
        while (Date.now() - startedAt < 15000) {
            if (fake.record.outputLines.some((l) => l.includes("语言服务器已重启"))) break;
            await sleep(100);
        }
        if (!fake.record.outputLines.some((l) => l.includes("标准库路径已更改"))) fail("stdlib.path 变化时应写日志");
        if (!fake.record.outputLines.some((l) => l.includes("语言服务器已重启"))) fail("stdlib.path 变化应重启语言服务器");
        const startedAfter = fake.record.outputLines.filter((l) => l.includes("客户端已启动")).length;
        if (startedAfter <= startedBefore) fail(`重启后应再起客户端（before ${startedBefore}, after ${startedAfter}）`);
        fake.configValues["stdlib.path"] = "";
        if (problems.length === before) notes.push("stdlib.path 变化 OK（写日志 + 自动重启语言服务器）");
    }

    /* restartLsp：不需要重载窗口，dispose 旧 provider 后重新拉起两个根的客户端 */
    {
        const before = problems.length;
        const providersBefore = fake.record.providers.length;
        await fake.record.commands.get("mortise.restartLsp")();
        const restartStarted = Date.now();
        while (Date.now() - restartStarted < 15000) {
            if (fake.record.outputLines.filter((l) => l.includes("客户端已启动")).length >= 4) break;
            await sleep(100);
        }
        const startedAfter = fake.record.outputLines.filter((l) => l.includes("客户端已启动"));
        if (startedAfter.length < 4) fail(`restartLsp 后应再起 2 个客户端（「客户端已启动」共 ≥4 条，实得 ${startedAfter.length}）`);
        if (!fake.record.outputLines.some((l) => l.includes("语言服务器已重启"))) fail("restartLsp 缺完成日志");
        if (fake.record.providers.length <= providersBefore) fail(`restartLsp 后应重新注册 provider（before ${providersBefore}, after ${fake.record.providers.length}）`);
        if (problems.length === before) notes.push("restartLsp 在多根 LSP 模式 OK（无需重载窗口，dispose 后重建 2 个客户端并重注册 provider）");
    }
    for (const id of ["mortise.checkFile", "mortise.checkWorkspace", "mortise.copyMcpConfig", "mortise.statusMenu"])
        if (!fake.record.commands.has(id)) fail(`LSP 模式未注册命令：${id}`);

    /* checkFile 在 LSP 模式下应走 router：给一个「活动编辑器」文档后调用命令，应拿到诊断计数提示 */
    {
        const before = problems.length;
        const docUri = { toString: () => `file://${join(rootA, "a.mortise")}` };
        const doc = {
            languageId: "mortise", uri: docUri, fileName: "a.mortise", isDirty: false, version: 1,
            getText: () => "package a;\ns32 main() { return 0; }\n",
            lineCount: 2, lineAt: () => ({ text: "" }), offsetAt: () => 0,
        };
        fake.vscode.window.activeTextEditor = { document: doc };
        fake.record.messages.length = 0;
        await fake.record.commands.get("mortise.checkFile")();
        await sleep(300);
        const msgs = fake.record.messages.map((m) => m.message).join(" | ");
        if (!/LSP/.test(msgs)) fail(`LSP 模式 checkFile 应走 LSP（提示里带 LSP）：${msgs || "无消息"}`);
        if (problems.length === before) notes.push("checkFile 走路由 OK（LSP 模式经 textDocument/diagnostic 返回）");
        fake.vscode.window.activeTextEditor = undefined;
    }
    {
        fake.record.quickPicks.length = 0;
        fake.record.quickPickChoice = 3;
        await fake.record.commands.get("mortise.statusMenu")();
        await sleep(80);
        const commands = (fake.record.quickPicks[0]?.items ?? []).map((i) => i.command);
        if (!commands.includes("mortise.restartLsp")) fail(`LSP 模式状态栏菜单应含「重启语言服务器」（got ${commands.join(",")}）`);
        if (commands.length !== 5) fail(`LSP 模式状态栏菜单应为 5 项（got ${commands.length}）`);
        fake.record.quickPickChoice = 0;
    }
    if (!fake.record.collections.length) fail("LSP 模式未创建诊断集合");
    try { ext.deactivate(); } catch (err) { fail(`LSP 模式 deactivate 抛异常：${err?.stack ?? err}`); }
    for (const sub of context.subscriptions) { try { sub?.dispose?.(); } catch { /* ignore */ } }
    await sleep(600);
    for (const dir of [rootA, rootB]) { try { rmSync(dir, { recursive: true, force: true }); } catch { /* ignore */ } }
    if (problems.length === before) {
        notes.push(`多根 LSP 模式 activate/deactivate OK（两个根各一个真实 LSP 服务器 + 1 套路由 provider / ${providerTypes.size} 类）`);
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
