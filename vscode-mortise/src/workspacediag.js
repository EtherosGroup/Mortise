/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 工作区诊断 → VS Code 友好的纯数据（零依赖，不 require vscode）
 *
 * 供扩展的 `mortise.checkWorkspace` 命令把 LSP `workspace/diagnostic` 报告（经
 * lspwiring.requestWorkspaceDiagnostics 转换后的扁平描述）落进一个**只读**诊断集合，
 * 让整工作区诊断出现在「问题」面板里；也便于无 VS Code 环境下单测
 *
 * 输入：{ items: [{ uri, path, version, kind, resultId, diagnostics: [{range, severity, message, source, code}] }] }
 * 输出：{ byUri: [{ uri, diagnostics: [{ line, col, length, severity, message, source, code }] }],
 *        fileCount, diagnosticCount, filesWithDiagnostics }
 *   - line/col 为 0-based（与 vscode.Diagnostic 一致）；length 取消息里第一个符号名，取不到为 1；
 *   - severity 沿用 lspconvert 的 0 起映射（0=Error, 1=Warning, 2=Info, 3=Hint）
 */

function symbolLength(message) {
    const m = /[`'"]([^`'"]+)[`'"]/.exec(String(message ?? ""));
    return m ? Math.max(1, m[1].length) : 1;
}

function toFlatDiagnostic(d) {
    const start = d?.range?.start ?? {};
    const end = d?.range?.end ?? {};
    const line = Math.max(0, Number(start.line) || 0);
    const col = Math.max(0, Number(start.character) || 0);
    const sameLineEnd = Math.max(0, Number(end.line) || 0) === line ? Math.max(0, Number(end.character) || 0) : 0;
    const length = sameLineEnd > col ? sameLineEnd - col : symbolLength(d?.message);
    return {
        line,
        col,
        length,
        severity: Math.min(3, Math.max(0, Number(d?.severity) || 0)),
        message: String(d?.message ?? ""),
        source: d?.source === undefined ? "mortise" : String(d.source),
        code: d?.code === undefined ? undefined : String(d.code),
    };
}

/* 报告 → 每个文件的扁平诊断列表（只保留有诊断的文件；kind=unchanged 视为无诊断） */
function reportToDiagnostics(report) {
    const items = Array.isArray(report?.items) ? report.items : [];
    const byUri = [];
    let diagnosticCount = 0;
    for (const item of items) {
        if (!item || typeof item.uri !== "string" || item.kind === "unchanged") continue;
        const list = (Array.isArray(item.diagnostics) ? item.diagnostics : []).map(toFlatDiagnostic);
        if (!list.length) continue;
        diagnosticCount += list.length;
        byUri.push({ uri: item.uri, diagnostics: list });
    }
    return { byUri, fileCount: items.length, diagnosticCount, filesWithDiagnostics: byUri.length };
}

/* 单文件增量：在既有条目列表里替换/插入/删除某个 uri 的条目（返回新数组，不改入参）
 * entries 形如 [{uri, diagnostics}]；diagnostics 为空 → 删除该 uri 条目 */
function upsertEntry(entries, uri, diagnostics) {
    const list = Array.isArray(entries) ? entries : [];
    const rest = list.filter((e) => e && e.uri !== uri);
    if (!Array.isArray(diagnostics) || diagnostics.length === 0) return rest;
    const index = list.findIndex((e) => e && e.uri === uri);
    const entry = { uri, diagnostics };
    if (index < 0) return [...rest, entry];
    /* 保持原有顺序：在原位置替换 */
    const out = list.slice();
    out[index] = entry;
    return out;
}

/* 一行摘要（写输出通道 / 弹提示用）；limit 用于提示文件数上限被截断 */
function summarize(report, { truncated = false } = {}) {
    const s = reportToDiagnostics(report);
    const suffix = truncated ? `，已截断（前 ${s.fileCount} 个文件）` : "";
    return `工作区 ${s.fileCount} 个文件、${s.diagnosticCount} 条诊断（${s.filesWithDiagnostics} 个文件有诊断${suffix}）`;
}

module.exports = { reportToDiagnostics, summarize, symbolLength, toFlatDiagnostic, upsertEntry };
