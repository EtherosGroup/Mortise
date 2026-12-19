#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LSP → VS Code 适配层自检（fake vscode，不需要 VS Code / 编译器）
 *
 * 用最小 fake vscode（类 + 注册器记录）驱动 src/lspwiring.js：
 *  1 注册的 provider 种类齐全（hover/completion/definition/.../callHierarchy）
 *  2 publishDiagnostics → DiagnosticCollection（severity 0 起）
 *  3 各 provider 把 fake client 的 LSP 响应转换成 VS Code 类型（hover/completion/format/
 *    definition/codeAction/inlayHint/rename/selectionRange/documentSymbol/folding/highlight/
 *    signature/workspaceSymbol/typeHierarchy/callHierarchy）
 *  4 文本同步（didOpen/didChange/didSave/didClose）与配置转发
 *
 * 用法：cd vscode-mortise && node tools/check-lspwiring.mjs
 */
import { EventEmitter } from "node:events";
import { createRequire } from "node:module";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const sectionDone = (before, message) => { if (problems.length === before) notes.push(message); };
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);

/* ---------- fake vscode ---------- */

class Position { constructor(line, character) { this.line = line; this.character = character; } }
class Range {
    constructor(a, b, c, d) {
        if (a instanceof Position) { this.start = a; this.end = b; }
        else { this.start = new Position(a, b); this.end = new Position(c, d); }
    }
}
class Uri { constructor(s) { this.s = String(s); } static parse(s) { return new Uri(s); } toString() { return this.s; } }
class MarkdownString { constructor(value) { this.value = value; } }
class Hover { constructor(contents, range) { this.contents = contents; this.range = range; } }
class Diagnostic { constructor(range, message, severity) { this.range = range; this.message = message; this.severity = severity; } }
class DiagnosticRelatedInformation { constructor(location, message) { this.location = location; this.message = message; } }
class TextEdit { constructor(range, newText) { this.range = range; this.newText = newText; } }
class WorkspaceEdit { constructor() { this.entries = []; } set(uri, edits) { this.entries.push({ uri, edits }); } }
class CompletionItem { constructor(label, kind) { this.label = label; this.kind = kind; } }
class CompletionList { constructor(items, isIncomplete) { this.items = items; this.isIncomplete = isIncomplete; } }
class DocumentSymbol { constructor(name, detail, kind, range, selectionRange) { Object.assign(this, { name, detail, kind, range, selectionRange }); } }
class SymbolInformation { constructor(name, kind, containerName, location) { Object.assign(this, { name, kind, containerName, location }); } }
class Location { constructor(uri, range) { this.uri = uri; this.range = range; } }
class FoldingRange { constructor(startLine, endLine) { this.startLine = startLine; this.endLine = endLine; } }
class SelectionRange { constructor(range, parent) { this.range = range; this.parent = parent; } }
class DocumentHighlight { constructor(range, kind) { this.range = range; this.kind = kind; } }
class SignatureHelp { constructor() { this.signatures = []; } }
class SignatureInformation { constructor(label) { this.label = label; this.parameters = []; } }
class ParameterInformation { constructor(label) { this.label = label; } }
class DocumentLink { constructor(range, target) { this.range = range; this.target = target; } }
class InlayHint { constructor(position, label) { this.position = position; this.label = label; } }
class InlayHintLabelPart { constructor(value) { this.value = value; } }
class CodeAction { constructor(title, kind) { this.title = title; this.kind = kind; } }
class CodeLens { constructor(range, command) { this.range = range; this.command = command; } }
class Command { constructor(title, command, ...args) { this.title = title; this.command = command; this.arguments = args; } }
class TypeHierarchyItem { constructor(kind, name, detail, uri, range, selectionRange) { Object.assign(this, { kind, name, detail, uri, range, selectionRange }); } }
class CallHierarchyItem { constructor(kind, name, detail, uri, range, selectionRange) { Object.assign(this, { kind, name, detail, uri, range, selectionRange }); } }
class SemanticTokensLegend { constructor(tokenTypes, tokenModifiers) { this.tokenTypes = tokenTypes; this.tokenModifiers = tokenModifiers; } }
class SemanticTokens { constructor(data, resultId) { this.data = data; this.resultId = resultId; } }
class SemanticTokensEdit { constructor(start, deleteCount, data) { Object.assign(this, { start, deleteCount, data }); } }
class SemanticTokensEdits { constructor(edits, resultId) { this.edits = edits; this.resultId = resultId; } }

