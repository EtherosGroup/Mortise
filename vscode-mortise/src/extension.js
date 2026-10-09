/*
 * Mortise 扩展入口：高亮之外的三件事
 *
 * 1 诊断：简单语法规则（跳转之后的不可达语句、括号不平衡）
 * 2 悬停 / 补全：关键字的中文名 + codicon 图标 + 一句话语义 + 规范出处
 * 3 行内提示（可选，默认关）：在每个关键字后就地显示中文名
 *
 * 纯逻辑放在 keywords.js / lint.js，这里只做 vscode 接线，便于 tools/check-extension.mjs 单测
 */

const { KEYWORDS, keywordOf } = require("./keywords");
const { lintText, blankOutLiterals } = require("./lint");

const LANGUAGE = "mortise";
const CONFIG = "mortise";

const KIND = {
    module: "Module", class: "Class", interface: "Interface", method: "Method",
    enum: "Enum", operator: "Operator", constructor: "Constructor", modifier: "Keyword",
    keyword: "Keyword", type: "Struct", constant: "Constant", variable: "Variable",
};

/* 光标处的关键字（标识符为界） */
function keywordAt(documentText, offset) {
    let start = offset, end = offset;
    const isWord = (c) => c !== undefined && /[A-Za-z0-9_]/.test(c);
    while (start > 0 && isWord(documentText[start - 1])) start--;
    while (end < documentText.length && isWord(documentText[end])) end++;
    const word = documentText.slice(start, end);
    const kw = keywordOf(word);
    return kw ? { kw, start, end } : null;
}

/* 一行里出现的所有关键字（注释/字符串已屏蔽） */
function keywordsInLine(rawLine) {
    const blanked = blankOutLiterals(rawLine);
    const out = [];
    for (const m of blanked.matchAll(/[A-Za-z_][A-Za-z0-9_]*/g)) {
        const kw = keywordOf(m[0]);
        if (kw) out.push({ kw, index: m.index });
    }
    return out;
}

function hoverMarkdown(kw) {
    return {
        value: [
            `$(${kw.icon}) **\`${kw.id}\`** —— ${kw.name}`,
            "",
            kw.doc,
            "",
            `规范 ${kw.spec}　·　[语言文档](https://example.invalid)`,
        ].join("\n"),
        supportThemeIcons: true,
    };
}

function activate(context) {
    const vscode = require("vscode");
    const config = () => vscode.workspace.getConfiguration(CONFIG);

    /* ---- 诊断 ---- */
    const collection = vscode.languages.createDiagnosticCollection(LANGUAGE);
    context.subscriptions.push(collection);

    const refresh = (doc) => {
        if (doc.languageId !== LANGUAGE) return;
        const enabled = config().get("diagnostics.enabled", true);
        const severity = config().get("diagnostics.severity", "warning");
        if (!enabled || severity === "off") { collection.delete(doc.uri); return; }
        const sev = severity === "error" ? vscode.DiagnosticSeverity.Error : vscode.DiagnosticSeverity.Warning;
        const items = lintText(doc.getText()).map((d) => {
            const r = new vscode.Range(d.line - 1, d.col - 1, d.line - 1, d.col);
            const diag = new vscode.Diagnostic(r, d.message, sev);
            diag.code = d.code;
            diag.source = "mortise";
            return diag;
        });
        collection.set(doc.uri, items);
    };

    vscode.workspace.textDocuments.forEach(refresh);
    context.subscriptions.push(
        vscode.workspace.onDidOpenTextDocument(refresh),
        vscode.workspace.onDidChangeTextDocument((e) => refresh(e.document)),
        vscode.workspace.onDidCloseTextDocument((d) => collection.delete(d.uri)),
        vscode.workspace.onDidChangeConfiguration((e) => {
            if (e.affectsConfiguration(CONFIG)) vscode.workspace.textDocuments.forEach(refresh);
        }),
    );

    /* ---- 悬停 ---- */
    context.subscriptions.push(vscode.languages.registerHoverProvider(LANGUAGE, {
        provideHover(doc, position) {
            const hit = keywordAt(doc.getText(), doc.offsetAt(position));
            if (!hit) return null;
            const md = new vscode.MarkdownString(hoverMarkdown(hit.kw).value);
            md.supportThemeIcons = true;
            md.isTrusted = false;
            return new vscode.Hover(md, new vscode.Range(
                doc.positionAt(hit.start), doc.positionAt(hit.end)));
        },
    }));

    /* ---- 补全 ---- */
    context.subscriptions.push(vscode.languages.registerCompletionItemProvider(LANGUAGE, {
        provideCompletionItems() {
            return KEYWORDS.map((kw) => {
                const item = new vscode.CompletionItem(kw.id, vscode.CompletionItemKind[KIND[kw.kind] ?? "Keyword"]);
                item.detail = `${kw.name}　·　规范 ${kw.spec}`;
                item.documentation = new vscode.MarkdownString(`$(${kw.icon}) ${kw.doc}`);
                item.documentation.supportThemeIcons = true;
                item.sortText = `1${kw.id}`;
                return item;
            });
        },
    }));

    /* ---- 行内提示：关键字中文名（默认关） ---- */
    context.subscriptions.push(vscode.languages.registerInlayHintsProvider(LANGUAGE, {
        provideInlayHints(doc, range) {
            if (!config().get("inlayHints.keywordNames", false)) return [];
            const hints = [];
            for (let line = range.start.line; line <= range.end.line && line < doc.lineCount; line++) {
                for (const { kw, index } of keywordsInLine(doc.lineAt(line).text)) {
                    hints.push({
                        position: new vscode.Position(line, index + kw.id.length),
                        label: ` ${kw.name}`,
                        kind: vscode.InlayHintKind.Type,
                        paddingLeft: true,
                    });
                }
            }
            return hints;
        },
    }));
}

function deactivate() { /* 无持久资源 */ }

module.exports = { activate, deactivate, keywordAt, keywordsInLine, hoverMarkdown, KEYWORDS, lintText };
