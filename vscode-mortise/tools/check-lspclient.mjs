#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LSP 客户端传输自检（headless，不需要 VS Code）
 *
 * 1 帧协议单测：encodeMessage / MessageParser（逐字节投喂、两个消息粘包）
 * 2 真实拉起 src/lsp/server.js：initialize 握手（capabilities / serverInfo / compilerPath）
 * 3 didOpen 坏文件 → publishDiagnostics 推送（含 undefined identifier）
 * 4 hover / documentSymbol / formatting / foldingRange 请求
 * 5 shutdown → exit 通知 → 进程以 0 退出
 *
 * 用法：cd vscode-mortise && node tools/check-lspclient.mjs
 * 编译器不存在时打印 SKIP 并退出 0（与 check-extension / check-mcp 同规则）
 */
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const extensionRoot = resolve(here, "..");
const repoRoot = resolve(extensionRoot, "..");
const require = createRequire(import.meta.url);
const { LspClient, MessageParser, encodeMessage } = require(resolve(extensionRoot, "src", "lspclient.js"));

const compiler = (process.env.MORTISE_COMPILER || "").trim() || join(repoRoot, "compiler", "build", "mortisec");
const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const sectionDone = (before, message) => { if (problems.length === before) notes.push(message); };

if (!existsSync(compiler)) {
    console.log(`SKIP(lspclient): 未找到编译器 ${compiler}（先在 compiler/ 下 make）`);
    process.exit(0);
}

/* ---------- 1 帧协议单测 ---------- */

let before = problems.length;
{
    const msg = { jsonrpc: "2.0", id: 1, method: "x", params: { s: "中文\0换行\n" } };
    const frame = encodeMessage(msg);
    const header = frame.slice(0, frame.indexOf("\r\n\r\n")).toString("ascii");
    const bodyLen = Number(/Content-Length: (\d+)/i.exec(header)?.[1] ?? -1);
    if (bodyLen !== frame.length - frame.indexOf("\r\n\r\n") - 4) fail(`encodeMessage 的 Content-Length 不对（${bodyLen}）`);
    const two = Buffer.concat([encodeMessage({ jsonrpc: "2.0", id: 2, method: "a" }), encodeMessage({ jsonrpc: "2.0", id: 3, method: "b" })]);
    const parser = new MessageParser();
    const got = [];
    for (let i = 0; i < two.length; i++) got.push(...parser.push(two.slice(i, i + 1)));
    if (got.length !== 2 || got[0].id !== 2 || got[1].id !== 3) fail(`逐字节投喂解析失败：${JSON.stringify(got)}`);
    const oneShot = new MessageParser().push(two);
    if (oneShot.length !== 2) fail(`粘包解析失败：${oneShot.length}`);
}
sectionDone(before, "帧协议 OK（Content-Length、逐字节投喂、粘包）");

/* ---------- 2..5 真实服务器 ---------- */

const work = mkdtempSync(join(repoRoot, "compiler", "build", "lspclient-test-"));
const uriFor = (p) => LspClient.pathToUri(p);
const writeFile = (name, text) => {
    const p = join(work, name);
    writeFileSync(p, text, "utf8");
    return p;
};

const client = new LspClient({
    serverPath: join(extensionRoot, "src", "lsp", "server.js"),
    cwd: repoRoot,
    requestTimeoutMs: 15000,
});
const notifications = [];
client.on("notification", (method, params) => notifications.push({ method, params }));
client.on("protocolError", (m) => fail(`协议解析错误：${m}`));

function waitFor(predicate, timeoutMs, what) {
    return new Promise((resolvePromise, rejectPromise) => {
        const started = Date.now();
        const timer = setInterval(() => {
            const hit = notifications.find(predicate);
            if (hit) { clearInterval(timer); resolvePromise(hit); return; }
            if (Date.now() - started > timeoutMs) {
                clearInterval(timer);
                rejectPromise(new Error(`等待通知超时：${what}`));
            }
        }, 40);
    });
}