const record = [];
const mkDisposable = () => ({ dispose() { /* ignore */ } });
class FakeCollection {
    constructor(name) { this.name = name; this.entries = new Map(); }
    set(uri, diags) { this.entries.set(uri.toString(), diags); }
    delete(uri) { this.entries.delete(uri.toString()); }
    dispose() { /* ignore */ }
}
const registrar = (type, argIndex) => (...args) => {
    record.push({ type, provider: args[argIndex] });
    return mkDisposable();
};
const fakeLanguages = {
    createDiagnosticCollection: (name) => new FakeCollection(name),
    registerHoverProvider: registrar("hover", 1),
    registerCompletionItemProvider: registrar("completion", 1),
    registerDefinitionProvider: registrar("definition", 1),
    registerTypeDefinitionProvider: registrar("typeDefinition", 1),
    registerImplementationProvider: registrar("implementation", 1),
    registerReferenceProvider: registrar("references", 1),
    registerDocumentSymbolProvider: registrar("documentSymbol", 1),
    registerDocumentHighlightProvider: registrar("documentHighlight", 1),
    registerSignatureHelpProvider: registrar("signatureHelp", 1),
    registerFoldingRangeProvider: registrar("foldingRange", 1),
    registerSelectionRangeProvider: registrar("selectionRange", 1),
    registerDocumentLinkProvider: registrar("documentLink", 1),
    registerCodeActionsProvider: registrar("codeAction", 1),
    registerCodeLensProvider: registrar("codeLens", 1),
    registerInlayHintsProvider: registrar("inlayHint", 1),
    registerDocumentFormattingEditProvider: registrar("formatting", 1),
    registerDocumentRangeFormattingEditProvider: registrar("rangeFormatting", 1),
    registerOnTypeFormattingEditProvider: registrar("onTypeFormatting", 1),
    registerRenameProvider: registrar("rename", 1),
    registerWorkspaceSymbolProvider: registrar("workspaceSymbol", 0),
    registerTypeHierarchyProvider: registrar("typeHierarchy", 1),
    registerCallHierarchyProvider: registrar("callHierarchy", 1),
    registerDocumentSemanticTokensProvider: (...args) => { record.push({ type: "semanticTokens", provider: args[1], legend: args[2] }); return mkDisposable(); },
};
const fakeWorkspace = {
    textDocuments: [],
    onDidOpenTextDocument: (cb) => { record.push({ type: "openListener", cb }); return mkDisposable(); },
    onDidChangeTextDocument: (cb) => { record.push({ type: "changeListener", cb }); return mkDisposable(); },
    onDidSaveTextDocument: (cb) => { record.push({ type: "saveListener", cb }); return mkDisposable(); },
    onDidCloseTextDocument: (cb) => { record.push({ type: "closeListener", cb }); return mkDisposable(); },
    onDidChangeConfiguration: (cb) => { record.push({ type: "configListener", cb }); return mkDisposable(); },
    onDidCreateFiles: (cb) => { record.push({ type: "createFilesListener", cb }); return mkDisposable(); },
    onDidDeleteFiles: (cb) => { record.push({ type: "deleteFilesListener", cb }); return mkDisposable(); },
    onDidRenameFiles: (cb) => { record.push({ type: "renameFilesListener", cb }); return mkDisposable(); },
    getConfiguration: () => ({ get: (_key, def) => def }),
};
const fakeVscode = {
    Position, Range, Uri, MarkdownString, Hover, Diagnostic, DiagnosticRelatedInformation,
    TextEdit, WorkspaceEdit, CompletionItem, CompletionList, DocumentSymbol, SymbolInformation,
    Location, FoldingRange, SelectionRange, DocumentHighlight, SignatureHelp, SignatureInformation,
    ParameterInformation, DocumentLink, InlayHint, InlayHintLabelPart, CodeAction, CodeLens, Command,
    TypeHierarchyItem, CallHierarchyItem, SemanticTokensLegend, SemanticTokens, SemanticTokensEdit, SemanticTokensEdits,
    DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2, Hint: 3 },
    InlayHintKind: { Type: 1, Parameter: 2 },
    InsertTextFormat: { PlainText: 1, Snippet: 2 },
    SymbolKind: { Class: 4, Method: 5, Function: 11 },
    CodeActionKind: {
        Empty: { value: "" }, QuickFix: { value: "quickfix" },
        Refactor: { value: "refactor" }, Source: { value: "source" },
    },
    languages: fakeLanguages,
    workspace: fakeWorkspace,
};

