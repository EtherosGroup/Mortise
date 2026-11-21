/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LSP 响应 → 扁平 JS 描述对象（纯函数，零依赖，不 require vscode）
 *
 * 供 src/lspwiring.js 把描述对象构造成 VS Code 类型；单独拆出来是为了在
 * tools/check-lspconvert.mjs 里无 VS Code 环境单测数值映射与结构化结果
 *
 * 数值映射LSP 的 SymbolKind / CompletionItemKind / DiagnosticSeverity /
 * DocumentHighlightKind 都是 **1 起**，VS Code 的同名枚举是 **0 起**，统一减 1
 */

const clamp0 = (n) => (Number.isFinite(n) ? Math.max(0, Math.trunc(n)) : 0);

function mapSymbolKind(n) { return clamp0((Number(n) || 1) - 1); }
function mapCompletionKind(n) { return clamp0((Number(n) || 1) - 1); }
function mapSeverity(n) { return Math.min(3, clamp0(Number(n) ? Number(n) - 1 : 0)); }
function mapHighlightKind(n) { return clamp0((Number(n) || 1) - 1); }
function mapInlayHintKind(n) { return Number(n) === 2 ? 2 : 1; }   /* LSP 1=Type,2=Parameter；VS Code 同值 */

function asPosition(p) {
    return { line: clamp0(p?.line), character: clamp0(p?.character) };
}

function asRange(r) {
    return { start: asPosition(r?.start), end: asPosition(r?.end) };
}

