#!/usr/bin/env node
/*
 * 扩展激活冒烟自检（fake vscode，不需要 VS Code）
 *
 * 用 Module._load 注入 fake `vscode`，真实调用 extension.activate(context) / deactivate()：
 *  1 默认模式（mortise.lsp.enabled=false）：注册自研 4 类 provider + 5 个命令 + 状态栏 + 诊断集合
 *  2 LSP 模式（mortise.lsp.enabled=true）：真实拉起 src/lsp/server.js，注册 23 类 LSP provider
 *    （含 semanticTokens）、由 LSP 接管诊断、自研 provider 不再注册；deactivate 后进程收尾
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
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

/* ---------- fake vscode ---------- */

const mkDisposable = () => ({ dispose() { /* ignore */ } });

function makeFakeVscode({ lspEnabled }) {
    const record = { providers: [], commands: [], collections: [], statusBars: [], outputLines: [] };
    class FakeCollection {
        constructor(name) { this.name = name; this.map = new Map(); record.collections.push(this); }
        set(uri, diags) { this.map.set(String(uri), diags); }
        delete(uri) { this.map.delete(String(uri)); }
        clear() { this.map.clear(); }
        entries() { return this.map.entries(); }
        dispose() { /* ignore */ }
    }
    class FakeOutput {
        appendLine(line) { record.outputLines.push(String(line)); }
        append() { /* ignore */ } show() { /* ignore */ } dispose() { /* ignore */ }
    }
    class FakeStatus { constructor() { this.shown = false; record.statusBars.push(this); } show() { this.shown = true; } hide() { /* ignore */ } dispose() { /* ignore */ } }
    class SemanticTokensLegend { constructor(tokenTypes, tokenModifiers) { this.tokenTypes = tokenTypes; this.tokenModifiers = tokenModifiers; } }
    const register = (type) => (...args) => { record.providers.push({ type, provider: args[1], legend: args[2] }); return mkDisposable(); };
    const languages = {
        createDiagnosticCollection: (name) => new FakeCollection(name),
        registerDocumentSemanticTokensProvider: (...args) => { record.providers.push({ type: "semanticTokens", provider: args[1], legend: args[2] }); return mkDisposable(); },
    };
    for (const type of [
        "hover", "completion", "definition", "typeDefinition", "implementation", "references",
        "documentSymbol", "documentHighlight", "signatureHelp", "foldingRange", "selectionRange",
        "documentLink", "codeAction", "codeLens", "inlayHint", "formatting", "rangeFormatting",
        "onTypeFormatting", "rename", "workspaceSymbol", "typeHierarchy", "callHierarchy",
    ]) {
        const name = `register${{ hover: "HoverProvider", completion: "CompletionItemProvider", definition: "DefinitionProvider", typeDefinition: "TypeDefinitionProvider", implementation: "ImplementationProvider", references: "ReferenceProvider", documentSymbol: "DocumentSymbolProvider", documentHighlight: "DocumentHighlightProvider", signatureHelp: "SignatureHelpProvider", foldingRange: "FoldingRangeProvider", selectionRange: "SelectionRangeProvider", documentLink: "DocumentLinkProvider", codeAction: "CodeActionsProvider", codeLens: "CodeLensProvider", inlayHint: "InlayHintsProvider", formatting: "DocumentFormattingEditProvider", rangeFormatting: "DocumentRangeFormattingEditProvider", onTypeFormatting: "OnTypeFormattingEditProvider", rename: "RenameProvider", workspaceSymbol: "WorkspaceSymbolProvider", typeHierarchy: "TypeHierarchyProvider", callHierarchy: "CallHierarchyProvider" }[type]}`;
        languages[name] = register(type);
    }
    const configValues = { "lsp.enabled": lspEnabled, "lsp.trace": false };
    const vscode = {
        window: {
            createOutputChannel: () => new FakeOutput(),
            createStatusBarItem: () => new FakeStatus(),
            showInformationMessage: () => Promise.resolve(),
            showWarningMessage: () => Promise.resolve(),
        },
        workspace: {
            workspaceFolders: [],
            textDocuments: [],
            getConfiguration: () => ({ get: (key, def) => (key in configValues ? configValues[key] : def) }),
            onDidOpenTextDocument: mkDisposable,
            onDidChangeTextDocument: mkDisposable,
            onDidSaveTextDocument: mkDisposable,
            onDidCloseTextDocument: mkDisposable,
            onDidChangeConfiguration: mkDisposable,
        },
        languages,
        commands: { registerCommand: (id) => { record.commands.push(id); return mkDisposable(); } },
        StatusBarAlignment: { Left: 1, Right: 2 },
        DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2, Hint: 3 },
        CompletionItemKind: { Keyword: 13, Module: 8 },
        InlayHintKind: { Type: 1, Parameter: 2 },
        InsertTextFormat: { PlainText: 1, Snippet: 2 },
        CodeActionKind: { Empty: { value: "" }, QuickFix: { value: "quickfix" }, Refactor: { value: "refactor" }, Source: { value: "source" } },
        SemanticTokensLegend,
    };
    return { vscode, record };
}