/* ---------- fake LSP client ---------- */

const range = { start: { line: 1, character: 2 }, end: { line: 1, character: 5 } };
const docUri = "file:///tmp/a.mortise";
class FakeClient extends EventEmitter {
    constructor() {
        super();
        this.requests = [];
        this.notifications = [];
        this.serverCapabilities = { semanticTokensProvider: { legend: { tokenTypes: ["keyword", "type"], tokenModifiers: [] } } };
    }
    async request(method, params) {
        this.requests.push({ method, params });
        switch (method) {
            case "textDocument/hover": return { contents: { kind: "markdown", value: "**返回**" }, range };
            case "textDocument/completion": return { isIncomplete: false, items: [{ label: "add", kind: 3, detail: "s32 add()" }] };
            case "textDocument/definition":
            case "textDocument/typeDefinition":
            case "textDocument/implementation":
            case "textDocument/references": return [{ uri: docUri, range }];
            case "textDocument/documentSymbol": return [{
                name: "C", detail: "class C", kind: 5, range, selectionRange: range,
                children: [{ name: "m", kind: 6, range, selectionRange: range }],
            }];
            case "textDocument/documentHighlight": return [{ range, kind: 2 }];
            case "textDocument/signatureHelp": return { signatures: [{ label: "add(s32 a)", parameters: [{ label: "s32 a" }] }], activeSignature: 0, activeParameter: 0 };
            case "textDocument/foldingRange": return [{ startLine: 1, endLine: 3, kind: "region" }];
            case "textDocument/selectionRange": return [{ range }];
            case "textDocument/documentLink": return [{ range, target: "file:///tmp/b.mortise" }];
            case "textDocument/codeAction": return [{ title: "修复", kind: "quickfix", isPreferred: true, edit: { changes: { [docUri]: [{ range, newText: "" }] } } }];
            case "textDocument/codeLens":
            case "codeLens/resolve": return [{ range, command: { title: "1 处引用", command: "mortise.showReferences", arguments: [] } }];
            case "textDocument/inlayHint": return [{ position: { line: 2, character: 4 }, label: " 长度", kind: 1, paddingLeft: true }];
            case "textDocument/formatting":
            case "textDocument/rangeFormatting":
            case "textDocument/onTypeFormatting": return [{ range, newText: "    s32 x = 1;" }];
            case "textDocument/prepareRename": return { range, placeholder: "x" };
            case "textDocument/rename": return { changes: { [docUri]: [{ range, newText: "y" }] } };
            case "workspace/symbol": return [{ name: "add", kind: 12, containerName: "app", location: { uri: docUri, range } }];
            case "textDocument/prepareTypeHierarchy": return [{ name: "Base", kind: 5, uri: docUri, range, selectionRange: range }];
            case "typeHierarchy/supertypes": return [{ name: "Root", kind: 5, uri: docUri, range, selectionRange: range }];
            case "typeHierarchy/subtypes": return [];
            case "textDocument/prepareCallHierarchy": return [{ name: "main", kind: 12, uri: docUri, range, selectionRange: range }];
            case "callHierarchy/incomingCalls": return [{ from: { name: "caller", kind: 12, uri: docUri, range, selectionRange: range }, fromRanges: [range] }];
            case "callHierarchy/outgoingCalls": return [{ to: { name: "callee", kind: 12, uri: docUri, range, selectionRange: range }, fromRanges: [range] }];
            case "textDocument/semanticTokens/full": return { data: [0, 0, 5, 1, 0], resultId: "1" };
            case "textDocument/semanticTokens/full/delta": return { resultId: "2", edits: [{ start: 0, deleteCount: 5, data: [0, 0, 3, 2, 0] }] };
            case "workspace/diagnostic": return { items: [{ kind: "full", uri: docUri, version: 1, resultId: "r1", items: [{ range, severity: 1, message: "undefined identifier 'x'" }] }] };
            default: return null;
        }
    }
    notify(method, params) { this.notifications.push({ method, params }); }
}