/* file:// URI ↔ 路径（只处理普通 file URI；百分号解码失败时原样返回） */
function uriToPath(uri) {
    const s = String(uri ?? "");
    if (!s.startsWith("file://")) return s;
    let p = s.slice("file://".length);
    if (/^\/[A-Za-z]:\//.test(p)) p = p.slice(1);   /* file:///C:/x → C:/x */
    try { return decodeURIComponent(p); } catch { return p; }
}

function pathToUri(path) {
    const p = String(path ?? "").replace(/\\/g, "/");
    if (/^[A-Za-z]:\//.test(p)) return `file:///${p}`;
    return `file://${p.startsWith("/") ? "" : "/"}${p}`;
}

/* LSP MarkupContent / MarkedString / MarkedString[] → markdown 字符串 */
function markdownOf(contents) {
    if (contents === null || contents === undefined) return "";
    if (typeof contents === "string") return contents;
    if (Array.isArray(contents)) {
        return contents.map((c) => markdownOf(c)).filter(Boolean).join("\n\n");
    }
    if (typeof contents === "object") {
        /* MarkedString 的 `{ language, value }` 先于 MarkupContent 的 `{ kind, value }` 判断 */
        if (typeof contents.language === "string") return `\`\`\`${contents.language}\n${contents.value ?? ""}\n\`\`\``;
        if (typeof contents.value === "string") return contents.value;
    }
    return "";
}

function convertDiagnostics(params) {
    const uri = String(params?.uri ?? "");
    const list = Array.isArray(params?.diagnostics) ? params.diagnostics : [];
    return {
        uri,
        path: uriToPath(uri),
        version: params?.version ?? null,
        diagnostics: list.map((d) => ({
            range: asRange(d?.range),
            severity: mapSeverity(d?.severity),
            message: String(d?.message ?? ""),
            source: d?.source ? String(d.source) : "mortise",
            code: d?.code === undefined ? undefined : String(d.code),
            relatedInformation: Array.isArray(d?.relatedInformation)
                ? d.relatedInformation.map((r) => ({
                    message: String(r?.message ?? ""),
                    location: r?.location ? { uri: String(r.location.uri ?? ""), range: asRange(r.location.range) } : null,
                }))
                : undefined,
        })),
    };
}

/* workspace/diagnostic 响应 → 扁平描述：{items: [{uri, path, version, kind, resultId, diagnostics}]} */
function convertWorkspaceDiagnostics(result) {
    const items = Array.isArray(result?.items) ? result.items : [];
    return {
        items: items
            .filter((it) => it && typeof it.uri === "string")
            .map((it) => ({
                uri: String(it.uri),
                path: uriToPath(String(it.uri)),
                version: it.version === undefined ? null : it.version,
                kind: it.kind === "unchanged" ? "unchanged" : "full",
                resultId: it.resultId === undefined ? undefined : String(it.resultId),
                diagnostics: Array.isArray(it.items)
                    ? it.items.map((d) => ({
                        range: asRange(d?.range),
                        severity: mapSeverity(d?.severity),
                        message: String(d?.message ?? ""),
                        source: d?.source ? String(d.source) : "mortise",
                        code: d?.code === undefined ? undefined : String(d.code),
                    }))
                    : [],
            })),
    };
}

function convertHover(hover) {
    if (!hover || hover.contents === null || hover.contents === undefined) return null;
    const text = markdownOf(hover.contents);
    if (!text) return null;
    return { markdown: text, range: hover.range ? asRange(hover.range) : null };
}

function completionDocumentation(doc) {
    const md = markdownOf(doc);
    return md || "";
}

function convertCompletionItem(item) {
    if (!item || typeof item.label !== "string") return null;
    const out = {
        label: item.label,
        kind: mapCompletionKind(item.kind),
        detail: item.detail === undefined ? "" : String(item.detail),
        documentation: completionDocumentation(item.documentation),
        sortText: item.sortText === undefined ? "" : String(item.sortText),
        filterText: item.filterText === undefined ? "" : String(item.filterText),
        insertText: item.insertText === undefined ? "" : String(item.insertText),
        insertTextFormat: item.insertTextFormat === 2 ? 2 : 1,   /* 2 = Snippet */
        textEdit: item.textEdit ? { range: asRange(item.textEdit.range), newText: String(item.textEdit.newText ?? "") } : null,
    };
    return out;
}

function convertCompletion(result) {
    if (!result) return { isIncomplete: false, items: [] };
    const rawItems = Array.isArray(result) ? result : (Array.isArray(result.items) ? result.items : []);
    return {
        isIncomplete: result?.isIncomplete === true,
        items: rawItems.map(convertCompletionItem).filter(Boolean),
    };
}

function convertLocation(loc) {
    if (!loc || !loc.uri) return null;
    return { uri: String(loc.uri), range: asRange(loc.range ?? loc.targetRange) };
}

function convertLocations(result) {
    if (result === null || result === undefined) return [];
    const arr = Array.isArray(result) ? result : [result];
    return arr.map(convertLocation).filter(Boolean);
}

function convertDocumentSymbols(result) {
    if (!Array.isArray(result)) return [];
    const conv = (s) => ({
        name: String(s?.name ?? ""),
        detail: s?.detail === undefined ? "" : String(s.detail),
        kind: mapSymbolKind(s?.kind),
        range: asRange(s?.range ?? s?.location?.range),
        selectionRange: asRange(s?.selectionRange ?? s?.range ?? s?.location?.range),
        children: Array.isArray(s?.children) ? s.children.map(conv).filter((x) => x.name) : [],
    });
    return result.map(conv).filter((s) => s.name);
}

function convertFoldingRanges(result) {
    if (!Array.isArray(result)) return [];
    return result
        .filter((r) => Number.isInteger(r?.startLine))
        .map((r) => ({
            startLine: clamp0(r.startLine),
            endLine: Number.isInteger(r.endLine) ? Math.max(clamp0(r.startLine), clamp0(r.endLine)) : clamp0(r.startLine),
            kind: r.kind === "comment" || r.kind === "imports" ? r.kind : "region",
        }))
        .filter((r) => r.endLine > r.startLine);
}

function convertSelectionRange(result) {
    if (!Array.isArray(result)) return [];
    const conv = (node) => (node && node.range
        ? { range: asRange(node.range), parent: node.parent ? conv(node.parent) : null }
        : null);
    return result.map(conv).filter(Boolean);
}

function convertTextEdits(edits) {
    if (!Array.isArray(edits)) return [];
    return edits
        .filter((e) => e && e.range)
        .map((e) => ({ range: asRange(e.range), newText: String(e.newText ?? "") }));
}

/* WorkspaceEdit：changes 与 documentChanges 都转成 {uri: [edits]} 列表；资源操作（create/rename/delete）忽略 */
function convertWorkspaceEdit(edit) {
    const changes = [];
    if (!edit) return { changes };
    if (edit.changes && typeof edit.changes === "object") {
        for (const [uri, edits] of Object.entries(edit.changes)) {
            const list = convertTextEdits(edits);
            if (list.length) changes.push({ uri: String(uri), edits: list });
        }
    }
    if (Array.isArray(edit.documentChanges)) {
        for (const change of edit.documentChanges) {
            if (!change || typeof change.uri !== "string" || !Array.isArray(change.edits)) continue;
            const list = convertTextEdits(change.edits);
            if (list.length) changes.push({ uri: change.uri, edits: list });
        }
    }
    return { changes };
}

function convertCommand(command) {
    if (!command || typeof command.command !== "string") return null;
    return {
        title: String(command.title ?? command.command),
        command: command.command,
        arguments: Array.isArray(command.arguments) ? command.arguments : [],
    };
}

function convertCodeActions(result) {
    if (!Array.isArray(result)) return [];
    return result
        .filter((a) => a && typeof a.title === "string" && a.title.trim() !== "")
        .map((a) => ({
            title: a.title,
            kind: a.kind === undefined ? "" : String(a.kind),
            isPreferred: a.isPreferred === true,
            edit: a.edit ? convertWorkspaceEdit(a.edit) : null,
            command: convertCommand(a.command),
            diagnostics: Array.isArray(a.diagnostics)
                ? a.diagnostics.map((d) => ({ range: asRange(d?.range), severity: mapSeverity(d?.severity), message: String(d?.message ?? ""), source: d?.source ? String(d.source) : "mortise" }))
                : [],
        }));
}

function convertCodeLens(result) {
    if (!Array.isArray(result)) return [];
    return result
        .filter((l) => l && l.range)
        .map((l) => ({
            range: asRange(l.range),
            command: convertCommand(l.command),
            data: l.data,
        }));
}

function convertDocumentHighlights(result) {
    if (!Array.isArray(result)) return [];
    return result
        .filter((h) => h && h.range)
        .map((h) => ({ range: asRange(h.range), kind: mapHighlightKind(h.kind) }));
}

function convertSignatureHelp(result) {
    if (!result || !Array.isArray(result.signatures)) return null;
    const signatures = result.signatures.map((s) => ({
        label: String(s?.label ?? ""),
        documentation: completionDocumentation(s?.documentation),
        activeParameter: Number.isInteger(s?.activeParameter) ? s.activeParameter : 0,
        parameters: Array.isArray(s?.parameters)
            ? s.parameters.map((p) => ({
                label: typeof p?.label === "string"
                    ? p.label
                    : (Array.isArray(p?.label) ? String(s.label).slice(p.label[0], p.label[1]) : ""),
                documentation: completionDocumentation(p?.documentation),
            }))
            : [],
    }));
    if (!signatures.length) return null;
    return {
        signatures,
        activeSignature: Number.isInteger(result.activeSignature) ? result.activeSignature : 0,
        activeParameter: Number.isInteger(result.activeParameter) ? result.activeParameter : 0,
    };
}

function convertDocumentLinks(result) {
    if (!Array.isArray(result)) return [];
    return result
        .filter((l) => l && l.range && l.target)
        .map((l) => ({ range: asRange(l.range), target: String(l.target), tooltip: l.tooltip === undefined ? "" : String(l.tooltip) }));
}

function convertInlayHints(result) {
    if (!Array.isArray(result)) return [];
    return result
        .filter((h) => h && h.position)
        .map((h) => {
            const parts = Array.isArray(h.label)
                ? h.label.map((p) => ({ value: String(p?.value ?? ""), location: p?.location ? { uri: String(p.location.uri ?? ""), range: asRange(p.location.range) } : null }))
                : [{ value: String(h.label ?? ""), location: null }];
            return {
                position: asPosition(h.position),
                parts,
                label: parts.map((p) => p.value).join(""),
                kind: mapInlayHintKind(h.kind),
                paddingLeft: h.paddingLeft === true,
                paddingRight: h.paddingRight === true,
                tooltip: markdownOf(h.tooltip),
            };
        });
}

function convertWorkspaceSymbols(result) {
    const arr = Array.isArray(result) ? result : (Array.isArray(result?.symbols) ? result.symbols : []);
    return arr
        .filter((s) => s && typeof s.name === "string")
        .map((s) => ({
            name: s.name,
            kind: mapSymbolKind(s.kind),
            containerName: s.containerName === undefined ? "" : String(s.containerName),
            location: s.location ? convertLocation(s.location) : null,
        }));
}

/* SemanticTokens：data 是相对编码的 u32 序列（deltaLine/deltaStart/length/type/modifiers×5），
 * 原样保留为普通数组；legend 单独透传（由 lspwiring 构造 SemanticTokensLegend） */
function convertSemanticTokens(result) {
    const data = Array.isArray(result?.data) ? result.data : [];
    return { data: data.map((n) => (Number.isFinite(n) ? Math.max(0, Math.trunc(n)) : 0)) };
}

/* semanticTokens/full/delta 响应 → 描述对象：
 *   null                         → null（无变化）
 *   { resultId, data }           → 完整数据（服务端在缓存失效时按规范回退）
 *   { resultId, edits: [...] }   → 增量 */
function convertSemanticTokensDelta(result) {
    if (result === null || result === undefined) return null;
    if (Array.isArray(result.edits)) {
        return {
            resultId: result.resultId === undefined ? undefined : String(result.resultId),
            edits: result.edits.map((e) => ({
                start: Math.max(0, Math.trunc(Number(e?.start) || 0)),
                deleteCount: Math.max(0, Math.trunc(Number(e?.deleteCount) || 0)),
                data: (Array.isArray(e?.data) ? e.data : []).map((n) => (Number.isFinite(n) ? Math.max(0, Math.trunc(n)) : 0)),
            })),
        };
    }
    return {
        resultId: result.resultId === undefined ? undefined : String(result.resultId),
        data: convertSemanticTokens(result).data,
    };
}

function convertSemanticTokensLegend(legend) {
    const tokenTypes = Array.isArray(legend?.tokenTypes) ? legend.tokenTypes.map(String) : [];
    const tokenModifiers = Array.isArray(legend?.tokenModifiers) ? legend.tokenModifiers.map(String) : [];
    return { tokenTypes, tokenModifiers };
}

function convertHierarchyItem(item) {
    if (!item || !item.uri) return null;
    return {
        name: String(item.name ?? ""),
        detail: item.detail === undefined ? "" : String(item.detail),
        kind: mapSymbolKind(item.kind),
        uri: String(item.uri),
        range: asRange(item.range),
        selectionRange: asRange(item.selectionRange ?? item.range),
        data: item.data,
    };
}

function convertHierarchyItems(result) {
    if (!Array.isArray(result)) return [];
    return result.map(convertHierarchyItem).filter(Boolean);
}

module.exports = {
    mapSymbolKind,
    mapCompletionKind,
    mapSeverity,
    mapHighlightKind,
    mapInlayHintKind,
    asPosition,
    asRange,
    uriToPath,
    pathToUri,
    markdownOf,
    convertDiagnostics,
    convertWorkspaceDiagnostics,
    convertHover,
    convertCompletion,
    convertCompletionItem,
    convertLocations,
    convertDocumentSymbols,
    convertFoldingRanges,
    convertSelectionRange,
    convertTextEdits,
    convertWorkspaceEdit,
    convertCommand,
    convertCodeActions,
    convertCodeLens,
    convertDocumentHighlights,
    convertSignatureHelp,
    convertDocumentLinks,
    convertInlayHints,
    convertWorkspaceSymbols,
    convertHierarchyItem,
    convertHierarchyItems,
    convertSemanticTokens,
    convertSemanticTokensDelta,
    convertSemanticTokensLegend,
};
