/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LSP → VS Code 适配层（由 extension.js 在 mortise.lsp.enabled 打开时调用）
 *
 * 职责：把 src/lspclient.js 的 LSP 会话接到 VS Code API：
 *   - publishDiagnostics → DiagnosticCollection；
 *   - 注册 hover / completion / definition / typeDefinition / implementation / references /
 *     documentSymbol / documentHighlight / signatureHelp / foldingRange / selectionRange /
 *     documentLink / codeAction / codeLens(+resolve) / inlayHint / formatting / rangeFormatting /
 *     onTypeFormatting / rename(+prepare) / workspaceSymbol / typeHierarchy / callHierarchy；
 *   - didOpen/didChange/didClose/didSave 与 workspace/didChangeConfiguration 转发
 *
 * 设计：不在模块顶层 require("vscode")（通过参数传入），因此可在无 VS Code 环境下用
 * tools/check-lspwiring.mjs 的 fake vscode 单测；所有转换走 src/lspconvert.js 的纯函数
 */
const conv = require("./lspconvert");

const LANGUAGE = "mortise";

function toPosition(vscode, p) {
    return new vscode.Position(p?.line ?? 0, p?.character ?? 0);
}
function toRange(vscode, r) {
    return new vscode.Range(toPosition(vscode, r?.start), toPosition(vscode, r?.end));
}
function toLocation(vscode, loc) {
    return new vscode.Location(vscode.Uri.parse(loc.uri), toRange(vscode, loc.range));
}
function toMarkdown(vscode, text) {
    const md = new vscode.MarkdownString(text);
    md.isTrusted = true;
    md.supportThemeIcons = true;
    return md;
}
function toDiagnostic(vscode, d) {
    const diag = new vscode.Diagnostic(toRange(vscode, d.range), d.message, d.severity);
    if (d.source) diag.source = d.source;
    if (d.code !== undefined) diag.code = d.code;
    if (Array.isArray(d.relatedInformation) && d.relatedInformation.length) {
        diag.relatedInformation = d.relatedInformation
            .filter((r) => r?.location)
            .map((r) => new vscode.DiagnosticRelatedInformation(toLocation(vscode, r.location), r.message));
    }
    return diag;
}
function toTextEdits(vscode, edits) {
    return edits.map((e) => new vscode.TextEdit(toRange(vscode, e.range), e.newText));
}
function toWorkspaceEdit(vscode, w) {
    if (!w) return undefined;
    const edit = new vscode.WorkspaceEdit();
    for (const change of w.changes ?? []) {
        edit.set(vscode.Uri.parse(change.uri), toTextEdits(vscode, change.edits));
    }
    return edit;
}
function toCompletionItem(vscode, item) {
    const ci = new vscode.CompletionItem(item.label, item.kind);
    if (item.detail) ci.detail = item.detail;
    if (item.documentation) ci.documentation = toMarkdown(vscode, item.documentation);
    if (item.insertText) ci.insertText = item.insertText;
    if (item.insertTextFormat === 2) ci.insertTextFormat = vscode.InsertTextFormat.Snippet;
    if (item.sortText) ci.sortText = item.sortText;
    if (item.filterText) ci.filterText = item.filterText;
    if (item.textEdit) ci.textEdit = new vscode.TextEdit(toRange(vscode, item.textEdit.range), item.textEdit.newText);
    return ci;
}
function toDocumentSymbol(vscode, s) {
    const sym = new vscode.DocumentSymbol(s.name, s.detail ?? "", s.kind, toRange(vscode, s.range), toRange(vscode, s.selectionRange));
    if (Array.isArray(s.children) && s.children.length) sym.children = s.children.map((ch) => toDocumentSymbol(vscode, ch));
    return sym;
}
function toSymbolInformation(vscode, s) {
    return new vscode.SymbolInformation(s.name, s.kind, s.containerName ?? "", toLocation(vscode, s.location));
}
function toCommand(vscode, command) {
    if (!command) return undefined;
    return new vscode.Command(command.title, command.command, ...(command.arguments ?? []));
}
function toCodeActionKind(vscode, kind) {
    const K = vscode.CodeActionKind ?? {};
    if (!kind) return K.Empty ?? undefined;
    if (kind.startsWith("quickfix")) return K.QuickFix;
    if (kind.startsWith("refactor")) return K.Refactor;
    if (kind.startsWith("source")) return K.Source;
    return K.Empty;
}
function toFoldingRange(vscode, r) {
    const fr = new vscode.FoldingRange(r.startLine, r.endLine);
    if (r.kind) fr.kind = r.kind;
    return fr;
}
function toSelectionRange(vscode, node) {
    if (!node) return undefined;
    const parent = toSelectionRange(vscode, node.parent);
    return new vscode.SelectionRange(toRange(vscode, node.range), parent);
}
function toDocumentHighlight(vscode, h) {
    return new vscode.DocumentHighlight(toRange(vscode, h.range), h.kind);
}
function toSignatureHelp(vscode, help) {
    if (!help) return undefined;
    const out = new vscode.SignatureHelp();
    out.signatures = help.signatures.map((sig) => {
        const info = new vscode.SignatureInformation(sig.label);
        if (sig.documentation) info.documentation = toMarkdown(vscode, sig.documentation);
        info.parameters = (sig.parameters ?? []).map((p) => {
            const param = new vscode.ParameterInformation(p.label);
            if (p.documentation) param.documentation = toMarkdown(vscode, p.documentation);
            return param;
        });
        if (Number.isInteger(sig.activeParameter)) info.activeParameter = sig.activeParameter;
        return info;
    });
    out.activeSignature = help.activeSignature;
    out.activeParameter = help.activeParameter;
    return out;
}
function toDocumentLink(vscode, link) {
    const dl = new vscode.DocumentLink(toRange(vscode, link.range), vscode.Uri.parse(link.target));
    if (link.tooltip) dl.tooltip = link.tooltip;
    return dl;
}
function toInlayHint(vscode, hint) {
    let label = hint.label;
    if (Array.isArray(hint.parts) && hint.parts.some((p) => p.location)) {
        label = hint.parts.map((p) => {
            const part = new vscode.InlayHintLabelPart(p.value);
            if (p.location) part.location = toLocation(vscode, p.location);
            return part;
        });
    }
    const out = new vscode.InlayHint(toPosition(vscode, hint.position), label);
    out.kind = hint.kind;
    if (hint.paddingLeft) out.paddingLeft = true;
    if (hint.paddingRight) out.paddingRight = true;
    if (hint.tooltip) out.tooltip = toMarkdown(vscode, hint.tooltip);
    return out;
}
function toTypeHierarchyItem(vscode, item) {
    const out = new vscode.TypeHierarchyItem(
        item.kind, item.name, item.detail ?? "",
        vscode.Uri.parse(item.uri), toRange(vscode, item.range), toRange(vscode, item.selectionRange),
    );
    if (item.data !== undefined) out.data = item.data;
    return out;
}
function toCallHierarchyItem(vscode, item) {
    const out = new vscode.CallHierarchyItem(
        item.kind, item.name, item.detail ?? "",
        vscode.Uri.parse(item.uri), toRange(vscode, item.range), toRange(vscode, item.selectionRange),
    );
    if (item.data !== undefined) out.data = item.data;
    return out;
}
const toRangeParams = (vscode, r) => ({
    start: { line: r.start.line, character: r.start.character },
    end: { line: r.end.line, character: r.end.character },
});
const toPositionParams = (doc, position) => ({ line: position.line, character: position.character });
const docUri = (doc) => doc.uri.toString();