/* ---------- 测试 ---------- */


let before = problems.length;
const client = new FakeClient();
const fakeDoc = { uri: Uri.parse(docUri), languageId: "mortise", version: 1, getText: () => "package app;\ns32 main() { return 0; }\n" };
fakeWorkspace.textDocuments = [fakeDoc];
const output = { appendLine() { /* ignore */ } };
const { registerLspFeatures, requestWorkspaceDiagnostics } = require(resolve(root, "src", "lspwiring.js"));
const reg = registerLspFeatures({ vscode: fakeVscode, client, output });
const types = new Set(record.map((r) => r.type));
const expected = [
    "hover", "completion", "definition", "typeDefinition", "implementation", "references",
    "documentSymbol", "documentHighlight", "signatureHelp", "foldingRange", "selectionRange",
    "documentLink", "codeAction", "codeLens", "inlayHint", "formatting", "rangeFormatting",
    "onTypeFormatting", "rename", "workspaceSymbol", "typeHierarchy", "callHierarchy",
    "semanticTokens",
];
for (const t of expected) if (!types.has(t)) fail(`未注册 provider：${t}`);
if (!reg.disposables.length || !reg.diagnostics) fail("registerLspFeatures 返回值不完整");
if (!client.notifications.some((n) => n.method === "textDocument/didOpen")) fail("初始已打开文档未发送 didOpen");
sectionDone(before, `provider 注册 OK（${expected.length} 类，disposables ${reg.disposables.length}，初始 didOpen 已发）`);

const byType = (t) => record.find((r) => r.type === t).provider;
const pos = new Position(1, 2);

before = problems.length;
{
    client.emit("notification", "textDocument/publishDiagnostics", {
        uri: docUri, diagnostics: [{ range, severity: 1, message: "undefined identifier 'x'" }],
    });
    const stored = reg.diagnostics.entries.get(docUri);
    if (!stored || stored.length !== 1) fail("publishDiagnostics 未写入 DiagnosticCollection");
    else if (stored[0].severity !== 0) fail(`诊断 severity 应为 0（LSP 1 → VS Code 0），实得 ${stored[0].severity}`);
    client.emit("notification", "textDocument/publishDiagnostics", { uri: docUri, diagnostics: [] });
    if (reg.diagnostics.entries.has(docUri)) fail("空诊断应删除集合项");
}
sectionDone(before, "publishDiagnostics → DiagnosticCollection OK（severity 映射/空诊断清除）");

