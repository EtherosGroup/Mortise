#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LSP → 扁平描述转换自检（纯函数，不需要 VS Code / 编译器）
 *
 * 覆盖：数值映射（1 起 → 0 起）、URI↔路径、markdown 归一、诊断、hover、补全、
 * 位置、文档符号、折叠/选择范围、TextEdit/WorkspaceEdit、CodeAction、CodeLens、
 * DocumentHighlight、SignatureHelp、DocumentLink、InlayHint、WorkspaceSymbol、层级项
 *
 * 用法：cd vscode-mortise && node tools/check-lspconvert.mjs
 */
import { createRequire } from "node:module";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);
const c = require(resolve(root, "src", "lspconvert.js"));

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);
const sectionDone = (before, message) => { if (problems.length === before) notes.push(message); };
const pos = (line, character) => ({ line, character });
const range = (l1, c1, l2, c2) => ({ start: pos(l1, c1), end: pos(l2, c2) });

let before = problems.length;
{
    if (c.mapSeverity(1) !== 0 || c.mapSeverity(2) !== 1 || c.mapSeverity(4) !== 3) fail("mapSeverity 1 起 → 0 起不对");
    if (c.mapSymbolKind(5) !== 4 || c.mapSymbolKind(12) !== 11) fail("mapSymbolKind 不对");
    if (c.mapCompletionKind(3) !== 2 || c.mapCompletionKind(7) !== 6) fail("mapCompletionKind 不对");
    if (c.mapHighlightKind(3) !== 2) fail("mapHighlightKind 不对");
    if (c.mapInlayHintKind(1) !== 1 || c.mapInlayHintKind(2) !== 2) fail("mapInlayHintKind 不对");
}
sectionDone(before, "数值映射 OK（LSP 1 起 → VS Code 0 起；inlay 同值）");

before = problems.length;
{
    if (c.uriToPath("file:///tmp/a%20b.mortise") !== "/tmp/a b.mortise") fail("uriToPath POSIX 不对");
    if (c.uriToPath("file:///C:/x/y.mortise") !== "C:/x/y.mortise") fail("uriToPath Windows 不对");
    if (!c.pathToUri("/tmp/a b.mortise").startsWith("file:///tmp/")) fail("pathToUri POSIX 不对");
    if (c.pathToUri("C:/x/y.mortise") !== "file:///C:/x/y.mortise") fail("pathToUri Windows 不对");
    if (c.markdownOf({ kind: "markdown", value: "**x**" }) !== "**x**") fail("markdownOf MarkupContent 不对");
    if (c.markdownOf(["a", { value: "b" }, { language: "mortise", value: "s32 x;" }]) !== "a\n\nb\n\n```mortise\ns32 x;\n```")
        fail("markdownOf MarkedString[] 不对");
}
sectionDone(before, "URI ↔ 路径与 markdown 归一 OK");

before = problems.length;
{
    const conv = c.convertDiagnostics({
        uri: "file:///tmp/bad.mortise", version: 3,
        diagnostics: [{
            range: range(1, 2, 1, 8), severity: 1, message: "undefined identifier 'x'", code: 42,
            relatedInformation: [{ message: "declared here", location: { uri: "file:///tmp/a.mortise", range: range(0, 0, 0, 1) } }],
        }],
    });
    if (conv.path !== "/tmp/bad.mortise" || conv.version !== 3) fail("convertDiagnostics 头部不对");
    const d = conv.diagnostics[0];
    if (d.severity !== 0 || d.code !== "42" || d.source !== "mortise") fail(`诊断字段不对：${JSON.stringify(d)}`);
    if (!eq(d.range, range(1, 2, 1, 8))) fail("诊断 range 不对");
    if (d.relatedInformation?.[0]?.message !== "declared here") fail("诊断 relatedInformation 不对");
    if (c.convertDiagnostics(null).diagnostics.length !== 0) fail("空诊断参数应返回空数组");
    const wsDiag = c.convertWorkspaceDiagnostics({
        items: [
            { kind: "full", uri: "file:///tmp/a.mortise", version: 3, resultId: "r1",
              items: [{ range: range(1, 0, 1, 4), severity: 1, message: "undefined identifier 'x'" }] },
            { kind: "unchanged", uri: "file:///tmp/b.mortise", version: 1, resultId: "r2" },
            { kind: "full" },
        ],
    });
    if (wsDiag.items.length !== 2) fail(`workspace 诊断应过滤无 uri 项，实得 ${wsDiag.items.length}`);
    if (wsDiag.items[0].path !== "/tmp/a.mortise" || wsDiag.items[0].kind !== "full") fail("workspace full 报告转换不对");
    if (wsDiag.items[0].diagnostics[0].severity !== 0) fail("workspace 诊断 severity 未映射");
    if (wsDiag.items[1].kind !== "unchanged" || wsDiag.items[1].diagnostics.length !== 0) fail("workspace unchanged 转换不对");
    if (c.convertWorkspaceDiagnostics(null).items.length !== 0) fail("空 workspace 报告应为空数组");
}
sectionDone(before, "convertDiagnostics OK（range/severity/code/relatedInformation）");