/* ---------- 多根路由 ----------
 * 多根工作区里每个文件夹一个 LSP 客户端。把它包成**同一接口**的路由对象，provider 与注册逻辑
 * 完全不用改：`request`/`notify` 按文档 URI 归属分派，`on` 订阅全部客户端
 *
 * 归属判定：URI 落在哪个根的目录前缀下（取**最长**匹配的根，支持嵌套根）
 * 无法判定时的策略：
 *   - 合并型工作区请求（workspace/diagnostic、workspace/symbol）→ 合并全部客户端结果；
 *   - 其它工作区级请求 → 取第一个有结果的客户端；
 *   - 单 URI 的 notify 无归属 → 发给全部（保守）；
 *   - `files[]` 的 notify（didRenameFiles 等）→ 按文件归属分桶，无归属的文件发给全部
 *
 * 客户端列表是**活的**：多根下 initialize 并发，先就绪的根先注册 provider，后续根用 `update()` 补进来
 */
function createClientRouter({ clients, roots, log = () => {} }) {
    const state = {
        list: (Array.isArray(clients) ? clients : []).filter(Boolean),
        roots: (Array.isArray(roots) ? roots : []).map((r) => String(r ?? "")),
    };
    if (!state.list.length) throw new Error("createClientRouter: 至少需要一个客户端");

    const norm = (p) => String(p ?? "").replace(/\\/g, "/").replace(/\/+$/, "");
    const uriToPath = (uri) => {
        const t = String(uri ?? "");
        if (!t) return "";
        return norm(t.startsWith("file://") ? decodeURIComponentSafe(t.slice("file://".length)) : t);
    };
    const decodeURIComponentSafe = (t) => { try { return decodeURIComponent(t); } catch { return t; } };
    const clientIndexFor = (uri) => {
        const path = uriToPath(uri);
        if (!path) return -1;
        let best = -1;
        let bestLen = -1;
        state.roots.forEach((raw, i) => {
            const root = norm(raw);
            if (!root) return;
            if ((path === root || path.startsWith(root + "/")) && root.length > bestLen) {
                bestLen = root.length;
                best = i;
            }
        });
        return best < state.list.length ? best : -1;
    };
    const uriOfParams = (params) => params?.textDocument?.uri ?? params?.item?.uri ?? null;
    const WORKSPACE_MERGE = {
        "workspace/diagnostic": (results) => ({ items: results.flatMap((r) => (Array.isArray(r?.items) ? r.items : [])) }),
        "workspace/symbol": (results) => results.flatMap((r) => (Array.isArray(r) ? r : [])),
    };

    const router = {
        get serverCapabilities() { return state.list[0]?.serverCapabilities; },
        get clients() { return state.list; },
        get roots() { return state.roots; },
        /* 后续根就绪时更新（保持同一 router 对象，provider 无需重注册） */
        update(nextClients, nextRoots) {
            state.list = (Array.isArray(nextClients) ? nextClients : []).filter(Boolean);
            if (Array.isArray(nextRoots)) state.roots = nextRoots.map((r) => String(r ?? ""));
            return router;
        },
        clientFor(uri) {
            const idx = clientIndexFor(uri);
            return idx >= 0 ? state.list[idx] : state.list[0];
        },
        async request(method, params, opts) {
            const uri = uriOfParams(params);
            const idx = uri ? clientIndexFor(uri) : -1;
            if (idx >= 0) return state.list[idx].request(method, params, opts);
            const merge = WORKSPACE_MERGE[method];
            if (merge) {
                const results = await Promise.all(state.list.map((c) => c.request(method, params, opts).catch((err) => {
                    log(`${method} 失败（某根）：${err?.message ?? err}`);
                    return null;
                })));
                return merge(results);
            }
            for (const c of state.list) {
                try {
                    const r = await c.request(method, params, opts);
                    if (r !== null && r !== undefined) return r;
                } catch (err) {
                    log(`${method} 失败（某根）：${err?.message ?? err}`);
                }
            }
            return null;
        },
        notify(method, params) {
            const files = Array.isArray(params?.files) ? params.files : null;
            if (files) {
                const buckets = new Map();
                const orphans = [];
                for (const f of files) {
                    const key = f?.uri ?? f?.oldUri ?? f?.newUri ?? "";
                    let idx = clientIndexFor(key);
                    if (idx < 0 && f?.newUri) idx = clientIndexFor(f.newUri);
                    if (idx >= 0) {
                        const c = state.list[idx];
                        if (!buckets.has(c)) buckets.set(c, []);
                        buckets.get(c).push(f);
                    } else {
                        orphans.push(f);
                    }
                }
                for (const [c, part] of buckets) c.notify(method, { ...params, files: part });
                if (orphans.length) for (const c of state.list) c.notify(method, { ...params, files: orphans });
                return;
            }
            const uri = uriOfParams(params);
            const idx = uri ? clientIndexFor(uri) : -1;
            if (idx >= 0) { state.list[idx].notify(method, params); return; }
            for (const c of state.list) c.notify(method, params);
        },
        on(event, cb) {
            for (const c of state.list) c.on(event, cb);
            return router;
        },
        kill() { for (const c of state.list) { try { c.kill(); } catch { /* ignore */ } } },
        async shutdown(opts) {
            const codes = await Promise.all(state.list.map((c) => c.shutdown(opts).catch(() => -1)));
            return codes.every((x) => x === 0) ? 0 : (codes[0] ?? -1);
        },
    };
    return router;
}