before = problems.length;
{
    const hover = await byType("hover").provideHover(fakeDoc, pos);
    if (!(hover instanceof Hover) || hover.contents.value !== "**返回**") fail(`hover 适配不对：${JSON.stringify(hover)}`);
    const comp = await byType("completion").provideCompletionItems(fakeDoc, pos);
    if (!(comp instanceof CompletionList) || comp.items[0].kind !== 2) fail(`completion 适配不对：${JSON.stringify(comp)}`);
    const defs = await byType("definition").provideDefinition(fakeDoc, pos);
    if (!Array.isArray(defs) || !(defs[0] instanceof Location)) fail("definition 适配不对");
    const symbols = await byType("documentSymbol").provideDocumentSymbols(fakeDoc);
    if (!(symbols[0] instanceof DocumentSymbol) || symbols[0].kind !== 4 || symbols[0].children[0].kind !== 5) fail(`documentSymbol 适配不对：${JSON.stringify(symbols[0])}`);
    const folds = await byType("foldingRange").provideFoldingRanges(fakeDoc);
    if (!(folds[0] instanceof FoldingRange)) fail("foldingRange 适配不对");
    const sel = await byType("selectionRange").provideSelectionRanges(fakeDoc, [pos]);
    if (!(sel[0] instanceof SelectionRange)) fail("selectionRange 适配不对");
    const links = await byType("documentLink").provideDocumentLinks(fakeDoc);
    if (!(links[0] instanceof DocumentLink) || links[0].target.toString() !== "file:///tmp/b.mortise") fail("documentLink 适配不对");
    const hints = await byType("inlayHint").provideInlayHints(fakeDoc, new Range(0, 0, 5, 0));
    if (!(hints[0] instanceof InlayHint) || hints[0].label !== " 长度" || hints[0].kind !== 1) fail(`inlayHint 适配不对：${JSON.stringify(hints[0])}`);
    const sig = await byType("signatureHelp").provideSignatureHelp(fakeDoc, pos);
    if (!(sig instanceof SignatureHelp) || sig.signatures[0].label !== "add(s32 a)") fail("signatureHelp 适配不对");
    sectionDone(before, "hover / completion / definition / documentSymbol / 折叠 / 选择 / 链接 / 行内提示 / 签名 OK");
}

before = problems.length;
{
    const edits = await byType("formatting").provideDocumentFormattingEdits(fakeDoc, { tabSize: 4, insertSpaces: true });
    if (!(edits[0] instanceof TextEdit) || edits[0].newText !== "    s32 x = 1;") fail("formatting 适配不对");
    const rangeEdits = await byType("rangeFormatting").provideDocumentRangeFormattingEdits(fakeDoc, new Range(0, 0, 1, 0), { tabSize: 4, insertSpaces: true });
    if (!(rangeEdits[0] instanceof TextEdit)) fail("rangeFormatting 适配不对");
    const onType = await byType("onTypeFormatting").provideOnTypeFormattingEdits(fakeDoc, pos, "\n", { tabSize: 4, insertSpaces: true });
    if (!(onType[0] instanceof TextEdit)) fail("onTypeFormatting 适配不对");
    const actions = await byType("codeAction").provideCodeActions(fakeDoc, new Range(0, 0, 1, 0), { diagnostics: [], only: undefined });
    const action = actions[0];
    if (!(action instanceof CodeAction) || !action.isPreferred || action.kind.value !== "quickfix") fail(`codeAction 适配不对：${JSON.stringify(action)}`);
    if (!(action.edit instanceof WorkspaceEdit) || action.edit.entries.length !== 1) fail("codeAction 的 WorkspaceEdit 不对");
    const lenses = await byType("codeLens").provideCodeLenses(fakeDoc);
    if (!(lenses[0] instanceof CodeLens)) fail("codeLens 适配不对");
    const resolved = await byType("codeLens").resolveCodeLens(lenses[0]);
    if (!resolved.command || resolved.command.command !== "mortise.showReferences") fail("codeLens resolve 适配不对");
    const prepare = await byType("rename").prepareRename(fakeDoc, pos);
    if (!(prepare instanceof Range)) fail("prepareRename 适配不对");
    const we = await byType("rename").provideRenameEdits(fakeDoc, pos, "y");
    if (!(we instanceof WorkspaceEdit) || we.entries[0].edits[0].newText !== "y") fail("rename WorkspaceEdit 不对");
    sectionDone(before, "formatting / rangeFormatting / onTypeFormatting / codeAction / codeLens / rename OK");
}