/* 注入 fake vscode（activate 内部会 require("vscode")，patch 需在调用期间生效） */
const Module = require("node:module");
const originalLoad = Module._load;
let current = makeFakeVscode({ lspEnabled: false });
Module._load = function patched(request, parent, isMain) {
    if (request === "vscode") return current.vscode;
    return originalLoad.call(this, request, parent, isMain);
};

const ext = require(resolve(root, "src", "extension.js"));
const makeContext = () => ({ subscriptions: [], extensionPath: root, extension: { packageJSON: { version: "0.2.0" } } });

/* ---------- 1 默认模式 ---------- */

let before = problems.length;
{
    const context = makeContext();
    try { ext.activate(context); } catch (err) { fail(`默认模式 activate 抛异常：${err?.stack ?? err}`); }
    const types = new Set(current.record.providers.map((p) => p.type));
    for (const t of ["hover", "completion", "inlayHint"]) if (!types.has(t)) fail(`默认模式缺 provider：${t}（got ${[...types].join(",")}）`);
    if (types.has("semanticTokens")) fail("默认模式不应注册 LSP semanticTokens");
    for (const id of ["mortise.checkFile", "mortise.checkWorkspace", "mortise.openDoc", "mortise.showReferences", "mortise.showOutput", "mortise.copyMcpConfig"])
        if (!current.record.commands.includes(id)) fail(`默认模式未注册命令：${id}`);
    if (!current.record.collections.length) fail("默认模式未创建诊断集合");
    if (!current.record.statusBars[0]?.shown) fail("默认模式状态栏未 show");
    try { ext.deactivate(); } catch (err) { fail(`默认模式 deactivate 抛异常：${err?.stack ?? err}`); }
}
if (problems.length === 0) {
    notes.push(`默认模式 activate/deactivate OK（${current.record.providers.length} 个自研 provider、${current.record.commands.length} 个命令、${current.record.collections.length} 个诊断集合）`);
}

/* ---------- 2 LSP 模式（真实拉起 src/lsp/server.js） ---------- */

before = problems.length;
current = makeFakeVscode({ lspEnabled: true });
{
    const context = makeContext();
    try { ext.activate(context); } catch (err) { fail(`LSP 模式 activate 抛异常：${err?.stack ?? err}`); }
    const startedAt = Date.now();
    while (Date.now() - startedAt < 8000) {
        if (current.record.providers.some((p) => p.type === "semanticTokens")) break;
        await sleep(100);
    }
    const types = new Set(current.record.providers.map((p) => p.type));
    if (!types.has("hover")) fail(`LSP 模式缺 hover provider（got ${[...types].join(",")}）`);
    if (!types.has("semanticTokens")) fail("LSP 模式缺 semanticTokens provider（server 已声明 legend）");
    if (types.has("inlayHint") && !types.has("formatting")) fail("LSP 模式 provider 注册不完整");
    if (!current.record.collections.length) fail("LSP 模式未创建诊断集合");
    const selfHover = current.record.providers.filter((p) => p.type === "hover").length;
    if (selfHover !== 1) fail(`LSP 模式应只有 LSP 的 hover provider（got ${selfHover}）`);
    for (const id of ["mortise.checkFile", "mortise.checkWorkspace", "mortise.copyMcpConfig"]) if (!current.record.commands.includes(id)) fail(`LSP 模式未注册命令：${id}`);
    try { ext.deactivate(); } catch (err) { fail(`LSP 模式 deactivate 抛异常：${err?.stack ?? err}`); }
    for (const sub of context.subscriptions) { try { sub?.dispose?.(); } catch { /* ignore */ } }
    await sleep(600);
}
if (problems.length === 0) {
    notes.push(`LSP 模式 activate/deactivate OK（真实 LSP 服务器；${current.record.providers.length} 类 provider、含 semanticTokens）`);
} else if (current.record.outputLines.length) {
    notes.push(`输出通道尾部：\n${current.record.outputLines.slice(-8).join("\n")}`);
}

Module._load = originalLoad;

const passed = problems.length === 0;
console.log(`激活冒烟：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