before = problems.length;
{
    if (c.convertHover(null) !== null) fail("hover null 应返回 null");
    if (c.convertHover({ contents: { kind: "markdown", value: "" } }) !== null) fail("空 hover 应返回 null");
    const h = c.convertHover({ contents: { kind: "markdown", value: "**x**" }, range: range(0, 1, 0, 3) });
    if (h.markdown !== "**x**" || !eq(h.range, range(0, 1, 0, 3))) fail(`convertHover 不对：${JSON.stringify(h)}`);

    const arr = c.convertCompletion([{ label: "add", kind: 3, detail: "s32 add(s32,s32)" }]);
    if (arr.items.length !== 1 || arr.items[0].kind !== 2 || arr.items[0].detail !== "s32 add(s32,s32)") fail("补全数组形态不对");
    const list = c.convertCompletion({
        isIncomplete: true,
        items: [{
            label: "main", kind: 3, documentation: { kind: "markdown", value: "入口" },
            textEdit: { range: range(0, 0, 0, 0), newText: "main" }, insertTextFormat: 2,
        }],
    });
    if (!list.isIncomplete || list.items[0].documentation !== "入口") fail("补全 list 形态不对");
    if (!list.items[0].textEdit || list.items[0].insertTextFormat !== 2) fail("补全 textEdit/insertTextFormat 不对");
    const noLabel = c.convertCompletion([{ kind: 3 }, null]);
    if (noLabel.items.length !== 0) fail("缺 label 的补全项应被丢弃");

    const locs = c.convertLocations([{ uri: "file:///tmp/a.mortise", range: range(0, 0, 0, 1) }, null]);
    if (locs.length !== 1 || locs[0].uri !== "file:///tmp/a.mortise") fail("convertLocations 不对");
    if (c.convertLocations(null).length !== 0) fail("convertLocations(null) 应为空");
}
sectionDone(before, "hover / 补全 / 位置转换 OK");

before = problems.length;
{
    const syms = c.convertDocumentSymbols([{
        name: "C", detail: "class C", kind: 5, range: range(1, 0, 5, 0), selectionRange: range(1, 6, 1, 7),
        children: [{ name: "m", kind: 6, range: range(2, 0, 2, 10) }, { name: "" }],
    }, null]);
    if (syms.length !== 1 || syms[0].kind !== 4 || syms[0].detail !== "class C") fail(`文档符号头部不对：${JSON.stringify(syms)}`);
    if (syms[0].children.length !== 1 || syms[0].children[0].kind !== 5) fail("文档符号子项/kind 不对");
    if (!eq(syms[0].selectionRange, range(1, 6, 1, 7))) fail("文档符号 selectionRange 不对");

    const folds = c.convertFoldingRanges([
        { startLine: 1, endLine: 3, kind: "comment" }, { startLine: 2, endLine: 2 }, { startLine: 4, endLine: 5 },
    ]);
    if (folds.length !== 2 || folds[0].kind !== "comment" || folds[1].kind !== "region") fail(`折叠范围不对：${JSON.stringify(folds)}`);

    const sel = c.convertSelectionRange([{ range: range(0, 0, 0, 1), parent: { range: range(0, 0, 5, 0) } }]);
    if (!sel[0]?.parent || sel[0].parent.range.end.line !== 5) fail("选择范围嵌套不对");

    const edits = c.convertTextEdits([{ range: range(0, 0, 0, 3), newText: "s32" }, { newText: "bad" }]);
    if (edits.length !== 1 || edits[0].newText !== "s32") fail("convertTextEdits 不对");

    const we = c.convertWorkspaceEdit({
        changes: { "file:///tmp/a.mortise": [{ range: range(0, 0, 0, 1), newText: "b" }] },
        documentChanges: [{ uri: "file:///tmp/c.mortise", edits: [{ range: range(1, 1, 1, 2), newText: "c" }] }],
    });
    if (we.changes.length !== 2) fail(`WorkspaceEdit changes 合并不对：${JSON.stringify(we)}`);
}
sectionDone(before, "文档符号 / 折叠 / 选择范围 / 编辑转换 OK");

