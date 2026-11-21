/* SPDX-License-Identifier: Apache-2.0 */
/* LSP 能力 ↔ README 一致性检查：
 *  ① `src/lsp/server.js` 的 dispatch 里处理的每个 LSP 方法（以及 initialize 的 capabilities 隐含方法）
 *     必须在 README.md 里有记录；
 *  ② README.md 里提到的每个 `textDocument/...`、`workspace/...`、`typeHierarchy/...`、
 *     `callHierarchy/...`、`codeLens/...` 方法必须在 dispatch 里存在（防止文档承诺未实现的能力）
 * 生命周期方法（initialize/initialized/shutdown/exit/$/...）不求写进 README
 * 加入：此前 README 与实现只靠人工同步（历史上出现过 `peek` 式的悬空承诺）
 */
import { readFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const serverSrc = readFileSync(join(root, "src/lsp/server.js"), "utf8");
const readme = readFileSync(join(root, "README.md"), "utf8");

const DISPATCH_RE = /method\s*===\s*"([A-Za-z$/]+)"/g;
const dispatched = new Set();
for (const m of serverSrc.matchAll(DISPATCH_RE)) dispatched.add(m[1]);

/* capabilities 的 provider key → 客户端会发的方法（请求类） */
const CAPABILITY_METHODS = {
    hoverProvider: ["textDocument/hover"],
    documentSymbolProvider: ["textDocument/documentSymbol"],
    definitionProvider: ["textDocument/definition"],
    referencesProvider: ["textDocument/references"],
    renameProvider: ["textDocument/rename", "textDocument/prepareRename"],
    typeDefinitionProvider: ["textDocument/typeDefinition"],
    implementationProvider: ["textDocument/implementation"],
    typeHierarchyProvider: [
        "textDocument/prepareTypeHierarchy",
        "typeHierarchy/supertypes",
        "typeHierarchy/subtypes",
    ],
    semanticTokensProvider: ["textDocument/semanticTokens/full"],
    inlayHintProvider: ["textDocument/inlayHint"],
    documentFormattingProvider: ["textDocument/formatting"],
    documentRangeFormattingProvider: ["textDocument/rangeFormatting"],
    documentOnTypeFormattingProvider: ["textDocument/onTypeFormatting"],
    documentHighlightProvider: ["textDocument/documentHighlight"],
    signatureHelpProvider: ["textDocument/signatureHelp"],
    workspaceSymbolProvider: ["workspace/symbol"],
    foldingRangeProvider: ["textDocument/foldingRange"],
    selectionRangeProvider: ["textDocument/selectionRange"],
    codeActionProvider: ["textDocument/codeAction"],
    diagnosticProvider: ["textDocument/diagnostic", "workspace/diagnostic"],
    callHierarchyProvider: [
        "textDocument/prepareCallHierarchy",
        "callHierarchy/incomingCalls",
        "callHierarchy/outgoingCalls",
    ],
    documentLinkProvider: ["textDocument/documentLink"],
    codeLensProvider: ["codeLens/resolve"],
    completionProvider: ["textDocument/completion"],
};
for (const key of Object.keys(CAPABILITY_METHODS))
    if (serverSrc.includes(`${key}:`) || serverSrc.includes(`${key} :`))
        for (const method of CAPABILITY_METHODS[key]) dispatched.add(method);

const LIFECYCLE = new Set(["initialize", "initialized", "shutdown", "exit", "$/cancelRequest"]);
/* 客户端→服务端通知（无需文档逐条列出）与服务端→客户端推送（不在 dispatch 里） */
const NOTIFICATIONS = new Set([
    "textDocument/didOpen", "textDocument/didChange", "textDocument/didClose", "textDocument/didSave",
    "workspace/didChangeConfiguration", "workspace/didChangeWatchedFiles", "workspace/didChangeWorkspaceFolders",
]);
const SERVER_PUSH = new Set(["textDocument/publishDiagnostics", "window/showMessage"]);
const problems = [];

for (const method of [...dispatched].sort()) {
    if (LIFECYCLE.has(method) || NOTIFICATIONS.has(method) || SERVER_PUSH.has(method)) continue;
    /* README 允许用方法名后缀简写：`callHierarchy/incomingCalls` → 文中写 `incomingCalls` 即可 */
    const tail = method.split("/").pop();
    const shorthand = new RegExp(`\\b${tail}\\b`).test(readme);
    if (!readme.includes(method) && !shorthand)
        problems.push(`dispatch 处理 '${method}'，但 README.md 未记录`);
}

const DOC_METHOD_RE = /\b(?:textDocument|workspace|typeHierarchy|callHierarchy|codeLens)\/[A-Za-z/]+/g;
const documented = new Set();
for (const m of readme.matchAll(DOC_METHOD_RE)) documented.add(m[0]);
for (const method of [...documented].sort())
    if (!dispatched.has(method) && !LIFECYCLE.has(method) && !NOTIFICATIONS.has(method) &&
        !SERVER_PUSH.has(method))
        problems.push(`README 承诺 '${method}'，但 server.js dispatch 未实现`);

if (problems.length) {
    for (const p of problems) console.error(`- ${p}`);
    console.error(`FAIL(lsp-docs): ${problems.length} 处 LSP 能力与 README 不一致`);
    process.exit(1);
}
console.log(`PASS(lsp-docs): ${dispatched.size} 个 LSP 方法与 README 记录一致`);