try {
    /* 2 初始化 */
    before = problems.length;
    const rootUri = uriFor(repoRoot);
    const init = await client.initialize({
        processId: process.pid,
        rootUri,
        workspaceFolders: [{ uri: rootUri, name: "mortise" }],
        capabilities: {
            textDocument: {
                synchronization: { dynamicRegistration: false },
                hover: { contentFormat: ["markdown", "plaintext"] },
                publishDiagnostics: { versionSupport: false },
                formatting: {},
                documentSymbol: { hierarchicalDocumentSymbolSupport: false },
                foldingRange: {},
            },
            workspace: { workspaceFolders: true },
        },
        initializationOptions: {
            compilerPath: compiler,
            formatting: { lineWidth: 0, alignCaseValues: false },
            inlayHints: { keywordNames: false, parameterNames: false },
        },
    });
    if (!init?.capabilities || typeof init.capabilities !== "object") fail("initialize 未返回 capabilities");
    for (const key of ["hoverProvider", "completionProvider", "documentSymbolProvider", "documentFormattingProvider", "foldingRangeProvider", "diagnosticProvider"]) {
        if (!(key in (init?.capabilities ?? {}))) fail(`capabilities 缺 ${key}`);
    }
    if (!init?.serverInfo?.name) fail("serverInfo 缺 name");
    if (init?.capabilities?.semanticTokensProvider?.full?.delta !== true)
        fail("semanticTokensProvider.full.delta 未声明");
    sectionDone(before, `initialize OK（serverInfo=${init?.serverInfo?.name}，capabilities 含 hover/completion/symbol/formatting/folding/diagnostic）`);

    /* 3 坏文件诊断推送 */
    before = problems.length;
    const badPath = writeFile("bad.mortise", "package app;\ns32 main() { return nope + 1; }\n");
    const badUri = uriFor(badPath);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: badUri, languageId: "mortise", version: 1, text: "package app;\ns32 main() { return nope + 1; }\n" },
    });
    const diagNote = await waitFor(
        (n) => n.method === "textDocument/publishDiagnostics" && n.params?.uri === badUri && Array.isArray(n.params?.diagnostics) && n.params.diagnostics.length > 0,
        15000,
        "publishDiagnostics（bad.mortise）",
    );
    const diags = diagNote.params.diagnostics;
    if (!diags.some((d) => String(d.message ?? "").includes("undefined identifier"))) {
        fail(`诊断内容缺 undefined identifier：${JSON.stringify(diags).slice(0, 300)}`);
    }
    sectionDone(before, `publishDiagnostics OK（${diags.length} 条，含 undefined identifier）`);

    /* 4 hover / symbols / formatting / folding */
    before = problems.length;
    const goodText = "package app;\ns32 add(s32 a, s32 b) { return a + b; }\ns32 main() { return add(1, 2); }\n";
    const goodPath = writeFile("good.mortise", goodText);
    const goodUri = uriFor(goodPath);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: goodUri, languageId: "mortise", version: 1, text: goodText },
    });
    await new Promise((r) => setTimeout(r, 350));   /* 让服务器完成 debounce 后的符号索引（容错：请求本身会等待） */

    const hover = await client.request("textDocument/hover", {
        textDocument: { uri: goodUri },
        position: { line: 1, character: 4 },     /* return 关键字 */
    });
    if (!hover || !hover.contents) fail(`hover 无内容：${JSON.stringify(hover)?.slice(0, 200)}`);

    const symbols = await client.request("textDocument/documentSymbol", { textDocument: { uri: goodUri } });
    if (!Array.isArray(symbols) || !symbols.some((s) => s.name === "main")) fail(`documentSymbol 缺 main：${JSON.stringify(symbols)?.slice(0, 300)}`);

    const messy = "package app;\ns32 main() {\ns32 x=1;\nreturn x;\n}\n";
    const messyPath = writeFile("messy.mortise", messy);
    const messyUri = uriFor(messyPath);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: messyUri, languageId: "mortise", version: 1, text: messy },
    });
    const edits = await client.request("textDocument/formatting", {
        textDocument: { uri: messyUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(edits) || !edits.length) fail(`formatting 未返回编辑：${JSON.stringify(edits)?.slice(0, 200)}`);
    else if (!String(edits[0]?.newText ?? "").includes("s32 x = 1;")) fail(`formatting 结果不符：${String(edits[0]?.newText).slice(0, 200)}`);

    const folds = await client.request("textDocument/foldingRange", { textDocument: { uri: goodUri } });
    if (!Array.isArray(folds)) fail(`foldingRange 返回非数组：${JSON.stringify(folds)?.slice(0, 120)}`);

    /* 语义高亮：full → delta（无变化 → null；改文本 → edits 应用后与 full 一致） */
    const sem = await client.request("textDocument/semanticTokens/full", { textDocument: { uri: goodUri } });
    if (!sem || !Array.isArray(sem.data)) fail("semanticTokens/full 返回形状不对");
    else {
        const beforeId = String(sem.resultId ?? "");
        const noChange = await client.request("textDocument/semanticTokens/full/delta", {
            textDocument: { uri: goodUri }, previousResultId: beforeId,
        });
        if (noChange !== null) fail(`未修改文档的 delta 应返回 null：${JSON.stringify(noChange)?.slice(0, 120)}`);
        const changedText = goodText.replace("return add(1, 2);", "s32 z = 3;\n    return add(1, z);");
        client.notify("textDocument/didChange", {
            textDocument: { uri: goodUri, version: 2 }, contentChanges: [{ text: changedText }],
        });
        await new Promise((r) => setTimeout(r, 150));
        const delta = await client.request("textDocument/semanticTokens/full/delta", {
            textDocument: { uri: goodUri }, previousResultId: beforeId,
        });
        if (!delta) fail("修改文档后 delta 不应为 null");
        else {
            const next = Array.isArray(delta.edits)
                ? applySemanticEdits(sem.data, delta.edits)
                : (Array.isArray(delta.data) ? delta.data : null);
            if (!next) fail("delta 既无 edits 也无 data");
            else {
                const fresh = await client.request("textDocument/semanticTokens/full", { textDocument: { uri: goodUri } });
                if (JSON.stringify(next) !== JSON.stringify(fresh?.data)) fail("delta 应用结果与新的 full 不一致");
            }
        }
    }
    sectionDone(before, "hover / documentSymbol / formatting / foldingRange / semanticTokens 与 delta OK（真实服务器）");

    /* 4a 文件重命名（workspace/didRenameFiles）：旧 URI 诊断清空、新 URI 仍可服务 */
    before = problems.length;
    {
        const renameRoot = mkdtempSync(join(repoRoot, "compiler", "build", "lspclient-rename-"));
        try {
            const oldPath = join(renameRoot, "old.mortise");
            const newPath = join(renameRoot, "new.mortise");
            writeFileSync(oldPath, "package app;\ns32 helper() { return 1; }\n", "utf8");
            const renameClient = new LspClient({
                serverPath: join(extensionRoot, "src", "lsp", "server.js"),
                cwd: renameRoot,
                requestTimeoutMs: 15000,
            });
            const notesSeen = [];
            renameClient.on("notification", (method, params) => notesSeen.push({ method, params }));
            try {
                const rootUri = uriFor(renameRoot);
                const initRes = await renameClient.initialize({
                    processId: process.pid,
                    rootUri,
                    workspaceFolders: [{ uri: rootUri, name: "rename" }],
                    capabilities: { workspace: { workspaceFolders: true }, textDocument: {} },
                    initializationOptions: { compilerPath: compiler },
                });
                const fileOps = initRes?.capabilities?.workspace?.fileOperations;
                if (!fileOps?.willRename || !fileOps?.didRename) fail("capabilities 缺 workspace.fileOperations.willRename/didRename");
                const oldUri = uriFor(oldPath);
                renameClient.notify("textDocument/didOpen", {
                    textDocument: { uri: oldUri, languageId: "mortise", version: 1, text: readFileSync(oldPath, "utf8") },
                });
                await new Promise((r) => setTimeout(r, 600));
                /* willRenameFiles：服务器应回 null（无需文件级重命名编辑） */
                const willRename = await renameClient.request("workspace/willRenameFiles", {
                    files: [{ oldUri, newUri: uriFor(newPath) }],
                });
                if (willRename !== null) fail(`willRenameFiles 应返回 null，实得 ${JSON.stringify(willRename)?.slice(0, 120)}`);
                /* didRenameFiles：通知（无响应） */
                renameClient.notify("workspace/didRenameFiles", { files: [{ oldUri, newUri: uriFor(newPath) }] });
                await new Promise((r) => setTimeout(r, 400));
                const cleared = notesSeen.some((n) => n.method === "textDocument/publishDiagnostics"
                    && n.params?.uri === oldUri && Array.isArray(n.params?.diagnostics) && n.params.diagnostics.length === 0);
                if (!cleared) fail("didRenameFiles 后未清空旧 URI 的诊断");
                /* 新 URI 仍能提供符号（注册表迁移成功） */
                writeFileSync(newPath, readFileSync(oldPath, "utf8"), "utf8");
                renameClient.notify("textDocument/didOpen", {
                    textDocument: { uri: uriFor(newPath), languageId: "mortise", version: 1, text: "package app;\ns32 helper() { return 1; }\n" },
                });
                const symbols = await renameClient.request("textDocument/documentSymbol", { textDocument: { uri: uriFor(newPath) } });
                if (!Array.isArray(symbols) || !symbols.some((sym) => sym.name === "helper"))
                    fail(`重命名后的文档符号查询失败：${JSON.stringify(symbols)?.slice(0, 160)}`);
            } finally {
                try { await renameClient.shutdown({ timeoutMs: 3000 }); } catch { /* ignore */ }
                renameClient.kill();
            }
        } finally {
            try { rmSync(renameRoot, { recursive: true, force: true }); } catch { /* ignore */ }
        }
    }
    sectionDone(before, "workspace/willRenameFiles + didRenameFiles OK（回 null / 旧诊断清空 / 新 URI 可用）");

    /* 4b 工作区拉取式诊断（workspace/diagnostic）：full 报告 + previousResultIds → unchanged */
    before = problems.length;
    {
        const wsRoot = mkdtempSync(join(repoRoot, "compiler", "build", "lspclient-ws-"));
        try {
            writeFileSync(join(wsRoot, "good.mortise"), "package app;\ns32 main() { return 0; }\n", "utf8");
            writeFileSync(join(wsRoot, "bad.mortise"), "package app;\ns32 main() { return nope + 1; }\n", "utf8");
            const wsRootUri = uriFor(wsRoot);
            const wsClient = new LspClient({
                serverPath: join(extensionRoot, "src", "lsp", "server.js"),
                cwd: wsRoot,
                requestTimeoutMs: 20000,
            });
            try {
                const wsInit = await wsClient.initialize({
                    processId: process.pid,
                    rootUri: wsRootUri,
                    workspaceFolders: [{ uri: wsRootUri, name: "ws" }],
                    capabilities: { workspace: { diagnostics: {} }, textDocument: {} },
                    initializationOptions: { compilerPath: compiler },
                });
                if (wsInit?.capabilities?.diagnosticProvider?.workspaceDiagnostics !== true)
                    fail("capabilities 未声明 diagnosticProvider.workspaceDiagnostics");
                const report = await wsClient.request("workspace/diagnostic", { previousResultIds: [] });
                const items = Array.isArray(report?.items) ? report.items : [];
                if (items.length !== 2) fail(`workspace/diagnostic 应返回 2 个文件，实得 ${items.length}`);
                const bad = items.find((it) => String(it.uri).endsWith("bad.mortise"));
                const good = items.find((it) => String(it.uri).endsWith("good.mortise"));
                if (!bad || bad.kind !== "full") fail("workspace/diagnostic 缺 bad.mortise 的 full 报告");
                else if (!Array.isArray(bad.items) || !bad.items.some((d) => String(d.message).includes("undefined identifier")))
                    fail(`bad.mortise 报告缺 undefined identifier：${JSON.stringify(bad).slice(0, 300)}`);
                else if (typeof bad.resultId !== "string" || !bad.resultId) fail("workspace/diagnostic 报告缺 resultId");
                if (!good || good.kind !== "full" || (good.items ?? []).length !== 0)
                    fail(`good.mortise 应为无诊断的 full 报告：${JSON.stringify(good).slice(0, 200)}`);
                /* previousResultIds：文本未变 → unchanged */
                const prevIds = items.map((it) => ({ uri: it.uri, value: it.resultId }));
                const again = await wsClient.request("workspace/diagnostic", { previousResultIds: prevIds });
                const unchanged = (again?.items ?? []).filter((it) => it.kind === "unchanged");
                if (unchanged.length !== 2) fail(`previousResultIds 命中时应有 2 个 unchanged，实得 ${unchanged.length}`);
                /* 改一个文件 → 该文件回到 full */
                writeFileSync(join(wsRoot, "good.mortise"), "package app;\ns32 main() { return 1; }\n", "utf8");
                const third = await wsClient.request("workspace/diagnostic", { previousResultIds: prevIds });
                const good2 = (third?.items ?? []).find((it) => String(it.uri).endsWith("good.mortise"));
                if (!good2 || good2.kind !== "full") fail("修改后的文件应回到 full 报告");
            } finally {
                try { await wsClient.shutdown({ timeoutMs: 3000 }); } catch { /* ignore */ }
                wsClient.kill();
            }
        } finally {
            try { rmSync(wsRoot, { recursive: true, force: true }); } catch { /* ignore */ }
        }
    }
    sectionDone(before, "workspace/diagnostic OK（full 报告 / previousResultIds → unchanged / 改动回到 full）");

    /* 5 关闭 */
    before = problems.length;
    const code = await client.shutdown({ timeoutMs: 5000 });
    if (code !== 0) fail(`shutdown 后退出码 ${code}（期望 0）`);
    sectionDone(before, "shutdown OK（exit 通知 → exit 0）");
} catch (err) {
    fail(`异常：${err?.stack ?? err}`);
} finally {
    client.kill();
    try { rmSync(work, { recursive: true, force: true }); } catch { /* ignore */ }
    if (client.stderr.trim() && problems.length) notes.push(`server stderr：${client.stderr.trim().split("\n").slice(-20).join("\n")}`);
}

function applySemanticEdits(oldData, edits) {
    let data = oldData.slice();
    for (const edit of edits) {
        const start = Math.max(0, Number(edit.start) || 0);
        const deleteCount = Math.max(0, Number(edit.deleteCount) || 0);
        const insert = Array.isArray(edit.data) ? edit.data : [];
        data = [...data.slice(0, start), ...insert, ...data.slice(start + deleteCount)];
    }
    return data;
}

const passed = problems.length === 0;
console.log(`LSP 客户端：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