before = problems.length;
{
    const wsSymbols = await byType("workspaceSymbol").provideWorkspaceSymbols("ad");
    if (!(wsSymbols[0] instanceof SymbolInformation) || wsSymbols[0].kind !== 11) fail("workspaceSymbol 适配不对");
    const th = await byType("typeHierarchy").prepareTypeHierarchy(fakeDoc, pos);
    if (!(th[0] instanceof TypeHierarchyItem)) fail("typeHierarchy prepare 适配不对");
    const supers = await byType("typeHierarchy").provideTypeHierarchySupertypes(th[0]);
    if (!(supers[0] instanceof TypeHierarchyItem) || supers[0].name !== "Root") fail("typeHierarchy supertypes 适配不对");
    const ch = await byType("callHierarchy").prepareCallHierarchy(fakeDoc, pos);
    if (!(ch[0] instanceof CallHierarchyItem)) fail("callHierarchy prepare 适配不对");
    const incoming = await byType("callHierarchy").provideCallHierarchyIncomingCalls(ch[0]);
    if (!(incoming[0].from instanceof CallHierarchyItem) || incoming[0].fromRanges.length !== 1) fail("callHierarchy incoming 适配不对");
    const outgoing = await byType("callHierarchy").provideCallHierarchyOutgoingCalls(ch[0]);
    if (!(outgoing[0].to instanceof CallHierarchyItem)) fail("callHierarchy outgoing 适配不对");
    const semRecord = record.find((r) => r.type === "semanticTokens");
    if (!semRecord || !(semRecord.legend instanceof SemanticTokensLegend)) fail("semanticTokens legend 未构造");
    const tokens = await semRecord.provider.provideDocumentSemanticTokens(fakeDoc);
    if (!(tokens instanceof SemanticTokens) || !(tokens.data instanceof Uint32Array) || tokens.data.length !== 5) fail("semanticTokens 适配不对");
    if (typeof semRecord.provider.provideDocumentSemanticTokensEdits !== "function") fail("semanticTokens 缺 provideDocumentSemanticTokensEdits");
    else {
        const edits = await semRecord.provider.provideDocumentSemanticTokensEdits(fakeDoc, tokens.resultId);
        if (!(edits instanceof SemanticTokensEdits) || !(edits.edits[0] instanceof SemanticTokensEdit)) fail("semanticTokens delta 适配不对");
        else if (!(edits.edits[0].data instanceof Uint32Array) || edits.edits[0].data.length !== 5) fail("semanticTokens delta data 未转 Uint32Array");
    }
    sectionDone(before, "workspaceSymbol / typeHierarchy / callHierarchy / semanticTokens OK");
}