before = problems.length;
{
    const actions = c.convertCodeActions([{
        title: "删除未使用 import", kind: "quickfix", isPreferred: true,
        edit: { changes: { "file:///tmp/a.mortise": [{ range: range(0, 0, 0, 5), newText: "" }] } },
        diagnostics: [{ range: range(0, 0, 0, 5), severity: 2, message: "unused import" }],
    }, { title: "" }]);
    if (actions.length !== 1 || !actions[0].isPreferred || actions[0].kind !== "quickfix") fail("CodeAction 头部不对");
    if (!actions[0].edit || actions[0].edit.changes.length !== 1) fail("CodeAction edit 不对");
    if (actions[0].diagnostics[0].severity !== 1) fail("CodeAction diagnostics severity 不对");

    const lens = c.convertCodeLens([{ range: range(0, 0, 0, 5), command: { title: "3 处引用", command: "mortise.showReferences", arguments: [1] } }, null]);
    if (lens.length !== 1 || lens[0].command.command !== "mortise.showReferences") fail("CodeLens 不对");

    const hl = c.convertDocumentHighlights([{ range: range(1, 1, 1, 2), kind: 3 }]);
    if (hl[0].kind !== 2) fail("DocumentHighlight kind 不对");

    const sh = c.convertSignatureHelp({
        signatures: [{
            label: "add(s32 a, s32 b)", documentation: "加法", parameters: [
                { label: [4, 8] }, { label: "s32 b", documentation: { kind: "markdown", value: "右操作数" } },
            ],
        }],
        activeSignature: 0, activeParameter: 1,
    });
    if (sh.signatures[0].parameters[0].label !== "s32 " || sh.signatures[0].parameters[1].documentation !== "右操作数") fail("SignatureHelp 参数不对");
    if (sh.activeParameter !== 1) fail("SignatureHelp activeParameter 不对");

    const links = c.convertDocumentLinks([{ range: range(0, 0, 0, 9), target: "file:///tmp/x.mortise" }, { range: range(0, 0, 0, 1) }]);
    if (links.length !== 1 || !links[0].target.startsWith("file://")) fail("DocumentLink 不对");

    const hints = c.convertInlayHints([
        { position: pos(1, 4), label: " 长度", kind: 1, paddingLeft: true, tooltip: { kind: "markdown", value: "中文名" } },
        { position: pos(2, 0), label: [{ value: "a", location: { uri: "file:///tmp/a.mortise", range: range(0, 0, 0, 1) } }, { value: ": " }], kind: 2 },
    ]);
    if (hints.length !== 2 || hints[0].label !== " 长度" || !hints[0].paddingLeft || hints[0].tooltip !== "中文名") fail("InlayHint 首项不对");
    if (hints[1].kind !== 2 || hints[1].parts.length !== 2 || hints[1].label !== "a: ") fail("InlayHint 分段不对");

    const ws = c.convertWorkspaceSymbols({ symbols: [{ name: "add", kind: 12, containerName: "app", location: { uri: "file:///tmp/a.mortise", range: range(0, 0, 0, 3) } }] });
    if (ws.length !== 1 || ws[0].kind !== 11 || ws[0].containerName !== "app") fail("WorkspaceSymbol 不对");

    const items = c.convertHierarchyItems([{ name: "C", kind: 5, uri: "file:///tmp/a.mortise", range: range(0, 0, 2, 0), selectionRange: range(0, 6, 0, 7), data: { x: 1 } }]);
    if (items.length !== 1 || items[0].kind !== 4 || items[0].data.x !== 1) fail("层级项转换不对");

    /* 语义高亮：data 原样（相对编码 u32），legend 透传 */
    const sem = c.convertSemanticTokens({ data: [0, 0, 5, 1, 0, 1, 2, 3, 0, 0, -1, 2] });
    if (sem.data.join(",") !== "0,0,5,1,0,1,2,3,0,0,0,2") fail(`语义高亮 data 归一不对：${JSON.stringify(sem.data)}`);
    const legend = c.convertSemanticTokensLegend({ tokenTypes: ["keyword", "type"], tokenModifiers: [] });
    if (!eq(legend, { tokenTypes: ["keyword", "type"], tokenModifiers: [] })) fail("语义高亮 legend 转换不对");
    if (c.convertSemanticTokens(null).data.length !== 0) fail("空语义高亮应返回空 data");
    if (c.convertSemanticTokensDelta(null) !== null) fail("delta null 应返回 null");
    const delta = c.convertSemanticTokensDelta({ resultId: "7", edits: [{ start: 5, deleteCount: 5, data: [0, 1, 2, 3, 4] }] });
    if (delta.resultId !== "7" || delta.edits[0].start !== 5 || delta.edits[0].data.join(",") !== "0,1,2,3,4") fail("delta edits 转换不对");
    const fullFallback = c.convertSemanticTokensDelta({ resultId: "8", data: [0, 0, 1, 1, 0] });
    if (fullFallback.resultId !== "8" || fullFallback.data.length !== 5) fail("delta 回退完整数据转换不对");
}
sectionDone(before, "CodeAction / CodeLens / 高亮 / 签名 / 链接 / InlayHint / 符号 / 层级 OK");

const passed = problems.length === 0;
console.log(`LSP 转换：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
