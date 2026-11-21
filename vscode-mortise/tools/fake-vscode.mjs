/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 测试用 fake `vscode` 模块（check-activate / check-workspaceflow 共用）
 *
 * 只实现扩展实际用到的那部分 API：window / workspace / languages / commands +
 * 常用类与枚举。`makeFakeVscode(options)` 返回 { vscode, record }，record 里累积
 * 注册的 provider、命令、诊断集合、状态栏、输出行与弹窗消息，供断言使用
 *
 * 用法（ESM）：
 *   import { makeFakeVscode, installVscode } from "./fake-vscode.mjs";
 *   const fake = makeFakeVscode({ lspEnabled: false });
 *   const restore = installVscode(fake.vscode);   // patch Module._load
 *   ... require extension / activate ...
 *   restore();
 */
import { createRequire } from "node:module";

export const mkDisposable = () => ({ dispose() { /* ignore */ } });

export function makeFakeVscode({
    lspEnabled = false,
    workspaceFolders = [],
    textDocuments = [],
    findFiles = async () => [],
    configValues = {},
    compilerPath = "",
} = {}) {
    const record = {
        providers: [],
        commands: new Map(),
        collections: [],
        statusBars: [],
        outputLines: [],
        messages: [],
        listeners: {},
        quickPicks: [],
        quickPickChoice: 0,
    };

    class FakeCollection {
        constructor(name) { this.name = name; this.map = new Map(); record.collections.push(this); }
        set(uri, diags) { this.map.set(String(uri), diags); }
        has(uri) { return this.map.has(String(uri)); }
        delete(uri) { this.map.delete(String(uri)); }
        clear() { this.map.clear(); }
        entries() { return this.map.entries(); }
        dispose() { /* ignore */ }
    }
    class FakeOutput {
        appendLine(line) { record.outputLines.push(String(line)); }
        append() { /* ignore */ }
        show() { record.outputShown = (record.outputShown ?? 0) + 1; }
        dispose() { /* ignore */ }
    }
    class FakeStatus {
        constructor() { this.shown = false; record.statusBars.push(this); }
        show() { this.shown = true; } hide() { /* ignore */ } dispose() { /* ignore */ }
    }
    class FakePosition {
        constructor(line, character) { this.line = line; this.character = character; }
    }
    class FakeRange {
        constructor(a, b, c, d) {
            if (a instanceof FakePosition) { this.start = a; this.end = b; }
            else { this.start = new FakePosition(a, b); this.end = new FakePosition(c, d); }
        }
    }
    class FakeUri {
        constructor(s) { this.s = String(s); }
        static parse(s) { return new FakeUri(String(s)); }
        static file(p) { return new FakeUri(`file://${String(p)}`); }
        static joinPath(base, ...parts) { return new FakeUri(`${base?.toString?.() ?? base}/${parts.join("/")}`); }
        toString() { return this.s.startsWith("file:") ? this.s : `file://${this.s}`; }
        get fsPath() { return this.s.replace(/^file:\/\//, ""); }
    }
    class FakeDiagnostic {
        constructor(range, message, severity) { this.range = range; this.message = message; this.severity = severity; }
    }
    class FakeMarkdownString { constructor(value) { this.value = value; } }
    class FakeHover { constructor(contents, range) { this.contents = contents; this.range = range; } }
    class FakeCompletionItem { constructor(label, kind) { this.label = label; this.kind = kind; } }
    class FakeInlayHint { constructor(position, label, kind) { this.position = position; this.label = label; this.kind = kind; } }
    class SemanticTokensLegend { constructor(tokenTypes, tokenModifiers) { this.tokenTypes = tokenTypes; this.tokenModifiers = tokenModifiers; } }
    class SemanticTokens { constructor(data, resultId) { this.data = data; this.resultId = resultId; } }
    class SemanticTokensEdit { constructor(start, deleteCount, data) { Object.assign(this, { start, deleteCount, data }); } }
    class SemanticTokensEdits { constructor(edits, resultId) { this.edits = edits; this.resultId = resultId; } }

    const register = (type) => (...args) => {
        record.providers.push({ type, provider: args[1], legend: args[2] });
        return mkDisposable();
    };
    const languages = {
        createDiagnosticCollection: (name) => new FakeCollection(name),
        registerDocumentSemanticTokensProvider: register("semanticTokens"),
    };
    const PROVIDER_NAMES = {
        hover: "HoverProvider", completion: "CompletionItemProvider",
        definition: "DefinitionProvider", typeDefinition: "TypeDefinitionProvider",
        implementation: "ImplementationProvider", references: "ReferenceProvider",
        documentSymbol: "DocumentSymbolProvider", documentHighlight: "DocumentHighlightProvider",
        signatureHelp: "SignatureHelpProvider", foldingRange: "FoldingRangeProvider",
        selectionRange: "SelectionRangeProvider", documentLink: "DocumentLinkProvider",
        codeAction: "CodeActionsProvider", codeLens: "CodeLensProvider",
        inlayHint: "InlayHintsProvider", formatting: "DocumentFormattingEditProvider",
        rangeFormatting: "DocumentRangeFormattingEditProvider",
        onTypeFormatting: "OnTypeFormattingEditProvider", rename: "RenameProvider",
        workspaceSymbol: "WorkspaceSymbolProvider", typeHierarchy: "TypeHierarchyProvider",
        callHierarchy: "CallHierarchyProvider",
    };
    for (const [type, name] of Object.entries(PROVIDER_NAMES)) languages[`register${name}`] = register(type);

    /* VS Code 允许多个监听器：每个事件 key 存数组，`fire()` 依次触发（真实行为） */
    const listener = (key) => (cb) => {
        if (!Array.isArray(record.listeners[key])) record.listeners[key] = [];
        record.listeners[key].push(cb);
        return mkDisposable();
    };
    record.fire = (key, ...args) => {
        const list = Array.isArray(record.listeners[key]) ? record.listeners[key] : [];
        for (const cb of list) cb(...args);
        return list.length;
    };
    const config = { "lsp.enabled": lspEnabled, "lsp.trace": false, "compiler.path": compilerPath, ...configValues };
    const vscode = {
        window: {
            createOutputChannel: () => new FakeOutput(),
            createStatusBarItem: () => new FakeStatus(),
            showInformationMessage: (m, ...items) => {
                record.messages.push({ kind: "info", message: String(m), items });
                /* 默认选第一个按钮（模拟用户点击），便于测试「重载窗口」等动作链 */
                return Promise.resolve(items.length ? items[0] : undefined);
            },
            showWarningMessage: (m, ...items) => {
                record.messages.push({ kind: "warn", message: String(m), items });
                return Promise.resolve(items.length ? items[0] : undefined);
            },
            showQuickPick: (items, options) => {
                record.quickPicks.push({ items, options });
                const choice = record.quickPickChoice === undefined ? 0 : record.quickPickChoice;
                if (choice === null) return Promise.resolve(undefined);
                const list = Array.isArray(items) ? items : [];
                return Promise.resolve(list[choice]);
            },
            activeTextEditor: undefined,
        },
        workspace: {
            workspaceFolders,
            textDocuments,
            getConfiguration: () => ({ get: (key, def) => (key in config ? config[key] : def) }),
            getWorkspaceFolder: (uri) => workspaceFolders.find((f) => String(uri).startsWith(f.uri.toString())) ?? (workspaceFolders[0] ?? undefined),
            findFiles,
            onDidOpenTextDocument: listener("open"),
            onDidChangeTextDocument: listener("change"),
            onDidSaveTextDocument: listener("save"),
            onDidCloseTextDocument: listener("close"),
            onDidChangeConfiguration: listener("config"),
            onDidCreateFiles: listener("createFiles"),
            onDidDeleteFiles: listener("deleteFiles"),
            onDidRenameFiles: listener("renameFiles"),
            onDidChangeWorkspaceFolders: listener("workspaceFolders"),
        },
        languages,
        commands: {
            registerCommand: (id, fn) => { record.commands.set(id, fn); return mkDisposable(); },
            executeCommand: (id, ...args) => {
                record.executed = record.executed ?? [];
                record.executed.push({ id, args });
                return Promise.resolve(undefined);
            },
        },
        StatusBarAlignment: { Left: 1, Right: 2 },
        DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2, Hint: 3 },
        Diagnostic: FakeDiagnostic,
        Range: FakeRange,
        Position: FakePosition,
        Uri: FakeUri,
        MarkdownString: FakeMarkdownString,
        Hover: FakeHover,
        CompletionItem: FakeCompletionItem,
        CompletionItemKind: { Keyword: 13, Module: 8, Function: 3 },
        CompletionList: class { constructor(items, isIncomplete) { this.items = items; this.isIncomplete = isIncomplete; } },
        InlayHint: FakeInlayHint,
        InlayHintKind: { Type: 1, Parameter: 2 },
        InsertTextFormat: { PlainText: 1, Snippet: 2 },
        CodeActionKind: { Empty: { value: "" }, QuickFix: { value: "quickfix" }, Refactor: { value: "refactor" }, Source: { value: "source" } },
        SemanticTokensLegend, SemanticTokens, SemanticTokensEdit, SemanticTokensEdits,
    };
    return { vscode, record, configValues: config };
}

/* patch Module._load 让 require("vscode") 拿到 fake；返回 restore() */
export function installVscode(vscodeModule) {
    const Module = createRequire(import.meta.url)("node:module");
    const original = Module._load;
    Module._load = function patched(request, parent, isMain) {
        if (request === "vscode") return vscodeModule;
        return original.call(this, request, parent, isMain);
    };
    return () => { Module._load = original; };
}
