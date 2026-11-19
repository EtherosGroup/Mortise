#!/usr/bin/env node
/*
 * 扩展激活冒烟自检（fake vscode，不需要 VS Code）
 *
 * 用 Module._load 注入 fake `vscode`，真实调用 extension.activate(context) / deactivate()：
 *  1 activate 不抛异常（捕捉 TDZ/拼写/注册 API 误用）
 *  2 默认（mortise.lsp.enabled=false）注册自研 4 类 provider + 5 个命令 + 状态栏 + 诊断集合
 *  3 deactivate 清理无异常，可重复
 *
 * 用法：cd vscode-mortise && node tools/check-activate.mjs
 */
import { createRequire } from "node:module";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const mkDisposable = () => ({ dispose() { /* ignore */ } });

const registered = { providers: [], commands: [], collections: [], statusBars: [], output: null };
class FakeCollection {
    constructor(name) { this.name = name; registered.collections.push(this); }
    set() { /* ignore */ } delete() { /* ignore */ } dispose() { /* ignore */ }
}
class FakeOutput { appendLine() { /* ignore */ } append() { /* ignore */ } show() { /* ignore */ } dispose() { /* ignore */ } }
class FakeStatus { constructor() { this.shown = false; registered.statusBars.push(this); } show() { this.shown = true; } hide() { /* ignore */ } dispose() { /* ignore */ } }
const langReg = (type) => (...args) => { registered.providers.push({ type, provider: args[1] }); return mkDisposable(); };
const fakeVscode = {
    window: {
        createOutputChannel: (name) => { registered.output = new FakeOutput(name); return registered.output; },
        createStatusBarItem: () => new FakeStatus(),
        showInformationMessage: () => Promise.resolve(),
        showWarningMessage: () => Promise.resolve(),
    },
    workspace: {
        workspaceFolders: [],
        textDocuments: [],
        getConfiguration: () => ({
            get: (key, def) => (key === "lsp.enabled" ? false : def),
        }),
        onDidOpenTextDocument: mkDisposable,
        onDidChangeTextDocument: mkDisposable,
        onDidSaveTextDocument: mkDisposable,
        onDidCloseTextDocument: mkDisposable,
        onDidChangeConfiguration: mkDisposable,
    },
    languages: {
        createDiagnosticCollection: (name) => new FakeCollection(name),
        registerHoverProvider: langReg("hover"),
        registerCompletionItemProvider: langReg("completion"),
        registerInlayHintsProvider: langReg("inlayHint"),
    },
    commands: {
        registerCommand: (id) => { registered.commands.push(id); return mkDisposable(); },
    },
    StatusBarAlignment: { Left: 1, Right: 2 },
    DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2, Hint: 3 },
    CompletionItemKind: { Keyword: 13, Module: 8 },
    InlayHintKind: { Type: 1, Parameter: 2 },
};

/* 注入 fake vscode */
const Module = require("node:module");
const originalLoad = Module._load;
Module._load = function patched(request, parent, isMain) {
    if (request === "vscode") return fakeVscode;
    return originalLoad.call(this, request, parent, isMain);
};

let ext = null;
try {
    ext = require(resolve(root, "src", "extension.js"));
} finally {
    /* 不能在这里恢复：activate() 内部还会 require("vscode")，patch 要保留到测试结束 */
}

let before = problems.length;
{
    if (typeof ext.activate !== "function" || typeof ext.deactivate !== "function") fail("未导出 activate/deactivate");
    const context = {
        subscriptions: [],
        extensionPath: root,
        extension: { packageJSON: { version: "0.2.0" } },
    };
    try {
        ext.activate(context);
    } catch (err) {
        fail(`activate 抛异常：${err?.stack ?? err}`);
    }
    if (!registered.output) fail("未创建输出通道");
    if (!registered.collections.length) fail("未创建诊断集合（默认模式应创建）");
    const providerTypes = new Set(registered.providers.map((p) => p.type));
    for (const t of ["hover", "completion", "inlayHint"]) if (!providerTypes.has(t)) fail(`默认模式缺 provider：${t}（got ${[...providerTypes].join(",")}）`);
    const expectedCommands = ["mortise.checkFile", "mortise.openDoc", "mortise.showReferences", "mortise.showOutput", "mortise.copyMcpConfig"];
    for (const id of expectedCommands) if (!registered.commands.includes(id)) fail(`未注册命令：${id}`);
    if (!registered.statusBars.length || !registered.statusBars[0].shown) fail("状态栏未创建或未 show");
    let deactivated = false;
    try { ext.deactivate(); deactivated = true; } catch (err) { fail(`deactivate 抛异常：${err?.stack ?? err}`); }
    if (deactivated && typeof ext.deactivate === "function") {
        try { ext.deactivate(); } catch (err) { fail(`deactivate 第二次抛异常：${err?.stack ?? err}`); }
    }
}
if (problems.length === 0) {
    notes.push(`activate/deactivate OK（fake vscode；${registered.providers.length} 个 provider、${registered.commands.length} 个命令、${registered.collections.length} 个诊断集合）`);
}

Module._load = originalLoad;

const passed = problems.length === 0;
console.log(`激活冒烟：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