/**
 * @param {object} opts
 * @param {object} opts.vscode       vscode 模块
 * @param {object} opts.client       src/lspclient.js 的 LspClient（已 initialize）
 * @param {object} opts.output       OutputChannel（可空）
 * @param {object[]} [opts.extraDisposables]
 * @returns {{diagnostics: object, disposables: object[]}}
 */
function registerLspFeatures({ vscode, client, output, extraDisposables = [] }) {
    const disposables = [];
    const log = (msg) => { try { output?.appendLine(`[lsp] ${msg}`); } catch { /* ignore */ } };
    const safeRequest = async (method, params, fallback = null) => {
        try { return await client.request(method, params); } catch (err) {
            log(`${method} 失败：${err?.message ?? err}`);
            return fallback;
        }
    };

    /* ---- 诊断集合 ---- */
    const diagnostics = vscode.languages.createDiagnosticCollection("mortise");
    disposables.push(diagnostics);
    if (typeof client.on === "function") {
        client.on("notification", (method, params) => {
            if (method !== "textDocument/publishDiagnostics") return;
            try {
                const convDiag = conv.convertDiagnostics(params);
                if (!convDiag.uri) return;
                const uri = vscode.Uri.parse(convDiag.uri);
                if (!convDiag.diagnostics.length) { diagnostics.delete(uri); return; }
                diagnostics.set(uri, convDiag.diagnostics.map((d) => toDiagnostic(vscode, d)));
            } catch (err) {
                log(`诊断转换失败：${err?.message ?? err}`);
            }
        });
    }

    /* ---- 文本同步与配置转发 ---- */
    const sendDidOpen = (doc) => client.notify("textDocument/didOpen", {
        textDocument: { uri: docUri(doc), languageId: LANGUAGE, version: doc.version ?? 1, text: doc.getText() },
    });
    for (const doc of vscode.workspace.textDocuments ?? []) {
        if (doc.languageId === LANGUAGE) sendDidOpen(doc);
    }
    disposables.push(vscode.workspace.onDidOpenTextDocument((doc) => {
        if (doc.languageId === LANGUAGE) sendDidOpen(doc);
    }));
    disposables.push(vscode.workspace.onDidChangeTextDocument((event) => {
        if (event.document.languageId !== LANGUAGE) return;
        client.notify("textDocument/didChange", {
            textDocument: { uri: docUri(event.document), version: event.document.version ?? 1 },
            contentChanges: [{ text: event.document.getText() }],
        });
    }));
    disposables.push(vscode.workspace.onDidSaveTextDocument((doc) => {
        if (doc.languageId === LANGUAGE) client.notify("textDocument/didSave", { textDocument: { uri: docUri(doc) } });
    }));
    disposables.push(vscode.workspace.onDidCloseTextDocument((doc) => {
        if (doc.languageId === LANGUAGE) client.notify("textDocument/didClose", { textDocument: { uri: docUri(doc) } });
    }));
    /* 文件创建/删除/重命名：转发给服务器让工作区索引与文档链接缓存失效
     * （Mortise 的 import 走 package/namespace，重命名源文件不需要改 import，但索引要重建） */
    const sendFileOp = (method, uris, extra) => {
        if (!Array.isArray(uris) || !uris.length) return;
        client.notify(method, { files: uris.map((u) => ({ uri: String(u), ...(extra ?? {}) })) });
    };
    if (typeof vscode.workspace.onDidCreateFiles === "function") {
        disposables.push(vscode.workspace.onDidCreateFiles((event) => {
            sendFileOp("workspace/didCreateFiles", (event?.files ?? []).map((f) => f?.toString?.() ?? f));
        }));
    }
    if (typeof vscode.workspace.onDidDeleteFiles === "function") {
        disposables.push(vscode.workspace.onDidDeleteFiles((event) => {
            sendFileOp("workspace/didDeleteFiles", (event?.files ?? []).map((f) => f?.toString?.() ?? f));
        }));
    }
    if (typeof vscode.workspace.onDidRenameFiles === "function") {
        disposables.push(vscode.workspace.onDidRenameFiles((event) => {
            const files = (event?.files ?? [])
                .map((pair) => ({ oldUri: String(pair?.oldUri ?? ""), newUri: String(pair?.newUri ?? "") }))
                .filter((pair) => pair.oldUri && pair.newUri);
            if (!files.length) return;
            client.notify("workspace/didRenameFiles", { files });
        }));
    }

    if (typeof vscode.workspace.onDidChangeConfiguration === "function") {
        disposables.push(vscode.workspace.onDidChangeConfiguration((event) => {
            if (!event.affectsConfiguration?.("mortise")) return;
            const cfg = vscode.workspace.getConfiguration("mortise");
            client.notify("workspace/didChangeConfiguration", {
                settings: {
                    mortise: {
                        compilerPath: cfg.get("compiler.path", ""),
                        args: cfg.get("compiler.args", []),
                        stdlibDir: cfg.get("stdlib.path", ""),
                        formatting: {
                            lineWidth: cfg.get("formatting.lineWidth", 0),
                            alignCaseValues: cfg.get("formatting.alignCaseValues", false),
                        },
                        inlayHints: {
                            keywordNames: cfg.get("inlayHints.keywordNames", false),
                            parameterNames: cfg.get("inlayHints.parameterNames", false),
                        },
                    },
                },
            });
        }));
    }

    /* ---- 语言特性 provider ---- */
    disposables.push(vscode.languages.registerHoverProvider(LANGUAGE, {
        async provideHover(doc, position) {
            const result = await safeRequest("textDocument/hover", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position),
            });
            const h = conv.convertHover(result);
            if (!h) return undefined;
            return new vscode.Hover(toMarkdown(vscode, h.markdown), h.range ? toRange(vscode, h.range) : undefined);
        },
    }));

    disposables.push(vscode.languages.registerCompletionItemProvider(LANGUAGE, {
        async provideCompletionItems(doc, position) {
            const result = await safeRequest("textDocument/completion", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position),
                context: { triggerKind: 1 },
            });
            const list = conv.convertCompletion(result);
            return new vscode.CompletionList(list.items.map((item) => toCompletionItem(vscode, item)), list.isIncomplete);
        },
    }, ".", ":", "<"));

    const locationProvider = (method) => ({
        async provideDefinition(doc, position) {
            const result = await safeRequest(method, { textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position) });
            return conv.convertLocations(result).map((l) => toLocation(vscode, l));
        },
    });
    disposables.push(vscode.languages.registerDefinitionProvider(LANGUAGE, locationProvider("textDocument/definition")));
    disposables.push(vscode.languages.registerTypeDefinitionProvider(LANGUAGE, locationProvider("textDocument/typeDefinition")));
    disposables.push(vscode.languages.registerImplementationProvider(LANGUAGE, locationProvider("textDocument/implementation")));

    disposables.push(vscode.languages.registerReferenceProvider(LANGUAGE, {
        async provideReferences(doc, position, context) {
            const result = await safeRequest("textDocument/references", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position),
                context: { includeDeclaration: context?.includeDeclaration !== false },
            });
            return conv.convertLocations(result).map((l) => toLocation(vscode, l));
        },
    }));

    disposables.push(vscode.languages.registerDocumentSymbolProvider(LANGUAGE, {
        async provideDocumentSymbols(doc) {
            const result = await safeRequest("textDocument/documentSymbol", { textDocument: { uri: docUri(doc) } });
            return conv.convertDocumentSymbols(result).map((s) => toDocumentSymbol(vscode, s));
        },
    }));

    disposables.push(vscode.languages.registerDocumentHighlightProvider(LANGUAGE, {
        async provideDocumentHighlights(doc, position) {
            const result = await safeRequest("textDocument/documentHighlight", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position),
            });
            return conv.convertDocumentHighlights(result).map((h) => toDocumentHighlight(vscode, h));
        },
    }));

    disposables.push(vscode.languages.registerSignatureHelpProvider(LANGUAGE, {
        async provideSignatureHelp(doc, position) {
            const result = await safeRequest("textDocument/signatureHelp", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position),
            });
            return toSignatureHelp(vscode, conv.convertSignatureHelp(result));
        },
    }, "(", ","));

    disposables.push(vscode.languages.registerFoldingRangeProvider(LANGUAGE, {
        async provideFoldingRanges(doc) {
            const result = await safeRequest("textDocument/foldingRange", { textDocument: { uri: docUri(doc) } });
            return conv.convertFoldingRanges(result).map((r) => toFoldingRange(vscode, r));
        },
    }));

    disposables.push(vscode.languages.registerSelectionRangeProvider(LANGUAGE, {
        async provideSelectionRanges(doc, positions) {
            const result = await safeRequest("textDocument/selectionRange", {
                textDocument: { uri: docUri(doc) },
                positions: positions.map((p) => toPositionParams(doc, p)),
            });
            const converted = conv.convertSelectionRange(result);
            return converted.map((node) => toSelectionRange(vscode, node)).filter(Boolean);
        },
    }));

    disposables.push(vscode.languages.registerDocumentLinkProvider(LANGUAGE, {
        async provideDocumentLinks(doc) {
            const result = await safeRequest("textDocument/documentLink", { textDocument: { uri: docUri(doc) } });
            return conv.convertDocumentLinks(result).map((l) => toDocumentLink(vscode, l));
        },
    }));

    disposables.push(vscode.languages.registerCodeActionsProvider(LANGUAGE, {
        async provideCodeActions(doc, range, context) {
            const result = await safeRequest("textDocument/codeAction", {
                textDocument: { uri: docUri(doc) },
                range: toRangeParams(vscode, range),
                context: {
                    diagnostics: (context?.diagnostics ?? []).map((d) => ({
                        range: toRangeParams(vscode, d.range),
                        severity: (d.severity ?? 0) + 1,
                        message: d.message,
                        source: d.source,
                        code: d.code,
                    })),
                    only: context?.only ? [String(context.only)] : undefined,
                },
            });
            return conv.convertCodeActions(result).map((a) => {
                const action = new vscode.CodeAction(a.title, toCodeActionKind(vscode, a.kind));
                action.isPreferred = a.isPreferred;
                if (a.edit) action.edit = toWorkspaceEdit(vscode, a.edit);
                if (a.command) action.command = toCommand(vscode, a.command);
                if (a.diagnostics?.length) action.diagnostics = a.diagnostics.map((d) => toDiagnostic(vscode, d));
                return action;
            });
        },
    }, {
        providedCodeActionKinds: [
            vscode.CodeActionKind.QuickFix,
            vscode.CodeActionKind.Refactor,
            vscode.CodeActionKind.Source,
        ].filter(Boolean),
    }));

    const lensRaw = new WeakMap();
    disposables.push(vscode.languages.registerCodeLensProvider(LANGUAGE, {
        async provideCodeLenses(doc) {
            const result = await safeRequest("textDocument/codeLens", { textDocument: { uri: docUri(doc) } });
            const raw = Array.isArray(result) ? result : [];
            return conv.convertCodeLens(raw).map((l, i) => {
                const lens = new vscode.CodeLens(toRange(vscode, l.range), toCommand(vscode, l.command));
                lensRaw.set(lens, raw[i]);
                return lens;
            });
        },
        async resolveCodeLens(lens) {
            const raw = lensRaw.get(lens);
            if (!raw) return lens;
            const resolved = await safeRequest("codeLens/resolve", raw);
            const converted = Array.isArray(resolved) ? resolved[0] : resolved;
            if (!converted) return lens;
            /* codeLens/resolve 返回 CodeLens（command 在其内部）；兼容直接返回 Command 的情况 */
            lens.command = toCommand(vscode, conv.convertCommand(converted.command ?? converted));
            return lens;
        },
    }));

    disposables.push(vscode.languages.registerInlayHintsProvider(LANGUAGE, {
        async provideInlayHints(doc, range) {
            const result = await safeRequest("textDocument/inlayHint", {
                textDocument: { uri: docUri(doc) }, range: toRangeParams(vscode, range),
            });
            return conv.convertInlayHints(result).map((h) => toInlayHint(vscode, h));
        },
    }));

    disposables.push(vscode.languages.registerDocumentFormattingEditProvider(LANGUAGE, {
        async provideDocumentFormattingEdits(doc, options) {
            const result = await safeRequest("textDocument/formatting", {
                textDocument: { uri: docUri(doc) }, options: { tabSize: options.tabSize, insertSpaces: options.insertSpaces },
            });
            return toTextEdits(vscode, conv.convertTextEdits(result));
        },
    }));

    disposables.push(vscode.languages.registerDocumentRangeFormattingEditProvider(LANGUAGE, {
        async provideDocumentRangeFormattingEdits(doc, range, options) {
            const result = await safeRequest("textDocument/rangeFormatting", {
                textDocument: { uri: docUri(doc) }, range: toRangeParams(vscode, range),
                options: { tabSize: options.tabSize, insertSpaces: options.insertSpaces },
            });
            return toTextEdits(vscode, conv.convertTextEdits(result));
        },
    }));

    disposables.push(vscode.languages.registerOnTypeFormattingEditProvider(LANGUAGE, {
        async provideOnTypeFormattingEdits(doc, position, ch, options) {
            const result = await safeRequest("textDocument/onTypeFormatting", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position), ch,
                options: { tabSize: options.tabSize, insertSpaces: options.insertSpaces },
            });
            return toTextEdits(vscode, conv.convertTextEdits(result));
        },
    }, "\n", "}"));

    disposables.push(vscode.languages.registerRenameProvider(LANGUAGE, {
        async prepareRename(doc, position) {
            const result = await safeRequest("textDocument/prepareRename", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position),
            });
            if (!result) return null;
            if (result.range) return toRange(vscode, conv.asRange(result.range));
            return null;
        },
        async provideRenameEdits(doc, position, newName) {
            const result = await safeRequest("textDocument/rename", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position), newName,
            });
            const we = toWorkspaceEdit(vscode, conv.convertWorkspaceEdit(result));
            return we ?? null;
        },
    }));

    disposables.push(vscode.languages.registerWorkspaceSymbolProvider({
        async provideWorkspaceSymbols(query) {
            const result = await safeRequest("workspace/symbol", { query: String(query ?? "") });
            return conv.convertWorkspaceSymbols(result)
                .filter((s) => s.location)
                .map((s) => toSymbolInformation(vscode, s));
        },
    }));

    const thRaw = new WeakMap();
    disposables.push(vscode.languages.registerTypeHierarchyProvider(LANGUAGE, {
        async prepareTypeHierarchy(doc, position) {
            const result = await safeRequest("textDocument/prepareTypeHierarchy", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position),
            });
            const raw = Array.isArray(result) ? result : [];
            return conv.convertHierarchyItems(raw).map((item, i) => {
                const out = toTypeHierarchyItem(vscode, item);
                thRaw.set(out, raw[i]);
                return out;
            });
        },
        async provideTypeHierarchySupertypes(item) {
            const result = await safeRequest("typeHierarchy/supertypes", { item: thRaw.get(item) ?? item });
            return conv.convertHierarchyItems(result).map((i) => toTypeHierarchyItem(vscode, i));
        },
        async provideTypeHierarchySubtypes(item) {
            const result = await safeRequest("typeHierarchy/subtypes", { item: thRaw.get(item) ?? item });
            return conv.convertHierarchyItems(result).map((i) => toTypeHierarchyItem(vscode, i));
        },
    }));

    const chRaw = new WeakMap();
    disposables.push(vscode.languages.registerCallHierarchyProvider(LANGUAGE, {
        async prepareCallHierarchy(doc, position) {
            const result = await safeRequest("textDocument/prepareCallHierarchy", {
                textDocument: { uri: docUri(doc) }, position: toPositionParams(doc, position),
            });
            const raw = Array.isArray(result) ? result : [];
            return conv.convertHierarchyItems(raw).map((item, i) => {
                const out = toCallHierarchyItem(vscode, item);
                chRaw.set(out, raw[i]);
                return out;
            });
        },
        async provideCallHierarchyIncomingCalls(item) {
            const result = await safeRequest("callHierarchy/incomingCalls", { item: chRaw.get(item) ?? item });
            return (Array.isArray(result) ? result : [])
                .map((c) => ({
                    from: conv.convertHierarchyItem(c.from),
                    fromRanges: (c.fromRanges ?? []).map((r) => conv.asRange(r)),
                }))
                .filter((c) => c.from)
                .map((c) => ({
                    from: toCallHierarchyItem(vscode, c.from),
                    fromRanges: c.fromRanges.map((r) => toRange(vscode, r)),
                }));
        },
        async provideCallHierarchyOutgoingCalls(item) {
            const result = await safeRequest("callHierarchy/outgoingCalls", { item: chRaw.get(item) ?? item });
            return (Array.isArray(result) ? result : [])
                .map((c) => ({
                    to: conv.convertHierarchyItem(c.to),
                    fromRanges: (c.fromRanges ?? []).map((r) => conv.asRange(r)),
                }))
                .filter((c) => c.to)
                .map((c) => ({
                    to: toCallHierarchyItem(vscode, c.to),
                    fromRanges: c.fromRanges.map((r) => toRange(vscode, r)),
                }));
        },
    }));

    /* ---- 语义高亮（semanticTokens/full；能力在 initialize 的 legend 里） ---- */
    const semCaps = client.serverCapabilities?.semanticTokensProvider;
    if (semCaps?.legend && typeof vscode.languages.registerDocumentSemanticTokensProvider === "function") {
        const legendData = conv.convertSemanticTokensLegend(semCaps.legend);
        const legend = new vscode.SemanticTokensLegend(legendData.tokenTypes, legendData.tokenModifiers);
        disposables.push(vscode.languages.registerDocumentSemanticTokensProvider(LANGUAGE, {
            async provideDocumentSemanticTokens(doc) {
                const result = await safeRequest("textDocument/semanticTokens/full", { textDocument: { uri: docUri(doc) } });
                const converted = conv.convertSemanticTokens(result);
                return new vscode.SemanticTokens(new Uint32Array(converted.data), converted.resultId);
            },
            async provideDocumentSemanticTokensEdits(doc, previousResultId) {
                if (typeof vscode.SemanticTokensEdits !== "function") {
                    /* 客户端不支持 delta：退回 full（VS Code 会再次请求 full） */
                    return this.provideDocumentSemanticTokens(doc);
                }
                const result = await safeRequest("textDocument/semanticTokens/full/delta", {
                    textDocument: { uri: docUri(doc) }, previousResultId,
                });
                const converted = conv.convertSemanticTokensDelta(result);
                if (converted === null) return null;
                if (Array.isArray(converted.edits)) {
                    return new vscode.SemanticTokensEdits(
                        converted.edits.map((e) => new vscode.SemanticTokensEdit(e.start, e.deleteCount, new Uint32Array(e.data))),
                        converted.resultId,
                    );
                }
                return new vscode.SemanticTokens(new Uint32Array(converted.data ?? []), converted.resultId);
            },
        }, legend));
    }

    disposables.push(...extraDisposables);
    return { diagnostics, disposables };
}

/* 工作区诊断（LSP 3.17 workspace/diagnostic）：
 * VS Code 目前没有对应 API（WorkspaceDiagnosticProvider 尚不可用），扩展里不注册 provider；
 * 这里提供客户端调用 + 结果转换，供诊断面板/命令/自检复用。previousResultIds 传上一次的
 * [{uri, value}] 时服务端对被判定 unchanged 的文件只回 resultId */
async function requestWorkspaceDiagnostics(client, { previousResultIds = [] } = {}) {
    const result = await client.request("workspace/diagnostic", { previousResultIds });
    return conv.convertWorkspaceDiagnostics(result);
}

module.exports = { registerLspFeatures, requestWorkspaceDiagnostics, createClientRouter, LANGUAGE };