before = problems.length;
{
    const open = record.find((r) => r.type === "changeListener");
    open.cb({ document: fakeDoc });
    if (!client.notifications.some((n) => n.method === "textDocument/didChange")) fail("didChange 未转发");
    record.find((r) => r.type === "saveListener").cb(fakeDoc);
    if (!client.notifications.some((n) => n.method === "textDocument/didSave")) fail("didSave 未转发");
    record.find((r) => r.type === "closeListener").cb(fakeDoc);
    if (!client.notifications.some((n) => n.method === "textDocument/didClose")) fail("didClose 未转发");
    record.find((r) => r.type === "configListener").cb({ affectsConfiguration: () => true });
    const cfgNote = client.notifications.find((n) => n.method === "workspace/didChangeConfiguration");
    if (!cfgNote || !cfgNote.params?.settings?.mortise) fail("didChangeConfiguration 未转发");
    const newDoc = { uri: Uri.parse("file:///tmp/new.mortise"), languageId: "mortise", version: 1, getText: () => "" };
    record.find((r) => r.type === "openListener").cb(newDoc);
    if (!client.notifications.filter((n) => n.method === "textDocument/didOpen").some((n) => n.params.textDocument.uri === "file:///tmp/new.mortise")) fail("新文档 didOpen 未转发");
    sectionDone(before, "文本同步与配置转发 OK（didOpen/didChange/didSave/didClose/didChangeConfiguration）");

{
    const problemsBefore = problems.length;
    const uriA = Uri.parse("file:///tmp/created.mortise");
    record.find((r) => r.type === "createFilesListener").cb({ files: [uriA] });
    if (!client.notifications.some((n) => n.method === "workspace/didCreateFiles" && n.params.files[0].uri === "file:///tmp/created.mortise"))
        fail("didCreateFiles 未转发");
    record.find((r) => r.type === "deleteFilesListener").cb({ files: [uriA] });
    if (!client.notifications.some((n) => n.method === "workspace/didDeleteFiles")) fail("didDeleteFiles 未转发");
    record.find((r) => r.type === "renameFilesListener").cb({
        files: [{ oldUri: Uri.parse("file:///tmp/old.mortise"), newUri: Uri.parse("file:///tmp/new.mortise") }],
    });
    const rename = client.notifications.filter((n) => n.method === "workspace/didRenameFiles").pop();
    if (!rename || rename.params.files[0].oldUri !== "file:///tmp/old.mortise" || rename.params.files[0].newUri !== "file:///tmp/new.mortise")
        fail("didRenameFiles 未转发或字段不对");
    /* 空事件不应发通知 */
    const before = client.notifications.filter((n) => n.method === "workspace/didRenameFiles").length;
    record.find((r) => r.type === "renameFilesListener").cb({ files: [] });
    if (client.notifications.filter((n) => n.method === "workspace/didRenameFiles").length !== before) fail("空 rename 事件不应发通知");
    if (problems.length === problemsBefore) notes.push("文件创建/删除/重命名转发 OK（空事件不发送）");
}

before = problems.length;
{
    const wsReport = await requestWorkspaceDiagnostics(client, { previousResultIds: [] });
    if (!Array.isArray(wsReport?.items) || wsReport.items.length !== 1) fail("requestWorkspaceDiagnostics 结果形状不对");
    else if (wsReport.items[0].kind !== "full" || wsReport.items[0].diagnostics[0].severity !== 0)
        fail(`workspace 诊断转换不对：${JSON.stringify(wsReport.items[0]).slice(0, 200)}`);
    if (!client.requests.some((r) => r.method === "workspace/diagnostic")) fail("未发出 workspace/diagnostic 请求");
    sectionDone(before, "workspace/diagnostic 客户端helper OK（full 报告 → 描述对象）");
}
}

/* ---------- createClientRouter：多根分派 ---------- */

before = problems.length;
{
    const { createClientRouter } = require(resolve(root, "src", "lspwiring.js"));
    const madeClients = () => {
        const calls = { requests: [], notifications: [] };
        return {
            calls,
            client: {
                serverCapabilities: { hoverProvider: true },
                request: async (method, params) => { calls.requests.push({ method, params }); return { method }; },
                notify: (method, params) => calls.notifications.push({ method, params }),
                on: () => { /* ignore */ },
                kill: () => { /* ignore */ },
                shutdown: async () => 0,
            },
        };
    };
    const a = madeClients();
    const b = madeClients();
    const router = createClientRouter({ clients: [a.client, b.client], roots: ["/ws/a", "/ws/b"] });
    if (router.clients.length !== 2) fail("router.clients 应为 2");

    /* 文档 URI 归属分派：/ws/b 的文件只发给 b */
    await router.request("textDocument/hover", { textDocument: { uri: "file:///ws/b/x.mortise" } });
    if (b.calls.requests.length !== 1 || a.calls.requests.length !== 0) fail("router 未按 URI 归属分派到 b");
    await router.request("textDocument/hover", { textDocument: { uri: "file:///ws/a/y.mortise" } });
    if (a.calls.requests.length !== 1) fail("router 未按 URI 归属分派到 a");

    /* 工作区级合并：workspace/diagnostic 合并 items、workspace/symbol 拼接数组 */
    a.calls.requests.length = 0; b.calls.requests.length = 0;
    b.client.request = async () => ({ items: [{ uri: "file:///ws/b/1" }] });
    a.client.request = async () => ({ items: [{ uri: "file:///ws/a/1" }] });
    const merged = await router.request("workspace/diagnostic", { previousResultIds: [] });
    if (!Array.isArray(merged?.items) || merged.items.length !== 2) fail(`router workspace/diagnostic 未合并：${JSON.stringify(merged)}`);
    a.client.request = async () => [{ name: "A" }];
    b.client.request = async () => [{ name: "B" }];
    const syms = await router.request("workspace/symbol", { query: "" });
    if (!Array.isArray(syms) || syms.length !== 2) fail(`router workspace/symbol 未拼接：${JSON.stringify(syms)}`);

    /* 单 URI notify 归属；无归属 notify 发全部 */
    router.notify("textDocument/didChange", { textDocument: { uri: "file:///ws/b/z.mortise" }, contentChanges: [] });
    if (b.calls.notifications.filter((n) => n.method === "textDocument/didChange").length !== 1) fail("router notify 未按归属发送");
    if (a.calls.notifications.some((n) => n.method === "textDocument/didChange")) fail("router notify 误发到无关根");
    router.notify("workspace/didChangeConfiguration", { settings: {} });
    if (a.calls.notifications.filter((n) => n.method === "workspace/didChangeConfiguration").length !== 1
        || b.calls.notifications.filter((n) => n.method === "workspace/didChangeConfiguration").length !== 1)
        fail("router 无归属 notify 应发给全部客户端");

    /* 文件操作按 files[] 归属分桶 */
    a.calls.notifications.length = 0; b.calls.notifications.length = 0;
    router.notify("workspace/didRenameFiles", { files: [
        { oldUri: "file:///ws/a/old.mortise", newUri: "file:///ws/a/new.mortise" },
        { oldUri: "file:///ws/b/old.mortise", newUri: "file:///ws/b/new.mortise" },
    ] });
    const aRename = a.calls.notifications.filter((n) => n.method === "workspace/didRenameFiles");
    const bRename = b.calls.notifications.filter((n) => n.method === "workspace/didRenameFiles");
    if (aRename.length !== 1 || bRename.length !== 1) fail("router 文件操作未按归属分桶");
    else if (!aRename[0].params.files.every((f) => String(f.oldUri).includes("/ws/a/"))) fail("router 分桶内容错（a）");
    else if (!bRename[0].params.files.every((f) => String(f.oldUri).includes("/ws/b/"))) fail("router 分桶内容错（b）");

    /* 嵌套根：更长前缀优先 */
    const c = madeClients();
    const nested = createClientRouter({ clients: [b.client, c.client], roots: ["/ws", "/ws/deep"] });
    await nested.request("textDocument/hover", { textDocument: { uri: "file:///ws/deep/x.mortise" } });
    if (c.calls.requests.length !== 1) fail("router 嵌套根未取最长匹配");

    /* update(): 后续根补进来 */
    const single = createClientRouter({ clients: [a.client], roots: ["/ws/a"] });
    if (single.clients.length !== 1) fail("单根 router.clients 应为 1");
    single.update([a.client, b.client], ["/ws/a", "/ws/b"]);
    if (single.clients.length !== 2) fail("router.update 未补入新客户端");
}
if (problems.length === before) notes.push("createClientRouter OK（归属分派 / 工作区合并 / 文件操作分桶 / 嵌套根 / update）");

const passed = problems.length === 0;
console.log(`LSP 适配层：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
