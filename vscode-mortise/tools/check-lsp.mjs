#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 语言服务器（LSP MVP）端到端自检（纯 Node，不需要编辑器）
 *
 * 1  启动 src/lsp/server.js，按 LSP 帧发 JSON-RPC：initialize / initialized
 * 2  didOpen（本地 lint 可命中的样例）→ 等 publishDiagnostics 非空
 * 3  didChange 成合法样例 → 等 publishDiagnostics 变空（诊断会清掉）
 * 4  hover：光标落在 `class` 上 → Markdown 含中文名「类」；未知单词 → null
 * 5  completion：行首请求 → 至少含 `class` 与 `s32`
 * 6  shutdown / exit → 进程以 0 退出
 *
 * 编译器二进制存在时，额外断言 didOpen 的语法错误诊断（source=mortisec）；
 * 找不到 mortisec 时只要求本地 lint 诊断（不因此失败，记一条 SKIP）
 *
 * 用法：cd vscode-mortise && node tools/check-lsp.mjs
 */

import { spawn } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { pathToFileURL, fileURLToPath } from "node:url";
import { createRequire } from "node:module";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const repoRoot = resolve(root, "..");
/* 随附标准库根：补全测试要验证「外部 stdlib」场景（临时工作区在仓库外），显式传给服务器 */
const bundledStdlib = resolve(repoRoot, "stdlib", "mortise");
const require = createRequire(import.meta.url);

const { encodeMessage, createMessageReader } = require(resolve(root, "src/lsp/protocol.js"));
const compiler = require(resolve(root, "src/compiler.js"));

const problems = [];
const notes = [];
const fail = (m) => problems.push(m);
const skip = (m) => notes.push(`SKIP：${m}`);

const TIMEOUT_MS = 15000;
const findCompiler = compiler.locateCompiler({ workspaceFolders: [repoRoot] });

/* ---------- 最小 LSP 客户端 ---------- */

class LspClient {
    constructor(child) {
        this.child = child;
        this.nextId = 1;
        this.waiters = new Map();
        this.notifications = [];
        this.notifyWaiters = [];
        createMessageReader(child.stdout, (msg) => this.onMessage(msg), (err) => fail(`协议错误：${err?.message ?? err}`));
    }

    onMessage(msg) {
        if (msg.id !== undefined && msg.id !== null && this.waiters.has(msg.id)) {
            const { resolve, reject, timer } = this.waiters.get(msg.id);
            clearTimeout(timer);
            this.waiters.delete(msg.id);
            if (msg.error) reject(new Error(msg.error.message));
            else resolve(msg.result);
            return;
        }
        if (msg.method) {
            this.notifications.push(msg);
            for (const w of [...this.notifyWaiters]) {
                if (w.method === msg.method && (!w.predicate || w.predicate(msg))) {
                    clearTimeout(w.timer);
                    this.notifyWaiters.splice(this.notifyWaiters.indexOf(w), 1);
                    w.resolve(msg);
                }
            }
        }
    }

    request(method, params) {
        const id = this.nextId++;
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
                this.waiters.delete(id);
                reject(new Error(`请求超时：${method}`));
            }, TIMEOUT_MS);
            this.waiters.set(id, { resolve, reject, timer });
            this.child.stdin.write(encodeMessage({ jsonrpc: "2.0", id, method, params }));
        });
    }

    notify(method, params) {
        this.child.stdin.write(encodeMessage({ jsonrpc: "2.0", method, params }));
    }

    waitNotification(method, predicate = null) {
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
                this.notifyWaiters = this.notifyWaiters.filter((w) => w.timer !== timer);
                reject(new Error(`通知超时：${method}`));
            }, TIMEOUT_MS);
            this.notifyWaiters.push({ method, predicate, resolve, reject, timer });
        });
    }
}

function preciseTextEndLine(text) {
    return String(text ?? "").split("\n").length;
}

function uriFor(path) {
    return pathToFileURL(path).href;
}

function waitForDiagnostics(client, uri) {
    return client.waitNotification("textDocument/publishDiagnostics", (msg) => msg.params?.uri === uri);
}

/* ---------- 主流程 ---------- */

const work = mkdtempSync(join(tmpdir(), "mortise-lsp-"));
/* 工作区库单元：诊断测试的 import 解析依赖它（server 会把工作区的 library namespace 单元编成 .lib） */
/* 放到子目录：同目录源码自动并入不会命中它，只有 server 把工作区库单元**作为源码输入**传进去才能解析 */
mkdirSync(join(work, "lib"));
writeFileSync(join(work, "lib", "mathlib.mortise"), [
    "package ws;",
    "library namespace mlib;",
    "public s32 twice(s32 x) { return x + x; }",
    /* 加 import 修复用例专用：名字与标准库里任何符号都不相近，编译器不会先给
     * `(did you mean 'xxx'?)` 拼写建议（那条修复会抢先并吞掉「添加 import」） */
    "public s32 mlibTwice(s32 x) { return x * 2; }",
    "",
].join("\n"));
const badPath = join(work, "bad.mortise");
const badUri = uriFor(badPath);
const hoverPath = join(work, "hover.mortise");
const hoverUri = uriFor(hoverPath);

const child = spawn(process.execPath, [resolve(root, "src/lsp/server.js")], {
    stdio: ["pipe", "pipe", "pipe"],
});
let stderr = "";
child.stderr.on("data", (c) => { stderr += String(c); });

const client = new LspClient(child);

try {
    /* 系统库目录：预编译一个 .lib 放进临时 syslibdir，验证 initializationOptions.syslibdirs 透传 */
    const syslibDir = join(work, "syslibdir");
    mkdirSync(syslibDir);
    const syslibSrc = join(work, "syslibsrc.mortise");
    writeFileSync(syslibSrc, ["package ws;", "library namespace syslib;", "public s32 triple(s32 x) { return x * 3; }", ""].join("\n"));
    const syslibObj = join(syslibDir, "syslib.o");
    let syslibBuilt = false;
    if (findCompiler) {
        const r = await compiler.runObjBuild(findCompiler.path, syslibSrc, syslibObj);
        syslibBuilt = r.ok;
        if (!syslibBuilt) skip(`系统库对象构建失败：${(r.stderr || r.error || "").trim().split("\n")[0]}`);
    }

    /* 1 initialize */
    const init = await client.request("initialize", {
        processId: process.pid,
        rootUri: uriFor(work),
        workspaceFolders: [{ uri: uriFor(work), name: "lsp-workspace" }],
        /* 标准库是**外部**的（临时工作区在仓库外）：显式给 stdlibDir，标准库符号只能来自它 */
        initializationOptions: {
            ...(findCompiler ? { compilerPath: findCompiler.path, syslibdirs: [syslibDir],
                                  inlayHints: { keywordNames: true, parameterNames: true } } : {}),
            ...(existsSync(bundledStdlib) ? { stdlibDir: bundledStdlib } : {}),
        },
        capabilities: {},
    });
    if (init?.capabilities?.textDocumentSync !== 1) fail("initialize 未声明 Full 同步（textDocumentSync != 1）");
    if (init?.capabilities?.hoverProvider !== true) fail("initialize 未声明 hoverProvider");
    if (!init?.capabilities?.completionProvider) fail("initialize 未声明 completionProvider");
    for (const cap of ["documentSymbolProvider", "definitionProvider", "referencesProvider"]) {
        if (init?.capabilities?.[cap] !== true) fail(`initialize 未声明 ${cap}`);
    }
    if (!init?.capabilities?.renameProvider) fail("initialize 未声明 renameProvider");
    if (init?.capabilities?.inlayHintProvider !== true) fail("initialize 未声明 inlayHintProvider");
    const semanticLegend = init?.capabilities?.semanticTokensProvider?.legend;
    if (!Array.isArray(semanticLegend?.tokenTypes) || !semanticLegend.tokenTypes.includes("class")) {
        fail("initialize 未声明 semanticTokensProvider legend（含 class）");
    }
    client.notify("initialized", {});
    notes.push(`initialize OK（serverInfo=${init?.serverInfo?.name ?? "?"}）`);

    /* 2 didOpen 坏文档 → 诊断 */
    const badText = [
        "package lsp.check;",
        "",
        "s32 main() {",
        "    return 0;",
        "    s32 unreachable = 1;",
        "    return x",
        "}",
        "",
    ].join("\n");
    const diagWait = waitForDiagnostics(client, badUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: badUri, languageId: "mortise", version: 1, text: badText },
    });
    const diagMsg = await diagWait;
    const diagnostics = diagMsg.params?.diagnostics ?? [];
    if (!diagnostics.length) fail("didOpen 后没有 publishDiagnostics 诊断");
    for (const d of diagnostics) {
        if (typeof d.message !== "string" || !d.message) fail("诊断缺 message");
        if (!d.range?.start || typeof d.range.start.line !== "number") fail("诊断缺 range");
        if (![1, 2, 3, 4].includes(d.severity)) fail(`诊断 severity 非法：${d.severity}`);
    }
    const hasLint = diagnostics.some((d) => d.source === "mortise");
    if (!hasLint) fail("未出现本地 lint 诊断（不可达代码）");
    if (findCompiler) {
        const hasCompiler = diagnostics.some((d) => d.source === "mortisec");
        if (!hasCompiler) fail("mortisec 存在但未出现编译器的语法错误诊断");
        notes.push(`诊断 ${diagnostics.length} 条（lint + mortisec）`);
    } else {
        skip("找不到 mortisec，只验证本地 lint 诊断");
        notes.push(`诊断 ${diagnostics.length} 条（仅 lint）`);
    }

    /* 3 didChange 成合法文本 → 诊断清空 */
    const goodText = [
        "package lsp.check;",
        "",
        "s32 main() {",
        "    return 0;",
        "}",
        "",
    ].join("\n");
    const clearWait = waitForDiagnostics(client, badUri);
    client.notify("textDocument/didChange", {
        textDocument: { uri: badUri, version: 2 },
        contentChanges: [{ text: goodText }],
    });
    const clearMsg = await clearWait;
    if ((clearMsg.params?.diagnostics ?? []).length !== 0) fail("didChange 成合法文本后诊断没有清空");
    notes.push("didChange 后诊断清空 OK");

    /* 拉模式诊断（LSP 3.17 textDocument/diagnostic）：错误文档返回 full 报告，干净文档 items 为空 */
    const pdErrText = ["package lsp.check;", "s32 main() { return undefinedName; }", ""].join("\n");
    const pdErrPath = join(work, "pullerr.mortise");
    const pdErrUri = uriFor(pdErrPath);
    const pdErrWait = waitForDiagnostics(client, pdErrUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: pdErrUri, languageId: "mortise", version: 1, text: pdErrText },
    });
    await pdErrWait;
    const pdErr = await client.request("textDocument/diagnostic", { textDocument: { uri: pdErrUri } });
    const pdErrItems = Array.isArray(pdErr?.items) ? pdErr.items : [];
    if (pdErr?.kind !== "full" || !pdErrItems.some((d) => d.severity === 1 && /undefined identifier/.test(d.message ?? ""))) {
        fail(`pull 诊断未返回 full 报告/错误项（got ${JSON.stringify(pdErr)?.slice(0, 200)}）`);
    }
    const pdOkText = ["package lsp.check;", "s32 main() { return 0; }", ""].join("\n");
    const pdOkPath = join(work, "pullok.mortise");
    const pdOkUri = uriFor(pdOkPath);
    const pdOkWait = waitForDiagnostics(client, pdOkUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: pdOkUri, languageId: "mortise", version: 1, text: pdOkText },
    });
    await pdOkWait;
    const pdOk = await client.request("textDocument/diagnostic", { textDocument: { uri: pdOkUri } });
    if (pdOk?.kind !== "full" || (pdOk?.items ?? []).length !== 0) {
        fail(`pull 诊断干净文档应为空（got ${JSON.stringify(pdOk)?.slice(0, 160)}）`);
    }
    notes.push("pull 诊断 OK（textDocument/diagnostic 错误/干净文档）");

    /* 4 hover */
    const hoverText = ["package lsp.check;", "", "class A {", "}", ""].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: hoverUri, languageId: "mortise", version: 1, text: hoverText },
    });
    /* 等一次该文档的诊断，避免和 hover 请求交错（诊断异步，不影响 hover，但确定服务已处理 didOpen） */
    await waitForDiagnostics(client, hoverUri).catch(() => null);
    const hover = await client.request("textDocument/hover", {
        textDocument: { uri: hoverUri },
        position: { line: 2, character: 2 },   /* 停在 class 内 */
    });
    const hoverValue = typeof hover?.contents === "string" ? hover.contents : hover?.contents?.value;
    if (!hoverValue || !hoverValue.includes("类")) fail(`hover 未返回关键字说明（got ${JSON.stringify(hover)?.slice(0, 120)}）`);
    const hoverSym = await client.request("textDocument/hover", {
        textDocument: { uri: hoverUri },
        position: { line: 2, character: 6 },   /* A：当前文档里的类声明 */
    });
    const hoverSymValue = typeof hoverSym?.contents === "string" ? hoverSym.contents : hoverSym?.contents?.value;
    if (!hoverSymValue || !hoverSymValue.includes("class")) fail(`声明的 hover 未返回符号信息（got ${JSON.stringify(hoverSym)?.slice(0, 120)}）`);
    const hoverNone = await client.request("textDocument/hover", {
        textDocument: { uri: hoverUri },
        position: { line: 1, character: 0 },   /* 空行：没有单词 */
    });
    if (hoverNone !== null) fail("空位置的 hover 应为 null");
    notes.push("hover OK（关键字 + 声明符号）");

    /* hover 局部变量用法：refs-json 的静态类型 */
    const hvPath = join(work, "hovervar.mortise");
    const hvUri = uriFor(hvPath);
    const hvText = ["package app;", "s32 f() { s32 total = 1; return total; }", ""].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: hvUri, languageId: "mortise", version: 1, text: hvText },
    });
    await new Promise((resolve) => setTimeout(resolve, 200));
    const hvLine = 1;
    const hvCol = hvText.split("\n")[1].lastIndexOf("total");
    const hvHover = await client.request("textDocument/hover", {
        textDocument: { uri: hvUri },
        position: { line: hvLine, character: hvCol + 1 },
    });
    const hvValue = typeof hvHover?.contents === "string" ? hvHover.contents : hvHover?.contents?.value;
    if (!hvValue || !hvValue.includes("变量") || !hvValue.includes("s32")) {
        fail(`局部变量 hover 未返回类型（got ${JSON.stringify(hvHover)?.slice(0, 160)}）`);
    }
    notes.push("hover local var OK（变量 + 类型）");

    /* codeAction 删除不可达语句（本地 lint） */
    const urPath = join(work, "unreachable.mortise");
    const urUri = uriFor(urPath);
    const urText = [
        "package app;",
        "s32 f() {",
        "    return 1;",
        "    s32 x = 2;",
        "}",
        "s32 main() { return f(); }",
        "",
    ].join("\n");
    const urWait = waitForDiagnostics(client, urUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: urUri, languageId: "mortise", version: 1, text: urText },
    });
    const urDiag = await urWait;
    const urWarn = (urDiag.params?.diagnostics ?? []).find((d) => d.code === "unreachable-after-jump");
    if (!urWarn) fail(`未产生 unreachable-after-jump 诊断（got ${JSON.stringify(urDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const urActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: urUri },
        range: urWarn.range,
        context: { diagnostics: [urWarn] },
    });
    const urAction = (urActions ?? []).find((a) => String(a.title).includes("删除不可达语句"));
    if (!urAction) fail("codeAction 未提供删除不可达语句的修复");
    const urEdit = urAction.edit?.changes?.[urUri]?.[0];
    if (!urEdit || urEdit.newText !== "" || urEdit.range?.start?.line !== 3 || urEdit.range?.end?.line !== 4) {
        fail(`删除不可达语句的编辑范围不对（got ${JSON.stringify(urEdit)?.slice(0, 160)}）`);
    }
    notes.push("codeAction 删除不可达语句 OK");

    /* codeAction source.organizeImports：文件头 import 段排序 + 去重（整理后再请求不再提供） */
    const orgPath = join(work, "organize.mortise");
    const orgUri = uriFor(orgPath);
    const orgText = [
        "package app;",
        "import mortise.util.list::*;",
        "import mortise.io.fs::*;",
        "import mortise.util.list::*;",
        "",
        "class K { }",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: orgUri, languageId: "mortise", version: 1, text: orgText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const orgActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: orgUri },
        range: { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } },
        context: { diagnostics: [], only: ["source.organizeImports"] },
    });
    const orgAction = (orgActions ?? []).find((a) => a.kind === "source.organizeImports");
    if (!orgAction) fail("codeAction 未提供整理 import 动作");
    const orgEdit = orgAction?.edit?.changes?.[orgUri]?.[0];
    const orgWantText = "import mortise.io.fs::*;\nimport mortise.util.list::*;\n";
    if (!orgEdit || orgEdit.newText !== orgWantText || orgEdit.range?.start?.line !== 1 || orgEdit.range?.end?.line !== 4) {
        fail(`整理 import 编辑不符（got ${JSON.stringify(orgEdit)?.slice(0, 220)}）`);
    }
    const orgApplied = ["package app;", orgWantText.replace(/\n$/, "").split("\n").join("\n"), "", "class K { }", ""].join("\n");
    client.notify("textDocument/didChange", {
        textDocument: { uri: orgUri, version: 2 },
        contentChanges: [{ text: orgApplied }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const orgAgain = await client.request("textDocument/codeAction", {
        textDocument: { uri: orgUri },
        range: { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } },
        context: { diagnostics: [], only: ["source.organizeImports"] },
    });
    if ((orgAgain ?? []).some((a) => a.kind === "source.organizeImports")) fail("整理 import 已有序/去重后仍提供动作");
    notes.push("codeAction 整理 import OK（排序 + 去重 / 幂等）");

    /* 5 completion */
    const completion = await client.request("textDocument/completion", {
        textDocument: { uri: hoverUri },
        position: { line: 2, character: 0 },
    });
    const labels = (completion?.items ?? []).map((it) => it.label);
    for (const want of ["class", "s32"]) {
        if (!labels.includes(want)) fail(`completion 缺 ${want}（共 ${labels.length} 项）`);
    }
    notes.push(`completion OK（${labels.length} 项）`);

    if (findCompiler && existsSync(bundledStdlib)) {
        /* completion 合并**标准库**顶层符号（用户故事：新工程里输入 `Ma` 出现 `Map`）：
         * 工作区是仓库外的临时目录，标准库来自随附 `stdlib/mortise`（initialize 的 stdlibDir 显式给出）
         * ⇒ 验证「外部 stdlib」场景（工作区索引扫不到）；标准库索引独立于 WS_MAX_FILES 预算 */
        const stdCompPath = join(work, "stdlibcomp.mortise");
        const stdCompUri = uriFor(stdCompPath);
        const stdCompLines = ["package ws;", "", "s32 useStd() {", "    Ma", "    return 0;", "}", ""];
        client.notify("textDocument/didOpen", {
            textDocument: { uri: stdCompUri, languageId: "mortise", version: 1, text: stdCompLines.join("\n") },
        });
        const stdComp = await client.request("textDocument/completion", {
            textDocument: { uri: stdCompUri },
            position: { line: 3, character: 6 },        /* 行尾：`    Ma` 之后 */
        });
        const stdCompItems = stdComp?.items ?? [];
        const mapItems = stdCompItems.filter((it) => it.label === "Map");
        if (!mapItems.length) {
            fail(`completion 缺标准库符号 Map（共 ${stdCompItems.length} 项，got ${stdCompItems.slice(0, 12).map((it) => it.label).join(",")}）`);
        } else {
            if (mapItems.length > 1) fail(`completion 里标准库符号 Map 重复（${mapItems.length} 项）`);
            if (mapItems[0].kind !== 7) fail(`completion Map 的 kind 不是 Class（${mapItems[0].kind}）`);
            if (!String(mapItems[0].sortText ?? "").startsWith("4_")) {
                fail(`completion Map 的 sortText 未排在工程符号之后（${mapItems[0].sortText}）`);
            }
            if (!String(mapItems[0].detail ?? "").includes("class Map")) {
                fail(`completion Map 的 detail 不符（${mapItems[0].detail}）`);
            }
        }
        /* 再输入 `IntH`：大小写不敏感前缀过滤命中标准库 `IntHashMap`（stdlib 没有 HashMap） */
        client.notify("textDocument/didChange", {
            textDocument: { uri: stdCompUri, version: 2 },
            contentChanges: [{ text: ["package ws;", "", "s32 useStd() {", "    IntH", "    return 0;", "}", ""].join("\n") }],
        });
        const stdComp2 = await client.request("textDocument/completion", {
            textDocument: { uri: stdCompUri },
            position: { line: 3, character: 8 },
        });
        const stdComp2Items = stdComp2?.items ?? [];
        const intHashMapItem = stdComp2Items.find((it) => it.label === "IntHashMap");
        if (!intHashMapItem) {
            fail(`completion 缺标准库符号 IntHashMap（共 ${stdComp2Items.length} 项，got ${stdComp2Items.slice(0, 12).map((it) => it.label).join(",")}）`);
        } else if (intHashMapItem.kind !== 7) {
            fail(`completion IntHashMap 的 kind 不是 Class（${intHashMapItem.kind}）`);
        }
        /* IM 是驼峰缩写，不是字面前缀：服务端应与 IDEA 本地补全同样命中 IntHashMap */
        client.notify("textDocument/didChange", {
            textDocument: { uri: stdCompUri, version: 3 },
            contentChanges: [{ text: ["package ws;", "", "s32 useStd() {", "    IM", "    return 0;", "}", ""].join("\n") }],
        });
        const stdComp3 = await client.request("textDocument/completion", {
            textDocument: { uri: stdCompUri },
            position: { line: 3, character: 6 },
        });
        const stdComp3Items = stdComp3?.items ?? [];
        if (!stdComp3Items.some((it) => it.label === "IntHashMap")) {
            fail("completion 驼峰缩写 IM 未命中 IntHashMap（共 " + stdComp3Items.length + " 项，got " + stdComp3Items.slice(0, 12).map((it) => it.label).join(",") + "）");
        }
        notes.push("completion 标准库符号 OK（外部 stdlib：Ma→Map、IntH→IntHashMap、IM→IntHashMap）");
        /* 关掉探针文档：后面 callHierarchy 等用例会遍历打开文档 */
        client.notify("textDocument/didClose", { textDocument: { uri: stdCompUri } });
    } else {
        skip("找不到 mortisec 或随附标准库，跳过标准库补全断言");
    }

    /* 6 符号索引：documentSymbol / definition / references / rename（依赖 mortisec --symbols-json） */
    if (!findCompiler) {
        skip("找不到 mortisec，跳过 documentSymbol/definition/references/rename");
    } else {
    const symPath = join(work, "symbols.mortise");
    const symUri = uriFor(symPath);
    const symText = [
        "package lsp.check;",
        "",
        "class Widget {",
        "    public s32 size;",
        "    public Widget(s32 v) { this.size = v; }",
        "    public s32 get() { return this.size; }",
        "}",
        "",
        "s32 main() {",
        "    Widget w = new Widget(3);",
        "    return w.get() + w.size;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: symUri, languageId: "mortise", version: 1, text: symText },
    });
    await waitForDiagnostics(client, symUri).catch(() => null);

    const docSymbols = await client.request("textDocument/documentSymbol", {
        textDocument: { uri: symUri },
    });
    const names = (Array.isArray(docSymbols) ? docSymbols : []).map((s) => s.name);
    if (!names.includes("Widget")) fail(`documentSymbol 缺 Widget（got ${names.join(",")}）`);
    if (!names.includes("main")) fail("documentSymbol 缺 main");
    const widgetSym = (docSymbols ?? []).find((s) => s.name === "Widget");
    const childNames = (widgetSym?.children ?? []).map((c) => c.name);
    for (const want of ["size", "get"]) {
        if (!childNames.includes(want)) fail(`documentSymbol 的 Widget 缺子项 ${want}`);
    }
    notes.push(`documentSymbol OK（顶层 ${names.length}，Widget 子项 ${childNames.length}）`);

    /* 语义高亮：--tokens-json + 图例编码 */
    const st = await client.request("textDocument/semanticTokens/full", {
        textDocument: { uri: symUri },
    });
    const stData = st?.data ?? [];
    if (!stData.length) fail("semanticTokens 为空");
    if (stData.length % 5 !== 0) fail(`semanticTokens data 长度不是 5 的倍数（${stData.length}）`);
    const legendTypes = Array.isArray(semanticLegend?.tokenTypes) ? semanticLegend.tokenTypes : [];
    const seenTypes = new Set();
    for (let i = 0; i + 4 < stData.length; i += 5) seenTypes.add(legendTypes[stData[i + 3]]);
    for (const want of ["keyword", "class", "number"]) {
        if (!seenTypes.has(want)) fail(`semanticTokens 缺 ${want} 类型（got ${[...seenTypes].join(",")}）`);
    }
    notes.push(`semanticTokens OK（${stData.length / 5} 个 token，类型 ${[...seenTypes].sort().join("/")}）`);

    /* 行内提示：关键字后的中文名（initializationOptions.inlayHints.keywordNames） */
    const hints = await client.request("textDocument/inlayHint", {
        textDocument: { uri: symUri },
        range: { start: { line: 0, character: 0 }, end: { line: preciseTextEndLine(symText), character: 0 } },
    });
    if (!Array.isArray(hints) || !hints.length) fail("inlayHint 为空（keywordNames 已开启）");
    const symClassLine = symText.split("\n").findIndex((l) => l.startsWith("class Widget"));
    if (!Array.isArray(hints) || !hints.some((h) => h.label === "类" && h.position?.line === symClassLine)) {
        fail("inlayHint 缺 class 关键字的中文名「类」（或行号不对）");
    }
    notes.push(`inlayHint OK（${hints?.length ?? 0} 个提示）`);

    /* didChangeConfiguration：运行时切换 inlayHints.keywordNames */
    const hintReq = {
        textDocument: { uri: symUri },
        range: { start: { line: 0, character: 0 }, end: { line: preciseTextEndLine(symText), character: 0 } },
    };
    client.notify("workspace/didChangeConfiguration", {
        settings: { mortise: { inlayHints: { keywordNames: false, parameterNames: false, referenceCounts: false } } },
    });
    await new Promise((resolve) => setTimeout(resolve, 150));
    const hintsOff = await client.request("textDocument/inlayHint", hintReq);
    if (!Array.isArray(hintsOff) || hintsOff.length !== 0) {
        fail(`didChangeConfiguration 关闭 inlayHints 未生效（got ${hintsOff?.length}）`);
    }
    client.notify("workspace/didChangeConfiguration", { settings: { mortise: { inlayHints: { keywordNames: true, parameterNames: true, referenceCounts: true } } } });
    await new Promise((resolve) => setTimeout(resolve, 150));
    const hintsOn = await client.request("textDocument/inlayHint", hintReq);
    if (!Array.isArray(hintsOn) || !hintsOn.length) fail("didChangeConfiguration 重新开启 inlayHints 未生效");
    /* 形参名行内提示（inlayHints.parameterNames） */
    const ipPath2 = join(work, "inlayparam.mortise");
    const ipUri2 = uriFor(ipPath2);
    const ipLines2 = ["package app;", "s32 twice(s32 x) { return x * 2; }", "s32 main() { return twice(2); }", ""];
    const ipText2 = ipLines2.join("\n");
    const ipWait2 = waitForDiagnostics(client, ipUri2);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: ipUri2, languageId: "mortise", version: 1, text: ipText2 },
    });
    await ipWait2;
    const ipHints = await client.request("textDocument/inlayHint", {
        textDocument: { uri: ipUri2 },
        range: { start: { line: 0, character: 0 }, end: { line: preciseTextEndLine(ipText2), character: 0 } },
    });
    const paramHints = (Array.isArray(ipHints) ? ipHints : []).filter((h) => String(h.label ?? "").endsWith(":"));
    const callLine = ipLines2.findIndex((l) => l.includes("twice(2)"));
    const callCol = ipLines2[callLine].indexOf("(2)") + 1;
    const paramHit = paramHints.find((h) => h.label === "x:" && h.position?.line === callLine && h.position?.character === callCol);
    if (!paramHit) fail(`形参名行内提示缺失（got ${JSON.stringify(paramHints)?.slice(0, 240)}）`);
    const defLine = ipLines2.findIndex((l) => l.startsWith("s32 twice"));
    if (paramHints.some((h) => h.position?.line === defLine)) fail("形参定义处不应有行内提示");
    notes.push("inlayHint 形参名 OK（调用点 x:，定义处不提示）");
    notes.push("didChangeConfiguration OK（inlayHints 运行时切换）");

    /* documentHighlight：Widget 在同一文档里的声明与使用 */
    const hlLines = symText.split("\n");
    const hlLine = hlLines.findIndex((l) => l.includes("Widget w"));
    const hlCol = hlLines[hlLine].indexOf("Widget") + 1;
    const highlights = await client.request("textDocument/documentHighlight", {
        textDocument: { uri: symUri },
        position: { line: hlLine, character: hlCol },
    });
    if (!Array.isArray(highlights) || highlights.length < 2) {
        fail(`documentHighlight 少于 2 处（got ${highlights?.length}）`);
    }
    notes.push(`documentHighlight OK（${highlights.length} 处）`);

    /* foldingRange：类体/方法体可按花括号折叠 */
    const folds = await client.request("textDocument/foldingRange", { textDocument: { uri: symUri } });
    if (!Array.isArray(folds) || folds.length < 2) fail(`foldingRange 少于 2 段（got ${folds?.length}）`);
    if (!folds.every((f) => Number.isInteger(f.startLine) && f.endLine > f.startLine)) fail("foldingRange 行范围不合法");
    notes.push(`foldingRange OK（${folds.length} 段）`);

    /* foldingRange 扩展：import 块 / 多行块注释 / switch 的 case 分支 */
    const foldPath = join(work, "fold2.mortise");
    const foldUri = uriFor(foldPath);
    const foldText = [
        "package app;",
        "import mortise.io.stdio::*;",
        "import mortise.io.fs::*;",
        "",
        "/*",
        " * 多行块注释",
        " * 第二行",
        " */",
        "class K {",
        "    s32 f(s32 x) {",
        "        switch (x) {",
        "            case 1:",
        "                return 10;",
        "            case 2:",
        "                return 20;",
        "            default:",
        "                return 0;",
        "        }",
        "    }",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: foldUri, languageId: "mortise", version: 1, text: foldText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const folds2 = await client.request("textDocument/foldingRange", { textDocument: { uri: foldUri } });
    if (!Array.isArray(folds2) || !folds2.length) fail("foldingRange（扩展）未返回结果");
    const hasFold = (startLine, endLine, kind) =>
        (folds2 ?? []).some((f) => f.startLine === startLine && f.endLine === endLine && (!kind || f.kind === kind));
    if (!hasFold(1, 2, "imports")) fail(`foldingRange 缺 import 块折叠（1..2）`);
    if (!hasFold(4, 7, "comment")) fail(`foldingRange 缺块注释折叠（4..7）`);
    if (!hasFold(11, 12, "region")) fail(`foldingRange 缺 case 1 分支折叠（11..12）`);
    if (!hasFold(13, 14, "region")) fail(`foldingRange 缺 case 2 分支折叠（13..14）`);
    if (!hasFold(15, 16, "region")) fail(`foldingRange 缺 default 分支折叠（15..16）`);
    if (!hasFold(8, 19, "region")) fail(`foldingRange 缺类体折叠（8..19）`);
    notes.push("foldingRange 扩展 OK（import 块 / 块注释 / case 分支）");

    /* selectionRange：标识符 → 行 → 折叠块 → 整文档 */
    const sel = await client.request("textDocument/selectionRange", {
        textDocument: { uri: symUri },
        positions: [{ line: hlLine, character: hlCol }],
    });
    let selDepth = 0, selLast = null;
    for (let node = sel?.[0]; node; node = node.parent) { selDepth++; selLast = node.range; }
    if (!sel?.[0] || selDepth < 3) fail(`selectionRange 层数过少（${selDepth}）`);
    if (!selLast || selLast.start.line !== 0 || selLast.start.character !== 0) fail("selectionRange 最外层不是整文档");
    notes.push(`selectionRange OK（${selDepth} 层）`);

    /* documentFormatting：仅缩进/行尾空白；字符串与注释里的花括号不影响缩进 */
    const fmtPath = join(work, "fmt.mortise");
    const fmtUri = uriFor(fmtPath);
    const fmtBad = [
        "package app;",
        "s32 main() {",
        "s32 x = 1;",
        "   char[] s = \"{ not a block }\";",
        "   /* { comment brace */",
        "if (x > 0) {",
        "return x;",
        "}",
        " return 0;",
        "}",
        "",
    ].join("\n");
    const fmtWant = [
        "package app;",
        "s32 main() {",
        "    s32 x = 1;",
        "    char[] s = \"{ not a block }\";",
        "    /* { comment brace */",
        "    if (x > 0) {",
        "        return x;",
        "    }",
        "    return 0;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: fmtUri, languageId: "mortise", version: 1, text: fmtBad },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const fmtEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: fmtUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(fmtEdits) || !fmtEdits.length) fail("formatting 未返回编辑");
    if (fmtEdits[0].newText !== fmtWant) {
        fail(`formatting 输出不符：\n--- got ---\n${fmtEdits[0].newText}\n--- want ---\n${fmtWant}`);
    }
    notes.push("formatting OK（缩进规范化，字符串/注释花括号不影响）");

    /* 数组字面量 `new T[]{...}` 按字面量处理，不拆行（：按代码块处理会产出语法错误） */
    {
        const litPath = join(work, "fmt-arraylit.mortise");
        const litUri = uriFor(litPath);
        const litBad = [
            "package app;",
            "s32 main(){",
            "s32[] a=new s32[]{1,,9};",
            "s32[] b = new s32[]{1, 2, 3};",
            "s32[] e = new s32[]{};",
            "return 0;",
            "}",
            "",
        ].join("\n");
        const litWant = [
            "package app;",
            "s32 main() {",
            "    s32[] a = new s32[]{1,,9};",
            "    s32[] b = new s32[]{1, 2, 3};",
            "    s32[] e = new s32[]{};",
            "    return 0;",
            "}",
            "",
        ].join("\n");
        client.notify("textDocument/didOpen", {
            textDocument: { uri: litUri, languageId: "mortise", version: 1, text: litBad },
        });
        await new Promise((resolve) => setTimeout(resolve, 80));
        const litEdits = await client.request("textDocument/formatting", {
            textDocument: { uri: litUri },
            options: { tabSize: 4, insertSpaces: true },
        });
        if (!Array.isArray(litEdits) || !litEdits.length) fail("数组字面量的 formatting 未返回编辑");
        else if (litEdits[0].newText !== litWant)
            fail(`数组字面量格式化不符：\n--- got ---\n${litEdits[0].newText}\n--- want ---\n${litWant}`);
        /* 幂等：再格式化一次结果不变 */
        client.notify("textDocument/didChange", {
            textDocument: { uri: litUri, version: 2 },
            contentChanges: [{ text: litWant }],
        });
        await new Promise((resolve) => setTimeout(resolve, 80));
        const litAgain = await client.request("textDocument/formatting", {
            textDocument: { uri: litUri },
            options: { tabSize: 4, insertSpaces: true },
        });
        if (Array.isArray(litAgain) && litAgain.length && litAgain[0].newText !== litWant)
            fail(`数组字面量格式化不幂等：\n${litAgain[0].newText}`);
        if (problems.length === 0 || true) notes.push("formatting OK（数组字面量不拆行、填充糖空格保持、幂等）");
    }

    /* formatting 的行内空白规范化：括号/逗号/控制关键字/花括号 */
    const spPath = join(work, "fmt2.mortise");
    const spUri = uriFor(spPath);
    const spBad = ["s32 main(){", "s32  x=1;", "   if( x>0 ){", "return  x ;", "}", "}", ""].join("\n");
    const spWant = ["s32 main() {", "    s32 x = 1;", "    if (x > 0) {", "        return x;", "    }", "}", ""].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: spUri, languageId: "mortise", version: 1, text: spBad },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const spEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: spUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(spEdits) || !spEdits.length) fail("formatting（空白规范化）未返回编辑");
    if (spEdits[0].newText !== spWant) {
        fail(`formatting 空白规范化输出不符：\n--- got ---\n${spEdits[0].newText}\n--- want ---\n${spWant}`);
    }
    notes.push("formatting spacing OK（括号/逗号/控制关键字/花括号空白规范化）");

    /* formatting rangeFormatting：选区按行格式化（按行起始花括号深度补缩进；幂等） */
    const rgPath = join(work, "fmt-range.mortise");
    const rgUri = uriFor(rgPath);
    const rgText = [
        "package app;",
        "s32 f() {",
        "s32 x = 1;",
        "if (x > 0) {",
        "s32 y = 2;",
        "}",
        "return 0;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: rgUri, languageId: "mortise", version: 1, text: rgText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const rgRange = { start: { line: 2, character: 0 }, end: { line: 5, character: 0 } };
    const rgEdits = await client.request("textDocument/rangeFormatting", {
        textDocument: { uri: rgUri },
        range: rgRange,
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(rgEdits) || !rgEdits.length) fail("rangeFormatting 未返回编辑");
    const rgEdit = rgEdits?.[0];
    const rgWantText = [
        "    s32 x = 1;",
        "    if (x > 0) {",
        "        s32 y = 2;",
        "    }",
        "",
    ].join("\n");
    if (rgEdit?.newText !== rgWantText || rgEdit?.range?.start?.line !== 2 || rgEdit?.range?.end?.line !== 6) {
        fail(`rangeFormatting 输出不符（got ${JSON.stringify(rgEdit)?.slice(0, 220)}）`);
    }
    const rgApplied = [
        "package app;",
        "s32 f() {",
        "    s32 x = 1;",
        "    if (x > 0) {",
        "        s32 y = 2;",
        "    }",
        "return 0;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didChange", {
        textDocument: { uri: rgUri, version: 2 },
        contentChanges: [{ text: rgApplied }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const rgAgain = await client.request("textDocument/rangeFormatting", {
        textDocument: { uri: rgUri },
        range: rgRange,
        options: { tabSize: 4, insertSpaces: true },
    });
    if (rgAgain !== null) fail("rangeFormatting 已格式化后仍返回编辑（不幂等）");
    notes.push("formatting range OK（选区按行格式化 / 幂等）");

    /* formatting onTypeFormatting：回车自动缩进（按块深度；case 体多一层）、键入 } 回外层 */
    const otfPath = join(work, "fmt-ontype.mortise");
    const otfUri = uriFor(otfPath);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: otfUri, languageId: "mortise", version: 1, text: "package app;\n" },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const otfAsk = async (text, version, line, character, ch) => {
        client.notify("textDocument/didChange", {
            textDocument: { uri: otfUri, version },
            contentChanges: [{ text }],
        });
        await new Promise((resolve) => setTimeout(resolve, 80));
        return client.request("textDocument/onTypeFormatting", {
            textDocument: { uri: otfUri },
            position: { line, character },
            ch,
            options: { tabSize: 4, insertSpaces: true },
        });
    };
    /* 函数体开括号后回车：新行 4 空格（深度已含 `{`，不再额外加一层） */
    const otf1 = await otfAsk("package app;\ns32 f() {\n\n}\n", 2, 2, 0, "\n");
    if (!Array.isArray(otf1) || otf1.length !== 1 || otf1[0].newText !== "    "
        || otf1[0].range?.start?.line !== 2 || otf1[0].range?.start?.character !== 0
        || otf1[0].range?.end?.character !== 0) {
        fail(`onTypeFormatting 函数体缩进不符（got ${JSON.stringify(otf1)?.slice(0, 200)}）`);
    }
    /* 嵌套块（两层）：8 空格 */
    const otf2 = await otfAsk("package app;\ns32 f(s32 x) {\n    if (x > 0) {\n\n}\n", 3, 3, 0, "\n");
    if (!Array.isArray(otf2) || otf2[0]?.newText !== "        ") fail(`onTypeFormatting 嵌套缩进不符（got ${JSON.stringify(otf2)?.slice(0, 160)}）`);
    /* case 标签后回车：标签体多一层（switch 深度 2 + 1 = 12 空格） */
    const otf3 = await otfAsk("package app;\ns32 f(s32 x) {\n    switch (x) {\n    case 1:\n\n}\n", 4, 4, 0, "\n");
    if (!Array.isArray(otf3) || otf3[0]?.newText !== "            ") fail(`onTypeFormatting case 缩进不符（got ${JSON.stringify(otf3)?.slice(0, 160)}）`);
    /* 键入 `}` 回外层（if 内 → 4 空格） */
    const otf4 = await otfAsk("package app;\ns32 f() {\n    if (x) {\n}\n", 5, 3, 1, "}");
    if (!Array.isArray(otf4) || otf4[0]?.newText !== "    ") fail(`onTypeFormatting 收尾大括号缩进不符（got ${JSON.stringify(otf4)?.slice(0, 160)}）`);
    /* 已正确缩进 → 无编辑 */
    const otf5 = await otfAsk("package app;\ns32 f() {\n    \n}\n", 6, 2, 4, "\n");
    if (!Array.isArray(otf5) || otf5.length !== 0) fail(`onTypeFormatting 已正确缩进仍返回编辑（got ${JSON.stringify(otf5)?.slice(0, 160)}）`);
    notes.push("formatting onTypeFormatting OK（回车自动缩进 / case 多一层 / } 回外层）");

    /* formatting 语句重排：一行多语句/块拆成多行；注释与字符串内容保留；幂等 */
    const rfPath = join(work, "fmt3.mortise");
    const rfUri = uriFor(rfPath);
    const rfBad = "s32 main(){ s32 a=1; s32 b=2; /* keep { comment */ if( a<b ){ return b; } return a; }\n";
    const rfWant = [
        "s32 main() {",
        "    s32 a = 1;",
        "    s32 b = 2; /* keep { comment */",
        "    if (a < b) {",
        "        return b;",
        "    }",
        "    return a;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: rfUri, languageId: "mortise", version: 1, text: rfBad },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const rfEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: rfUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(rfEdits) || !rfEdits.length) fail("formatting（语句重排）未返回编辑");
    if (rfEdits[0].newText !== rfWant) {
        fail(`formatting 语句重排输出不符：\n--- got ---\n${rfEdits[0].newText}\n--- want ---\n${rfWant}`);
    }
    /* 幂等：对格式化结果再格式化应无变化（服务器返回 null） */
    client.notify("textDocument/didChange", {
        textDocument: { uri: rfUri, version: 2 },
        contentChanges: [{ text: rfWant }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const rfAgain = await client.request("textDocument/formatting", {
        textDocument: { uri: rfUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (rfAgain !== null) fail("formatting 不幂等（第二次仍返回编辑）");
    notes.push("formatting reflow OK（多语句拆行/注释保留/幂等）");

    /* formatting switch/case：case 标签在 switch 体内一级，case 体再进一级 */
    const swPath = join(work, "fmt4.mortise");
    const swUri = uriFor(swPath);
    const swText = "s32 f(s32 x){ switch(x){ case 1: return 2; case 2: return 3; default: return 0; } }\n";
    const swWant = [
        "s32 f(s32 x) {",
        "    switch (x) {",
        "        case 1:",
        "            return 2;",
        "        case 2:",
        "            return 3;",
        "        default:",
        "            return 0;",
        "    }",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: swUri, languageId: "mortise", version: 1, text: swText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const swEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: swUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(swEdits) || !swEdits.length) fail("formatting（switch/case）未返回编辑");
    if (swEdits[0].newText !== swWant) {
        fail(`formatting switch/case 输出不符：\n--- got ---\n${swEdits[0].newText}\n--- want ---\n${swWant}`);
    }
    notes.push("formatting switch/case OK（case 标签与体缩进）");

    /* formatting alignCaseValues：开启时同一 switch 内 case 值列右对齐；关闭时保持单空格现状 */
    client.notify("workspace/didChangeConfiguration", {
        settings: { mortise: { formatting: { lineWidth: 0, alignCaseValues: true } } },
    });
    await new Promise((resolve) => setTimeout(resolve, 120));
    const acPath = join(work, "fmt9.mortise");
    const acUri = uriFor(acPath);
    const acText = "s32 f(s32 x){ switch(x){ case 1: return 1; case 10: return 2; case 100: return 3; default: return 0; } }\n";
    const acWantOff = [
        "s32 f(s32 x) {",
        "    switch (x) {",
        "        case 1:",
        "            return 1;",
        "        case 10:",
        "            return 2;",
        "        case 100:",
        "            return 3;",
        "        default:",
        "            return 0;",
        "    }",
        "}",
        "",
    ].join("\n");
    const acWantOn = [
        "s32 f(s32 x) {",
        "    switch (x) {",
        "        case   1:",
        "            return 1;",
        "        case  10:",
        "            return 2;",
        "        case 100:",
        "            return 3;",
        "        default:",
        "            return 0;",
        "    }",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: acUri, languageId: "mortise", version: 1, text: acText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const acEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: acUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(acEdits) || !acEdits.length) fail("formatting（alignCaseValues）未返回编辑");
    if (acEdits[0]?.newText !== acWantOn) {
        fail(`formatting alignCaseValues 开启输出不符：\n--- got ---\n${acEdits[0]?.newText}\n--- want ---\n${acWantOn}`);
    }
    /* 幂等：对已对齐结果再格式化应无变化（服务器返回 null） */
    client.notify("textDocument/didChange", {
        textDocument: { uri: acUri, version: 2 },
        contentChanges: [{ text: acWantOn }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const acAgain = await client.request("textDocument/formatting", {
        textDocument: { uri: acUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (acAgain !== null) fail("formatting alignCaseValues 不幂等（第二次仍返回编辑）");
    notes.push("formatting alignCaseValues 开 OK（case 值列右对齐/幂等）");

    /* 关闭 alignCaseValues：恢复单空格现状 */
    client.notify("workspace/didChangeConfiguration", {
        settings: { mortise: { formatting: { lineWidth: 0, alignCaseValues: false } } },
    });
    await new Promise((resolve) => setTimeout(resolve, 120));
    client.notify("textDocument/didChange", {
        textDocument: { uri: acUri, version: 3 },
        contentChanges: [{ text: acText }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const acOffEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: acUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(acOffEdits) || !acOffEdits.length) fail("formatting（alignCaseValues 关闭）未返回编辑");
    if (acOffEdits[0]?.newText !== acWantOff) {
        fail(`formatting alignCaseValues 关闭输出不符：\n--- got ---\n${acOffEdits[0]?.newText}\n--- want ---\n${acWantOff}`);
    }
    notes.push("formatting alignCaseValues 关 OK（保持单空格现状）");

    /* formatting 运算符空格：二元加空格、一元/关键字后的符号不拆、泛型实参不拆 */
    const opPath = join(work, "fmt5.mortise");
    const opUri = uriFor(opPath);
    const opText = "class Box<T> implements I<s32> { public T& v; }\ns32 g(s32 a,s32 b){ s32 x=a+b*2; if(x>=8&&a!=b){ return x-1; } if(a<b){ return -1; } return 0; }\n";
    const opWant = [
        "class Box<T> implements I<s32> {",
        "    public T& v;",
        "}",
        "s32 g(s32 a, s32 b) {",
        "    s32 x = a + b*2;",
        "    if (x >= 8 && a != b) {",
        "        return x - 1;",
        "    }",
        "    if (a < b) {",
        "        return -1;",
        "    }",
        "    return 0;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: opUri, languageId: "mortise", version: 1, text: opText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const opEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: opUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(opEdits) || !opEdits.length) fail("formatting（运算符）未返回编辑");
    if (opEdits[0].newText !== opWant) {
        fail(`formatting 运算符输出不符：\n--- got ---\n${opEdits[0].newText}\n--- want ---\n${opWant}`);
    }
    notes.push("formatting operators OK（二元空格/一元/泛型实参不拆）");

    /* formatting lineWidth：配置后长实参列表折行（仅顶层逗号；幂等） */
    client.notify("workspace/didChangeConfiguration", { settings: { mortise: { formatting: { lineWidth: 60 } } } });
    await new Promise((resolve) => setTimeout(resolve, 120));
    const wlPath = join(work, "fmt6.mortise");
    const wlUri = uriFor(wlPath);
    const wlText = "s32 main(){ s32 r=addThreeNumbers(111111, 222222, 333333, 444444, 555555, 666666); return r; }\n";
    const wlWant = [
        "s32 main() {",
        "    s32 r = addThreeNumbers(",
        "        111111,",
        "        222222,",
        "        333333,",
        "        444444,",
        "        555555,",
        "        666666",
        "    );",
        "    return r;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: wlUri, languageId: "mortise", version: 1, text: wlText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const wlEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: wlUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(wlEdits) || !wlEdits.length) fail("formatting（lineWidth）未返回编辑");
    if (wlEdits[0].newText !== wlWant) {
        fail(`formatting lineWidth 输出不符：\n--- got ---\n${wlEdits[0].newText}\n--- want ---\n${wlWant}`);
    }
    client.notify("textDocument/didChange", {
        textDocument: { uri: wlUri, version: 2 },
        contentChanges: [{ text: wlWant }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const wlAgain = await client.request("textDocument/formatting", {
        textDocument: { uri: wlUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (wlAgain !== null) fail("formatting lineWidth 不幂等（第二次仍返回编辑）");
    notes.push("formatting lineWidth OK（长实参列表折行/幂等）");

    /* formatting lineWidth：长二元表达式折行（续行以运算符开头、缩进 +1，幂等） */
    const bwPath = join(work, "fmt7.mortise");
    const bwUri = uriFor(bwPath);
    const bwText = "s32 main(){ s32 v=1000 + 2000 + 3000 + 4000 + 5000 + 6000 + 7000 + 8000 + 9000 + 10000 + 11000; return v; }\n";
    const bwWant = [
        "s32 main() {",
        "    s32 v = 1000 + 2000 + 3000 + 4000 + 5000 + 6000",
        "        + 7000 + 8000 + 9000 + 10000 + 11000;",
        "    return v;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: bwUri, languageId: "mortise", version: 1, text: bwText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const bwEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: bwUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(bwEdits) || !bwEdits.length) fail("formatting（二元表达式折行）未返回编辑");
    if (bwEdits[0].newText !== bwWant) {
        fail(`formatting 二元表达式折行输出不符：\n--- got ---\n${bwEdits[0].newText}\n--- want ---\n${bwWant}`);
    }
    client.notify("textDocument/didChange", {
        textDocument: { uri: bwUri, version: 2 },
        contentChanges: [{ text: bwWant }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const bwAgain = await client.request("textDocument/formatting", {
        textDocument: { uri: bwUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (bwAgain !== null) fail("formatting 二元表达式折行不幂等");
    notes.push("formatting binary expr OK（长二元表达式折行/幂等）");

    /* formatting lineWidth：控制条件折行（`if` 条件在顶层二元运算符前断行；续行以运算符开头、
     * 缩进 +2 级；幂等） */
    client.notify("workspace/didChangeConfiguration", { settings: { mortise: { formatting: { lineWidth: 40 } } } });
    await new Promise((resolve) => setTimeout(resolve, 120));
    const condPath = join(work, "fmt10.mortise");
    const condUri = uriFor(condPath);
    const condText =
        "s32 f(s32 a, s32 b){ if (aaaa1111&&bbbb2222&&cccc3333&&dddd4444&&eeee5555) { return 1; } return 0; }\n";
    const condWant = [
        "s32 f(s32 a, s32 b) {",
        "    if (aaaa1111 && bbbb2222 && cccc3333",
        "            && dddd4444 && eeee5555) {",
        "        return 1;",
        "    }",
        "    return 0;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: condUri, languageId: "mortise", version: 1, text: condText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const condEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: condUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(condEdits) || !condEdits.length) fail("formatting（控制条件折行）未返回编辑");
    if (condEdits[0]?.newText !== condWant) {
        fail(`formatting 控制条件折行输出不符：\n--- got ---\n${condEdits[0]?.newText}\n--- want ---\n${condWant}`);
    }
    client.notify("textDocument/didChange", {
        textDocument: { uri: condUri, version: 2 },
        contentChanges: [{ text: condWant }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const condAgain = await client.request("textDocument/formatting", {
        textDocument: { uri: condUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (condAgain !== null) fail("formatting 控制条件折行不幂等");
    notes.push("formatting 控制条件折行 OK（if 条件顶层运算符断行/幂等）");

    /* formatting lineWidth：`for` 子句折行（顶层 `;` 后断行；续行 +1 级；幂等） */
    const forPath = join(work, "fmt11.mortise");
    const forUri = uriFor(forPath);
    const forText =
        "s32 g(){ for (s32 i = 0; i < someLongLimitName + 100; i = i + 1) { s32 x = i; } return 0; }\n";
    const forWant = [
        "s32 g() {",
        "    for (s32 i = 0;",
        "        i < someLongLimitName + 100;",
        "        i = i + 1) {",
        "        s32 x = i;",
        "    }",
        "    return 0;",
        "}",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: forUri, languageId: "mortise", version: 1, text: forText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const forEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: forUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(forEdits) || !forEdits.length) fail("formatting（for 子句折行）未返回编辑");
    if (forEdits[0]?.newText !== forWant) {
        fail(`formatting for 子句折行输出不符：\n--- got ---\n${forEdits[0]?.newText}\n--- want ---\n${forWant}`);
    }
    client.notify("textDocument/didChange", {
        textDocument: { uri: forUri, version: 2 },
        contentChanges: [{ text: forWant }],
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const forAgain = await client.request("textDocument/formatting", {
        textDocument: { uri: forUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (forAgain !== null) fail("formatting for 子句折行不幂等");
    notes.push("formatting for 子句折行 OK（顶层 `;` 后断行/幂等）");

    client.notify("workspace/didChangeConfiguration", { settings: { mortise: { formatting: { lineWidth: 0 } } } });
    await new Promise((resolve) => setTimeout(resolve, 120));

    /* formatting 跨行块注释：结束行不应被当作表达式续行（下一条语句多缩进一级） */
    const bcPath = join(work, "fmt8.mortise");
    const bcUri = uriFor(bcPath);
    const bcText = "s32 main() {\n/* line1\n   line2 */\n    return 0;\n}\n";
    const bcWant = ["s32 main() {", "    /* line1", "    line2 */", "    return 0;", "}", ""].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: bcUri, languageId: "mortise", version: 1, text: bcText },
    });
    await new Promise((resolve) => setTimeout(resolve, 80));
    const bcEdits = await client.request("textDocument/formatting", {
        textDocument: { uri: bcUri },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(bcEdits) || !bcEdits.length) fail("formatting（跨行块注释）未返回编辑");
    if (bcEdits[0].newText !== bcWant) {
        fail(`formatting 跨行块注释输出不符：\n--- got ---\n${bcEdits[0].newText}\n--- want ---\n${bcWant}`);
    }
    notes.push("formatting 跨行块注释 OK（结束行不误判断行）");

    /* codeAction：未定义函数 → 拼写建议（编辑距离 ≤2） */
    const fixPath = join(work, "fix.mortise");
    const fixUri = uriFor(fixPath);
    const fixText = ["package app;", "s32 helper(s32 x) { return x + 1; }", "s32 main() { return hepler(2); }", ""].join("\n");
    const fixWait = waitForDiagnostics(client, fixUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: fixUri, languageId: "mortise", version: 1, text: fixText },
    });
    const fixDiagMsg = await fixWait;
    const fixErrors = fixDiagMsg.params?.diagnostics ?? [];
    const fixErr = fixErrors.find((d) => d.severity === 1 && /undefined function 'hepler'/.test(d.message ?? ""));
    if (!fixErr) fail(`codeAction 用例未产生 undefined function 诊断（got ${JSON.stringify(fixErrors).slice(0, 200)}）`);
    const actions = await client.request("textDocument/codeAction", {
        textDocument: { uri: fixUri },
        range: fixErr.range,
        context: { diagnostics: [fixErr] },
    });
    const fixAction = (actions ?? []).find((a) => String(a.title).includes("helper"));
    if (!fixAction) fail("codeAction 未提供 'helper' 拼写建议");
    const fixEdit = fixAction.edit?.changes?.[fixUri]?.[0];
    if (!fixEdit || fixEdit.newText !== "helper") fail("codeAction 的替换文本不对");
    notes.push(`codeAction OK（${fixAction.title}）`);

    /* codeAction：未定义函数但在工作区库单元里有声明 → 添加 import */
    const imPath = join(work, "importfix.mortise");
    const imUri = uriFor(imPath);
    const imText = ["package app;", "", "s32 main() { return mlibTwice(2); }", ""].join("\n");
    const imWait = waitForDiagnostics(client, imUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: imUri, languageId: "mortise", version: 1, text: imText },
    });
    const imDiag = await imWait;
    const imErr = (imDiag.params?.diagnostics ?? []).find((d) => d.severity === 1 && /undefined function 'mlibTwice'/.test(d.message ?? ""));
    if (!imErr) fail(`import 修复用例未产生 undefined function 'mlibTwice' 诊断（got ${JSON.stringify(imDiag.params?.diagnostics)?.slice(0, 200)}）`);
    else {
        const imActions = await client.request("textDocument/codeAction", {
            textDocument: { uri: imUri },
            range: imErr.range,
            context: { diagnostics: [imErr] },
        });
        const imAction = (imActions ?? []).find((a) => String(a.title).startsWith("添加 import"));
        if (!imAction) fail("codeAction 未提供添加 import 的修复");
        const imEdit = imAction?.edit?.changes?.[imUri]?.[0];
        if (!imEdit || imEdit.newText !== "import ws.mlib::*;\n" || imEdit.range?.start?.line !== 1) {
            fail(`添加 import 编辑不对：${JSON.stringify(imEdit)}`);
        } else {
            /* 应用编辑 → 诊断应消失（无编译错误） */
            const lines = imText.split("\n");
            lines.splice(1, 0, "import ws.mlib::*;");
            const imFixed = lines.join("\n");
            const imWait2 = waitForDiagnostics(client, imUri);
            client.notify("textDocument/didChange", {
                textDocument: { uri: imUri, version: 2 },
                contentChanges: [{ text: imFixed }],
            });
            const imDiag2 = await imWait2;
            const stillErr = (imDiag2.params?.diagnostics ?? []).find((d) => d.severity === 1);
            if (stillErr) fail(`应用 import 修复后仍有错误：${stillErr.message}`);
            else notes.push(`codeAction 添加 import OK（${imAction.title}）`);
        }
    }

    /* codeAction 删除未使用 import：运行时打开 --warnings，再恢复 */
    client.notify("workspace/didChangeConfiguration", { settings: { mortise: { args: ["--warnings"] } } });
    await new Promise((resolve) => setTimeout(resolve, 250));
    const unPath = join(work, "unused.mortise");
    const unUri = uriFor(unPath);
    const unText = ["package app;", "import ws.mlib::*;", "", "s32 main() { return 0; }", ""].join("\n");
    const unWait = waitForDiagnostics(client, unUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: unUri, languageId: "mortise", version: 1, text: unText },
    });
    const unDiag = await unWait;
    const unWarnings = (unDiag.params?.diagnostics ?? []).filter((d) => d.severity === 2 && /unused import/.test(d.message ?? ""));
    if (!unWarnings.length) fail(`未产生 unused import 警告（got ${JSON.stringify(unDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const unActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: unUri },
        range: unWarnings[0].range,
        context: { diagnostics: [unWarnings[0]] },
    });
    const unAction = (unActions ?? []).find((a) => String(a.title).includes("未使用"));
    if (!unAction) fail("codeAction 未提供删除未使用 import 的修复");
    const unEdit = unAction.edit?.changes?.[unUri]?.[0];
    if (!unEdit || unEdit.range?.start?.line !== 1 || unEdit.newText !== "") fail("删除未使用 import 的编辑范围不对");
    notes.push(`codeAction 删除未使用 import OK（${unAction.title}）`);

    /* codeAction：批量删除全部未使用 import（两行以上时出现一条动作） */
    {
        const ubPath = join(work, "unusedbatch.mortise");
        const ubUri = uriFor(ubPath);
        const ubText = ["package app;", "import ws.mlib::*;", "import ws.mlib::*;", "", "s32 main() { return 0; }", ""].join("\n");
        const ubWait = waitForDiagnostics(client, ubUri);
        client.notify("textDocument/didOpen", {
            textDocument: { uri: ubUri, languageId: "mortise", version: 1, text: ubText },
        });
        const ubDiag = await ubWait;
        const ubWarnings = (ubDiag.params?.diagnostics ?? []).filter((d) => d.severity === 2 && /unused import/.test(d.message ?? ""));
        if (ubWarnings.length < 2) fail(`批量删除 import 用例未产生 2 条警告（got ${JSON.stringify(ubDiag.params?.diagnostics)?.slice(0, 200)}）`);
        const ubActions = await client.request("textDocument/codeAction", {
            textDocument: { uri: ubUri },
            range: ubWarnings[0].range,
            context: { diagnostics: ubWarnings },
        });
        const ubAction = (ubActions ?? []).find((a) => String(a.title).startsWith("删除全部未使用的 import"));
        const ubEdits = ubAction?.edit?.changes?.[ubUri] ?? [];
        if (!ubAction || ubEdits.length !== 2 || ubEdits.some((e) => e.newText !== "")) {
            fail(`批量删除 import 动作不对（got ${JSON.stringify(ubAction)?.slice(0, 200)}）`);
        } else {
            const lines = ubText.split("\n");
            const del = ubEdits.map((e) => e.range.start.line).sort((a, b) => b - a);
            for (const line of del) lines.splice(line, 1);
            const ubFixed = lines.join("\n");
            const ubWait2 = waitForDiagnostics(client, ubUri);
            client.notify("textDocument/didChange", {
                textDocument: { uri: ubUri, version: 2 },
                contentChanges: [{ text: ubFixed }],
            });
            const ubDiag2 = await ubWait2;
            const ubLeft = (ubDiag2.params?.diagnostics ?? []).filter((d) => /unused import/.test(d.message ?? ""));
            if (ubLeft.length) fail(`批量删除后仍有 ${ubLeft.length} 条 unused import 警告`);
            else notes.push(`codeAction 批量删除未使用 import OK（${ubAction.title}）`);
        }
    }

    /* codeAction 跨文件批量删除工作区全部未使用 import：一次动作返回两个文件的 WorkspaceEdit */
    {
        /* 先把前面用例留下的 unused.mortise 清干净，避免影响工作区扫描结果 */
        const unCleanWait = waitForDiagnostics(client, unUri);
        client.notify("textDocument/didChange", {
            textDocument: { uri: unUri, version: 2 },
            contentChanges: [{ text: ["package app;", "", "s32 main() { return 0; }", ""].join("\n") }],
        });
        await unCleanWait.catch(() => null);

        const uwPathA = join(work, "unusedwsA.mortise");
        const uwUriA = uriFor(uwPathA);
        const uwPathB = join(work, "unusedwsB.mortise");
        const uwUriB = uriFor(uwPathB);
        const uwLinesA = ["package app;", "import ws.mlib::*;", "", "s32 main() { return 0; }", ""];
        const uwLinesB = ["package app;", "import ws.mlib::*;", "", "s32 f() { return 1; }", ""];
        /* 工作区扫描只覆盖**磁盘上的**工作区文件（打开中的文档用内存文本），所以两个文件都要落到磁盘 */
        writeFileSync(uwPathA, uwLinesA.join("\n"));
        writeFileSync(uwPathB, uwLinesB.join("\n"));
        const uwWaitA = waitForDiagnostics(client, uwUriA);
        client.notify("textDocument/didOpen", {
            textDocument: { uri: uwUriA, languageId: "mortise", version: 1, text: uwLinesA.join("\n") },
        });
        const uwDiagA = await uwWaitA;
        const uwWaitB = waitForDiagnostics(client, uwUriB);
        client.notify("textDocument/didOpen", {
            textDocument: { uri: uwUriB, languageId: "mortise", version: 1, text: uwLinesB.join("\n") },
        });
        await uwWaitB;
        const uwWarnA = (uwDiagA.params?.diagnostics ?? [])
            .filter((d) => d.severity === 2 && /unused import/.test(d.message ?? ""));
        if (!uwWarnA.length) fail(`跨文件批量清理用例：A 未产生 unused import 警告（got ${JSON.stringify(uwDiagA.params?.diagnostics)?.slice(0, 200)}）`);

        const uwActions = await client.request("textDocument/codeAction", {
            textDocument: { uri: uwUriA },
            range: uwWarnA[0]?.range ?? { start: { line: 1, character: 0 }, end: { line: 1, character: 1 } },
            context: { diagnostics: uwWarnA },
        });
        const uwAction = (uwActions ?? []).find((a) => String(a.title).startsWith("删除工作区全部未使用的 import"));
        if (!uwAction) fail(`未提供跨文件批量删除未使用 import 动作（got ${(uwActions ?? []).map((a) => a.title).join(",")}）`);
        const uwChanges = uwAction?.edit?.changes ?? {};
        const uwUris = Object.keys(uwChanges);
        if (uwUris.length !== 2 || !uwUris.includes(uwUriA) || !uwUris.includes(uwUriB)) {
            fail(`跨文件批量删除应覆盖 2 个文件（got ${uwUris.map((u) => u.split("/").pop()).join(",")}）`);
        }
        for (const [wantUri, label] of [[uwUriA, "A"], [uwUriB, "B"]]) {
            const edits = uwChanges[wantUri] ?? [];
            const edit = edits[0];
            if (edits.length !== 1 || !edit || edit.newText !== "" ||
                edit.range?.start?.line !== 1 || edit.range?.start?.character !== 0 ||
                edit.range?.end?.line !== 2 || edit.range?.end?.character !== 0) {
                fail(`跨文件批量删除 ${label} 的编辑范围不精确（got ${JSON.stringify(edits)?.slice(0, 200)}）`);
            }
        }
        /* 应用两处编辑 → 两份文档的 unused import 警告都应消失 */
        for (const [uri, lines] of [[uwUriA, uwLinesA], [uwUriB, uwLinesB]]) {
            const fixedLines = lines.slice();
            fixedLines.splice(1, 1);
            const fixedWait = waitForDiagnostics(client, uri);
            client.notify("textDocument/didChange", {
                textDocument: { uri, version: 2 },
                contentChanges: [{ text: fixedLines.join("\n") }],
            });
            const fixedDiag = await fixedWait;
            const left = (fixedDiag.params?.diagnostics ?? []).filter((d) => /unused import/.test(d.message ?? ""));
            if (left.length) fail(`应用跨文件批量删除后仍有 ${left.length} 条 unused import 警告`);
        }
        notes.push(`codeAction 跨文件批量删除未使用 import OK（${uwAction?.title ?? "?"}）`);

        /* 工作区已没有未使用 import 时不应再提供该动作（当前文档也没有警告 → 不扫描） */
        const uwCleanActions = await client.request("textDocument/codeAction", {
            textDocument: { uri: uwUriA },
            range: { start: { line: 1, character: 0 }, end: { line: 1, character: 1 } },
            context: { diagnostics: [] },
        });
        if ((uwCleanActions ?? []).some((a) => String(a.title).startsWith("删除工作区全部未使用的 import"))) {
            fail("工作区没有未使用 import 时仍提供跨文件清理动作");
        }
        notes.push("codeAction 跨文件批量删除未使用 import OK（工作区无剩余时返回空）");
    }

    /* codeAction 未使用变量 → 重命名为 `_name`（诊断范围已指向变量名） */
    const uvPath = join(work, "unusedvar.mortise");
    const uvUri = uriFor(uvPath);
    const uvText = ["package app;", "s32 main() { s32 z = 1; return 0; }", ""].join("\n");
    const uvWait = waitForDiagnostics(client, uvUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: uvUri, languageId: "mortise", version: 1, text: uvText },
    });
    const uvDiag = await uvWait;
    const uvWarn = (uvDiag.params?.diagnostics ?? []).find((d) => /unused variable 'z'/.test(d.message ?? ""));
    if (!uvWarn) fail(`未产生 unused variable 警告（got ${JSON.stringify(uvDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const uvActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: uvUri },
        range: uvWarn.range,
        context: { diagnostics: [uvWarn] },
    });
    const uvAction = (uvActions ?? []).find((a) => String(a.title).includes("重命名"));
    if (!uvAction) fail("codeAction 未提供未使用变量重命名修复");
    const uvEdit = uvAction.edit?.changes?.[uvUri]?.[0];
    const uvCol = uvText.split("\n")[1].indexOf("z");
    if (!uvEdit || uvEdit.newText !== "_z" || uvEdit.range?.start?.line !== 1 || uvEdit.range?.start?.character !== uvCol) {
        fail(`未使用变量重命名编辑不对（got ${JSON.stringify(uvEdit)?.slice(0, 160)}，col 期望 ${uvCol}）`);
    }
    notes.push(`codeAction 未使用变量重命名 OK（${uvAction.title}）`);

    /* codeAction 未使用形参 → 重命名为 `_name` */
    const upPath = join(work, "unusedparam.mortise");
    const upUri = uriFor(upPath);
    const upText = ["package app;", "s32 f(s32 unused) { return 0; }", "s32 main() { return f(1); }", ""].join("\n");
    const upWait = waitForDiagnostics(client, upUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: upUri, languageId: "mortise", version: 1, text: upText },
    });
    const upDiag = await upWait;
    const upWarn = (upDiag.params?.diagnostics ?? []).find((d) => /unused parameter 'unused'/.test(d.message ?? ""));
    if (!upWarn) fail(`未产生 unused parameter 警告（got ${JSON.stringify(upDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const upActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: upUri },
        range: upWarn.range,
        context: { diagnostics: [upWarn] },
    });
    const upAction = (upActions ?? []).find((a) => String(a.title).includes("重命名"));
    if (!upAction) fail("codeAction 未提供未使用形参重命名修复");
    const upEdit = upAction.edit?.changes?.[upUri]?.[0];
    const upCol = upText.split("\n")[1].indexOf("unused");
    if (!upEdit || upEdit.newText !== "_unused" || upEdit.range?.start?.line !== 1 || upEdit.range?.start?.character !== upCol) {
        fail(`未使用形参重命名编辑不对（got ${JSON.stringify(upEdit)?.slice(0, 160)}，col 期望 ${upCol}）`);
    }
    notes.push(`codeAction 未使用形参重命名 OK（${upAction.title}）`);

    /* codeAction 未使用私有字段 → 删除整行（安全条件：单行声明且名字在全文只出现一次） */
    const pfPath = join(work, "unusedfield.mortise");
    const pfUri = uriFor(pfPath);
    const pfText = [
        "package app;",
        "class C {",
        "    private s32 unusedField;",
        "    public s32 used;",
        "    public C() { this.used = 0; }",
        "}",
        "s32 main() { C c = new C(); return c.used; }",
        "",
    ].join("\n");
    const pfWait = waitForDiagnostics(client, pfUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: pfUri, languageId: "mortise", version: 1, text: pfText },
    });
    const pfDiag = await pfWait;
    const pfWarn = (pfDiag.params?.diagnostics ?? []).find((d) => /private field 'C\.unusedField' is never used/.test(d.message ?? ""));
    if (!pfWarn) fail(`未产生 unused private field 警告（got ${JSON.stringify(pfDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const pfActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: pfUri },
        range: pfWarn.range,
        context: { diagnostics: [pfWarn] },
    });
    const pfAction = (pfActions ?? []).find((a) => String(a.title).includes("删除未使用的私有字段"));
    if (!pfAction) fail("codeAction 未提供删除未使用私有字段的修复");
    const pfEdit = pfAction.edit?.changes?.[pfUri]?.[0];
    if (!pfEdit || pfEdit.newText !== "" || pfEdit.range?.start?.line !== 2 || pfEdit.range?.end?.line !== 3) {
        fail(`删除未使用私有字段的编辑范围不对（got ${JSON.stringify(pfEdit)?.slice(0, 160)}）`);
    }
    const pfRename = (pfActions ?? []).find((a) => String(a.title).includes("重命名"));
    const pfRenameEdit = pfRename?.edit?.changes?.[pfUri]?.[0];
    if (!pfRenameEdit || pfRenameEdit.newText !== "_unusedField" || pfRenameEdit.range?.start?.line !== 2) {
        fail(`私有字段重命名编辑不对（got ${JSON.stringify(pfRenameEdit)?.slice(0, 160)}）`);
    }
    notes.push(`codeAction 删除未使用私有字段 OK（${pfAction.title}）`);

    /* codeAction 未使用私有方法 → 删除整个方法（单行方法体；名字全文只出现一次） */
    const pmPath = join(work, "unusedmethod.mortise");
    const pmUri = uriFor(pmPath);
    const pmText = [
        "package app;",
        "class C {",
        "    private s32 unusedM() { return 1; }",
        "    public C() { }",
        "}",
        "s32 main() { C c = new C(); return 0; }",
        "",
    ].join("\n");
    const pmWait = waitForDiagnostics(client, pmUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: pmUri, languageId: "mortise", version: 1, text: pmText },
    });
    const pmDiag = await pmWait;
    const pmWarn = (pmDiag.params?.diagnostics ?? []).find((d) => /private method 'C\.unusedM' is never used/.test(d.message ?? ""));
    if (!pmWarn) fail(`未产生 unused private method 警告（got ${JSON.stringify(pmDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const pmActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: pmUri },
        range: pmWarn.range,
        context: { diagnostics: [pmWarn] },
    });
    const pmAction = (pmActions ?? []).find((a) => String(a.title).includes("删除未使用的私有方法"));
    if (!pmAction) fail("codeAction 未提供删除未使用私有方法的修复");
    const pmEdit = pmAction.edit?.changes?.[pmUri]?.[0];
    if (!pmEdit || pmEdit.newText !== "" || pmEdit.range?.start?.line !== 2 || pmEdit.range?.end?.line !== 3) {
        fail(`删除未使用私有方法的编辑范围不对（got ${JSON.stringify(pmEdit)?.slice(0, 160)}）`);
    }
    const pmRename = (pmActions ?? []).find((a) => String(a.title).includes("重命名"));
    const pmRenameEdit = pmRename?.edit?.changes?.[pmUri]?.[0];
    if (!pmRenameEdit || pmRenameEdit.newText !== "_unusedM" || pmRenameEdit.range?.start?.line !== 2) {
        fail(`私有方法重命名编辑不对（got ${JSON.stringify(pmRenameEdit)?.slice(0, 160)}）`);
    }
    notes.push(`codeAction 删除未使用私有方法 OK（${pmAction.title}）`);

    /* codeAction 未使用泛型类型参数 → 重命名为 `_T` */
    const tpPath = join(work, "unusedtypeparam.mortise");
    const tpUri = uriFor(tpPath);
    const tpText = ["package app;", "class Holder<T> { public s32 x; }", "s32 main() { return 0; }", ""].join("\n");
    const tpWait = waitForDiagnostics(client, tpUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: tpUri, languageId: "mortise", version: 1, text: tpText },
    });
    const tpDiag = await tpWait;
    const tpWarn = (tpDiag.params?.diagnostics ?? []).find((d) => /type parameter 'T' of class 'Holder' is never used/.test(d.message ?? ""));
    if (!tpWarn) fail(`未产生 unused type parameter 警告（got ${JSON.stringify(tpDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const tpActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: tpUri },
        range: tpWarn.range,
        context: { diagnostics: [tpWarn] },
    });
    const tpAction = (tpActions ?? []).find((a) => String(a.title).includes("重命名"));
    if (!tpAction) fail("codeAction 未提供未使用类型参数重命名修复");
    const tpEdit = tpAction.edit?.changes?.[tpUri]?.[0];
    const tpCol = tpText.split("\n")[1].indexOf("T");
    if (!tpEdit || tpEdit.newText !== "_T" || tpEdit.range?.start?.line !== 1 || tpEdit.range?.start?.character !== tpCol) {
        fail(`未使用类型参数重命名编辑不对（got ${JSON.stringify(tpEdit)?.slice(0, 160)}，col 期望 ${tpCol}）`);
    }
    notes.push(`codeAction 未使用类型参数重命名 OK（${tpAction.title}）`);

    /* codeAction 未使用枚举常量 → 重命名为 `_B` */
    const ecPath = join(work, "unusedenumconst.mortise");
    const ecUri = uriFor(ecPath);
    const ecText = [
        "package app;",
        "private enum E { A, B }",
        "s32 f() { return (s32)E.A; }",
        "s32 main() { return f(); }",
        "",
    ].join("\n");
    const ecWait = waitForDiagnostics(client, ecUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: ecUri, languageId: "mortise", version: 1, text: ecText },
    });
    const ecDiag = await ecWait;
    const ecWarn = (ecDiag.params?.diagnostics ?? []).find((d) => /enum constant 'E\.B' is never used/.test(d.message ?? ""));
    if (!ecWarn) fail(`未产生 unused enum constant 警告（got ${JSON.stringify(ecDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const ecActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: ecUri },
        range: ecWarn.range,
        context: { diagnostics: [ecWarn] },
    });
    const ecAction = (ecActions ?? []).find((a) => String(a.title).includes("重命名"));
    if (!ecAction) fail("codeAction 未提供未使用枚举常量重命名修复");
    const ecEdit = ecAction.edit?.changes?.[ecUri]?.[0];
    const ecCol = ecText.split("\n")[1].indexOf("B");
    if (!ecEdit || ecEdit.newText !== "_B" || ecEdit.range?.start?.line !== 1 || ecEdit.range?.start?.character !== ecCol) {
        fail(`未使用枚举常量重命名编辑不对（got ${JSON.stringify(ecEdit)?.slice(0, 160)}，col 期望 ${ecCol}）`);
    }
    notes.push(`codeAction 未使用枚举常量重命名 OK（${ecAction.title}）`);

    /* codeAction 枚举 switch 缺 default → 插入 default 分支 */
    const esdPath = join(work, "enumswitchdefault.mortise");
    const esdUri = uriFor(esdPath);
    const esdText = [
        "package app;",
        "private enum F { X, Y, Z }",
        "s32 fswitch(F v) {",
        "    switch (v) {",
        "        case F.X: return 1;",
        "        case F.Y: return 2;",
        "    }",
        "    return 0;",
        "}",
        "s32 main() { return fswitch(F.X); }",
        "",
    ].join("\n");
    const esdWait = waitForDiagnostics(client, esdUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: esdUri, languageId: "mortise", version: 1, text: esdText },
    });
    const esdDiag = await esdWait;
    const esdWarn = (esdDiag.params?.diagnostics ?? []).find((d) => /switch on enum 'F'/.test(d.message ?? ""));
    if (!esdWarn) fail(`未产生 enum switch 未覆盖警告（got ${JSON.stringify(esdDiag.params?.diagnostics)?.slice(0, 220)}）`);
    const esdActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: esdUri },
        range: esdWarn.range,
        context: { diagnostics: [esdWarn] },
    });
    const esdAction = (esdActions ?? []).find((a) => String(a.title).includes("插入 default"));
    if (!esdAction) fail("codeAction 未提供插入 default 修复");
    const esdEdit = esdAction.edit?.changes?.[esdUri]?.[0];
    if (!esdEdit || !String(esdEdit.newText).includes("default: break;") || esdEdit.range?.start?.line !== 6) {
        fail(`插入 default 的编辑不对（got ${JSON.stringify(esdEdit)?.slice(0, 180)}）`);
    }
    notes.push("codeAction 枚举 switch 插入 default OK");

    /* codeAction 删除不可达的 catch（前置 catch 已覆盖） */
    const ucPath = join(work, "unreachableCatch.mortise");
    const ucUri = uriFor(ucPath);
    const ucText = [
        "package app;",
        "class EA { public EA() { } }",
        "class EB extends EA { public EB() { super(); } }",
        "s32 f() {",
        "    try {",
        "        throw new EB();",
        "    } catch (EA a) {",
        "        return 1;",
        "    } catch (EB b) {",
        "        return 2;",
        "    }",
        "    return 0;",
        "}",
        "s32 main() { return f(); }",
        "",
    ].join("\n");
    const ucWait = waitForDiagnostics(client, ucUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: ucUri, languageId: "mortise", version: 1, text: ucText },
    });
    const ucDiag = await ucWait;
    const ucWarn = (ucDiag.params?.diagnostics ?? []).find((d) => /catch of 'EB' is unreachable/.test(d.message ?? ""));
    if (!ucWarn) fail(`未产生不可达 catch 警告（got ${JSON.stringify(ucDiag.params?.diagnostics)?.slice(0, 220)}）`);
    const ucActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: ucUri },
        range: ucWarn.range,
        context: { diagnostics: [ucWarn] },
    });
    const ucAction = (ucActions ?? []).find((a) => String(a.title).includes("删除不可达的 catch"));
    if (!ucAction) fail("codeAction 未提供删除不可达 catch 修复");
    const ucEdit = ucAction.edit?.changes?.[ucUri]?.[0];
    if (!ucEdit || ucEdit.newText !== "" || ucEdit.range?.start?.line !== 8 ||
        ucEdit.range?.start?.character !== ucText.split("\n")[8].indexOf("catch") ||
        ucEdit.range?.end?.line !== 11) {
        fail(`删除不可达 catch 的编辑范围不对（got ${JSON.stringify(ucEdit)?.slice(0, 180)}）`);
    }
    notes.push("codeAction 删除不可达 catch OK");

    /* 泛型类型参数：hover 文案 + 重命名（声明 + 全部使用处） */
    const gpPath = join(work, "renameTypeParam.mortise");
    const gpUri = uriFor(gpPath);
    const gpText = [
        "package app;",
        "class Box<T> {",
        "    public T v;",
        "    public Box(T x) { this.v = x; }",
        "    public T get() { return this.v; }",
        "}",
        "s32 main() { return 0; }",
        "",
    ].join("\n");
    const gpWait = waitForDiagnostics(client, gpUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: gpUri, languageId: "mortise", version: 1, text: gpText },
    });
    await gpWait;
    const gpFieldT = { line: 2, character: gpText.split("\n")[2].indexOf("T") };
    const gpHover = await client.request("textDocument/hover", {
        textDocument: { uri: gpUri },
        position: gpFieldT,
    });
    const gpHoverValue = typeof gpHover?.contents === "string" ? gpHover.contents : gpHover?.contents?.value;
    if (!gpHoverValue || !gpHoverValue.includes("类型参数")) {
        fail(`泛型类型参数 hover 未显示「类型参数」（got ${JSON.stringify(gpHover)?.slice(0, 160)}）`);
    }
    const gpRename = await client.request("textDocument/rename", {
        textDocument: { uri: gpUri },
        position: gpFieldT,
        newName: "U",
    });
    const gpEdits = gpRename?.changes?.[gpUri] ?? [];
    if (gpEdits.length !== 4 || !gpEdits.some((e) => e.newText === "U" && e.range?.start?.line === 1)) {
        fail(`泛型类型参数重命名编辑不对（got ${JSON.stringify(gpEdits)?.slice(0, 240)}，期望 4 处含声明行）`);
    }
    notes.push("rename 泛型类型参数 OK（声明 + 3 处使用）");

    /* documentSymbol：泛型类 detail 带 <T> */
    const gdSyms = await client.request("textDocument/documentSymbol", {
        textDocument: { uri: gpUri },
    });
    const gdBox = (gdSyms ?? []).find((s) => s.name === "Box");
    if (!gdBox || !String(gdBox.detail ?? "").includes("<T>")) {
        fail(`documentSymbol 泛型类 detail 未带 <T>（got ${JSON.stringify(gdBox)?.slice(0, 160)}）`);
    }
    notes.push("documentSymbol 泛型类 detail OK（Box<T>）");

    /* semanticTokens：泛型类型参数使用处应为 type（不是 variable） */
    const stResp = await client.request("textDocument/semanticTokens/full", {
        textDocument: { uri: gpUri },
    });
    const ST_TYPES = ["keyword", "type", "class", "interface", "enum", "function", "method",
                      "property", "variable", "enumMember", "number", "string", "operator"];
    const stTokens = [];
    {
        let line = 0, col = 0;
        const raw = stResp?.data ?? [];
        for (let i = 0; i + 4 < raw.length; i += 5) {
            const dl = raw[i], ds = raw[i + 1], len = raw[i + 2], type = raw[i + 3];
            line += dl;
            col = dl === 0 ? col + ds : ds;
            stTokens.push({ line, col, len, type: ST_TYPES[type] });
        }
    }
    const gpFieldToken = stTokens.find((t) => t.line === 2 && t.col === gpText.split("\n")[2].indexOf("T"));
    if (!gpFieldToken || gpFieldToken.type !== "type") {
        fail(`semanticTokens 泛型类型参数未标成 type（got ${JSON.stringify(gpFieldToken)}）`);
    }
    notes.push("semanticTokens 泛型类型参数 OK（type）");
    /* codeAction 隐式窄化常量越界 → 插入显式转换 (u8) */
    const nwPath = join(work, "narrowconst.mortise");
    const nwUri = uriFor(nwPath);
    const nwText = ["package app;", "s32 main() { u8 c = 300; return (s32)c; }", ""].join("\n");
    const nwWait = waitForDiagnostics(client, nwUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: nwUri, languageId: "mortise", version: 1, text: nwText },
    });
    const nwDiag = await nwWait;
    const nwWarn = (nwDiag.params?.diagnostics ?? []).find((d) => /does not fit in 'u8'/.test(d.message ?? ""));
    if (!nwWarn) fail(`未产生窄化越界警告（got ${JSON.stringify(nwDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const nwActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: nwUri },
        range: nwWarn.range,
        context: { diagnostics: [nwWarn] },
    });
    const nwAction = (nwActions ?? []).find((a) => String(a.title).includes("插入显式转换"));
    if (!nwAction) fail("codeAction 未提供窄化越界显式转换修复");
    const nwEdit = nwAction.edit?.changes?.[nwUri]?.[0];
    if (!nwEdit || nwEdit.newText !== "(u8)300") {
        fail(`窄化越界显式转换编辑不对（got ${JSON.stringify(nwEdit)?.slice(0, 160)}）`);
    }
    notes.push(`codeAction 窄化越界插入显式转换 OK（${nwAction.title}）`);

    /* codeAction 隐式贯穿 → 在下一个 case 前插入 break; */
    const ftPath = join(work, "fallthrough.mortise");
    const ftUri = uriFor(ftPath);
    const ftLines = [
        "package app;",
        "s32 f(s32 k) {",
        "    s32 r = 0;",
        "    switch (k) {",
        "        case 1:",
        "            r = 1;",
        "        case 2:",
        "            r = 2;",
        "            break;",
        "        default:",
        "            r = 3;",
        "    }",
        "    return r;",
        "}",
        "s32 main() { return f(1); }",
        "",
    ];
    const ftText = ftLines.join("\n");
    const ftWait = waitForDiagnostics(client, ftUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: ftUri, languageId: "mortise", version: 1, text: ftText },
    });
    const ftDiag = await ftWait;
    const ftWarn = (ftDiag.params?.diagnostics ?? []).find((d) => /case falls through/.test(d.message ?? ""));
    if (!ftWarn) fail(`未产生 case 贯穿警告（got ${JSON.stringify(ftDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const ftActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: ftUri },
        range: ftWarn.range,
        context: { diagnostics: [ftWarn] },
    });
    const ftAction = (ftActions ?? []).find((a) => String(a.title).includes("插入 break"));
    if (!ftAction) fail("codeAction 未提供贯穿插入 break 修复");
    const ftEdit = ftAction.edit?.changes?.[ftUri]?.[0];
    if (!ftEdit || !String(ftEdit.newText).includes("break;") || ftEdit.range?.start?.line !== 6) {
        fail(`贯穿插入 break 的编辑不对（got ${JSON.stringify(ftEdit)?.slice(0, 180)}）`);
    }
    notes.push(`codeAction 贯穿插入 break OK（${ftAction.title}）`);

    /* codeAction：编译器拼写建议 → 替换为建议名（函数名 + 类成员两条路径） */
    const tyPath = join(work, "typoReplace.mortise");
    const tyUri = uriFor(tyPath);
    const tyLines = [
        "package app;",
        "class Widget {",
        "    public s32 size;",
        "}",
        "s32 helper(s32 a) { return a; }",
        "s32 main() {",
        "    Widget w = new Widget();",
        "    s32 x = helpr(1);",
        "    return w.szie + x;",
        "}",
        "",
    ];
    const tyText = tyLines.join("\n");
    const tyWait = waitForDiagnostics(client, tyUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: tyUri, languageId: "mortise", version: 1, text: tyText },
    });
    const tyDiag = await tyWait;
    const tyFn = (tyDiag.params?.diagnostics ?? []).find((d) => /helpr/.test(d.message ?? ""));
    if (!tyFn) fail(`未产生拼写建议诊断（got ${JSON.stringify(tyDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const tyActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: tyUri }, range: tyFn.range, context: { diagnostics: [tyFn] },
    });
    const tyAction = (tyActions ?? []).find((a) => String(a.title).includes("替换为 'helper'"));
    if (!tyAction) fail(`拼写建议未提供替换修复（got ${(tyActions ?? []).map((a) => a.title).join(",")}）`);
    const tyEdit = tyAction.edit?.changes?.[tyUri]?.[0];
    if (!tyEdit || tyEdit.newText !== "helper" || tyEdit.range?.start?.line !== 7 ||
        tyEdit.range?.start?.character !== tyLines[7].indexOf("helpr")) {
        fail(`拼写替换编辑不对（got ${JSON.stringify(tyEdit)?.slice(0, 160)}）`);
    }
    const tyMem = (tyDiag.params?.diagnostics ?? []).find((d) => /has no member 'szie'/.test(d.message ?? ""));
    if (!tyMem) fail("未产生成员名拼写建议诊断");
    const tyMemActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: tyUri }, range: tyMem.range, context: { diagnostics: [tyMem] },
    });
    const tyMemAction = (tyMemActions ?? []).find((a) => String(a.title).includes("替换为 'size'"));
    const tyMemEdit = tyMemAction?.edit?.changes?.[tyUri]?.[0];
    if (!tyMemEdit || tyMemEdit.newText !== "size" ||
        tyMemEdit.range?.start?.character !== tyLines[8].indexOf("szie")) {
        fail(`成员名拼写替换编辑不对（got ${JSON.stringify(tyMemEdit)?.slice(0, 160)}）`);
    }
    notes.push("codeAction 拼写建议替换 OK（helpr→helper、szie→size）");

    /* 成员补全：`w.` → 该类字段/方法；`w.si` → 前缀过滤；`this.` → 当前类成员 */
    const mcPath = join(work, "memberCompletion.mortise");
    const mcUri = uriFor(mcPath);
    const mcLines = [
        "package app;",
        "class Widget {",
        "    public s32 size;",
        "    public s32 area() { return this.size; }",
        "}",
        "s32 main() {",
        "    Widget w = new Widget();",
        "    w.",
        "    return 0;",
        "}",
        "",
    ];
    const mcText = mcLines.join("\n");
    const mcWait = waitForDiagnostics(client, mcUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: mcUri, languageId: "mortise", version: 1, text: mcText },
    });
    await mcWait;
    const mcPos = { line: 7, character: mcLines[7].indexOf("w.") + 2 };
    const mcResult = await client.request("textDocument/completion", {
        textDocument: { uri: mcUri },
        position: mcPos,
    });
    const mcItems = (mcResult?.items ?? mcResult ?? []).map((it) => String(it.label ?? ""));
    if (!mcItems.includes("size") || !mcItems.includes("area")) {
        fail(`成员补全缺 Widget 成员（got ${mcItems.slice(0, 12).join(",")}）`);
    }
    if (mcItems.includes("package")) fail("成员补全混入了非成员项（关键字）");

    /* 前缀过滤：把光标前的行改成 `w.si` 再请求 */
    const mcPrefixLines = mcLines.slice();
    mcPrefixLines[7] = "    w.si";
    const mcPrefixText = mcPrefixLines.join("\n");
    client.notify("textDocument/didChange", {
        textDocument: { uri: mcUri, version: 2 },
        contentChanges: [{ text: mcPrefixText }],
    });
    await new Promise((resolve) => setTimeout(resolve, 150));
    const mcFiltered = await client.request("textDocument/completion", {
        textDocument: { uri: mcUri },
        position: { line: 7, character: mcPrefixLines[7].length },
    });
    const mcFilteredItems = (mcFiltered?.items ?? mcFiltered ?? []).map((it) => String(it.label ?? ""));
    if (!mcFilteredItems.includes("size") || mcFilteredItems.includes("area")) {
        fail(`成员补全前缀过滤不对（got ${mcFilteredItems.slice(0, 12).join(",")}）`);
    }

    /* this. → 当前类成员（光标在 area() 体内的 `this.size` 前；其余行保持完整可解析） */
    const mcThisLines = mcLines.slice();
    mcThisLines[7] = "    w.size;";
    client.notify("textDocument/didChange", {
        textDocument: { uri: mcUri, version: 3 },
        contentChanges: [{ text: mcThisLines.join("\n") }],
    });
    await new Promise((resolve) => setTimeout(resolve, 150));
    const mcThisPos = { line: 3, character: mcLines[3].indexOf("this.") + 5 };
    const mcThis = await client.request("textDocument/completion", {
        textDocument: { uri: mcUri },
        position: mcThisPos,
    });
    const mcThisItems = (mcThis?.items ?? mcThis ?? []).map((it) => String(it.label ?? ""));
    if (!mcThisItems.includes("size") || !mcThisItems.includes("area")) {
        fail(`this. 成员补全缺成员（got ${mcThisItems.slice(0, 12).join(",")}）`);
    }
    notes.push("completion 成员补全 OK（w./w.si/this.）");

    /* 成员补全（链式接收者与数组元素）：`o.inner.` / `arr[0].`
     * 每个文件只留一个不完整点（编译器要能解析其余部分才能给出类型） */
    const ccHead = [
        "package app;",
        "class Inner {",
        "    public s32 n;",
        "    public s32 twice() { return this.n * 2; }",
        "}",
        "class Outer {",
        "    public Inner inner;",
        "    public Outer() { this.inner = new Inner(); }",
        "}",
        "s32 main() {",
        "    Outer o = new Outer();",
    ];
    const ccChainLines = ccHead.concat(["    o.inner.", "    return 0;", "}", ""]);
    const ccChainPath = join(work, "chainCompletion.mortise");
    const ccChainUri = uriFor(ccChainPath);
    const ccChainWait = waitForDiagnostics(client, ccChainUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: ccChainUri, languageId: "mortise", version: 1, text: ccChainLines.join("\n") },
    });
    await ccChainWait;
    const ccChain = await client.request("textDocument/completion", {
        textDocument: { uri: ccChainUri },
        position: { line: 11, character: ccChainLines[11].length },
    });
    const ccChainItems = (ccChain?.items ?? ccChain ?? []).map((it) => String(it.label ?? ""));
    if (!ccChainItems.includes("n") || !ccChainItems.includes("twice")) {
        fail(`链式接收者成员补全缺 Inner 成员（got ${ccChainItems.slice(0, 12).join(",")}）`);
    }
    const ccElemLines = ccHead.concat(["    Inner[] arr = new Inner[2];", "    arr[0].", "    return 0;", "}", ""]);
    const ccElemPath = join(work, "elemCompletion.mortise");
    const ccElemUri = uriFor(ccElemPath);
    const ccElemWait = waitForDiagnostics(client, ccElemUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: ccElemUri, languageId: "mortise", version: 1, text: ccElemLines.join("\n") },
    });
    await ccElemWait;
    const ccElem = await client.request("textDocument/completion", {
        textDocument: { uri: ccElemUri },
        position: { line: 12, character: ccElemLines[12].length },
    });
    const ccElemItems = (ccElem?.items ?? ccElem ?? []).map((it) => String(it.label ?? ""));
    if (!ccElemItems.includes("n") || !ccElemItems.includes("twice")) {
        fail(`数组元素接收者成员补全缺 Inner 成员（got ${ccElemItems.slice(0, 12).join(",")}）`);
    }
    notes.push("completion 成员补全 OK（o.inner. / arr[0].）");

    /* 接收者类型解析不到（`s32 w = 0; w.`）：memberCompletionItems 返回 null 时不得回落全局补全 ——
     * 实测会返回 562 项（关键字 + 标准库组 500）；只允许空/极小子集，且不出现关键字与标准库符号 */
    const muLines = [
        "package app;",
        "s32 main() {",
        "    s32 w = 0;",
        "    w.",
        "    return 0;",
        "}",
        "",
    ];
    const muPath = join(work, "memberunresolved.mortise");
    const muUri = uriFor(muPath);
    const muWait = waitForDiagnostics(client, muUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: muUri, languageId: "mortise", version: 1, text: muLines.join("\n") },
    });
    await muWait.catch(() => null);
    const muResult = await client.request("textDocument/completion", {
        textDocument: { uri: muUri },
        position: { line: 3, character: muLines[3].length },
    });
    const muItems = (muResult?.items ?? []).map((it) => String(it.label ?? ""));
    if (muItems.length > 50) fail(`成员接收者不可解析时回落了全局补全（${muItems.length} 项）`);
    if (muItems.includes("class") || muItems.includes("Map")) {
        fail("成员接收者不可解析时混入了关键字/标准库符号");
    }
    notes.push(`completion 成员接收者不可解析 OK（不回落全局，${muItems.length} 项）`);
    /* 关掉探针文档：后面 callHierarchy 等用例会遍历打开文档，避免拖慢它们 */
    client.notify("textDocument/didClose", { textDocument: { uri: muUri } });

    /* import 命名空间路径补全：标准库（随附 stdlib，分层布局）+ 工作区
     * 迁移后核心层 `mortise.lang.*` 共 6 个（docs/08 §4.1.6：arrays 也属核心层），其余库在各自层
     * （util/io/text/…）⇒ 用顶层前缀验证整表、用层前缀/库名前缀验证过滤，避免断言退化成永远通过 */
    /* 同一个文件按 didChange 反复改 import 行：每种前缀都新开文件会把工作区索引撑大、拖慢后续用例 */
    const impProbePath = join(work, `importcomplete.mortise`);
    const impProbeUri = uriFor(impProbePath);
    let impProbeVersion = 0;
    const completeImport = async (tag, importLine) => {
        const lines = ["package app;", importLine, "", "s32 main() { return 0; }", ""];
        impProbeVersion += 1;
        if (impProbeVersion === 1) {
            const wait = waitForDiagnostics(client, impProbeUri);
            client.notify("textDocument/didOpen", {
                textDocument: { uri: impProbeUri, languageId: "mortise", version: impProbeVersion, text: lines.join("\n") },
            });
            await wait;
        } else {
            client.notify("textDocument/didChange", {
                textDocument: { uri: impProbeUri, version: impProbeVersion },
                contentChanges: [{ text: lines.join("\n") }],
            });
        }
        const comp = await client.request("textDocument/completion", {
            textDocument: { uri: impProbeUri },
            position: { line: 1, character: importLine.length },
        });
        return (comp?.items ?? comp ?? []).map((it) => String(it.label ?? ""));
    };

    const allImport = await completeImport("all", "import mortise.");
    if (allImport.length < 56) fail(`import 路径补全命中过少：${allImport.length}（当前 stdlib/mortise 下 56 个库）`);
    const strayImport = allImport.filter((l) => !l.startsWith("mortise."));
    if (strayImport.length) fail(`顶层前缀应只列 mortise.*（got ${strayImport.slice(0, 5).join(",")}）`);
    for (const want of ["mortise.lang.math", "mortise.util.map", "mortise.util.concurrent.executor",
                       "mortise.io.stdio", "mortise.net.socket", "mortise.data.json",
                       "mortise.text.utf8", "mortise.time.calendar", "mortise.security.hash"]) {
        if (!allImport.includes(want)) fail(`import 路径补全未列 ${want}（got ${allImport.slice(0, 10).join(",")}）`);
    }
    /* 核心层 6 个（docs/08 §4.1.6）：迁移前的 `mortise.lang.util.*` / `mortise.lang.io` /
     * `mortise.lang.os` 不应再出现 */
    const coreImport = await completeImport("core", "import mortise.lang.");
    const wantCore = ["mortise.lang.arrays", "mortise.lang.bits", "mortise.lang.buffer",
                      "mortise.lang.math", "mortise.lang.std", "mortise.lang.system"];
    if (coreImport.join("|") !== wantCore.join("|")) fail(`mortise.lang 层补全应为 6 个核心库（got ${coreImport.join(",")}）`);
    /* 前缀过滤：`mortise.util.m` 只该命中 map（math 在核心层，迁移后不再共享前缀） */
    const utilMImport = await completeImport("utilm", "import mortise.util.m");
    if (utilMImport.join("|") !== "mortise.util.map") fail(`前缀过滤不对：mortise.util.m 应只命中 map（got ${utilMImport.join(",")}）`);
    /* 分层前缀：`mortise.io.` 命中全部 3 个 I/O 库 */
    const ioImport = await completeImport("io", "import mortise.io.");
    if (ioImport.join("|") !== "mortise.io.fs|mortise.io.path|mortise.io.stdio") fail(`分层前缀补全不对（got ${ioImport.join(",")}）`);
    const wsImpPath = join(work, "importcomplete_ws.mortise");
    const wsImpUri = uriFor(wsImpPath);
    const wsImpLines = ["package app;", "import ws.", "", "s32 main() { return 0; }", ""];
    const wsImpWait = waitForDiagnostics(client, wsImpUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: wsImpUri, languageId: "mortise", version: 1, text: wsImpLines.join("\n") },
    });
    await wsImpWait;
    const wsImp = await client.request("textDocument/completion", {
        textDocument: { uri: wsImpUri },
        position: { line: 1, character: wsImpLines[1].length },
    });
    const wsLabels = (wsImp?.items ?? wsImp ?? []).map((it) => String(it.label ?? ""));
    if (!wsLabels.includes("ws.mlib")) fail(`import 路径补全未含工作区命名空间（got ${wsLabels.slice(0, 10).join(",")}）`);
    notes.push("completion import 路径 OK（mortise.* / ws.mlib）");

    /* 命名空间内建：hover（memory::alloc / sys::write）+ 补全（sys::） */
    const biPath = join(work, "builtins.mortise");
    const biUri = uriFor(biPath);
    const biLines = [
        "package app;",
        "s32 main() {",
        "    s32* p = memory::alloc(8);",
        "    sys::write(1, \"x\");",
        "    memory::free(p);",
        "    sys::",
        "    return 0;",
        "}",
        "",
    ];
    const biText = biLines.join("\n");
    const biWait = waitForDiagnostics(client, biUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: biUri, languageId: "mortise", version: 1, text: biText },
    });
    await biWait;
    const biAllocPos = { line: 2, character: biLines[2].indexOf("alloc") + 2 };
    const biAllocHover = await client.request("textDocument/hover", {
        textDocument: { uri: biUri }, position: biAllocPos,
    });
    const biAllocValue = typeof biAllocHover?.contents === "string" ? biAllocHover.contents : biAllocHover?.contents?.value;
    if (!biAllocValue || !biAllocValue.includes("memory::alloc")) {
        fail(`memory::alloc hover 未返回内建说明（got ${JSON.stringify(biAllocHover)?.slice(0, 160)}）`);
    }
    const biWritePos = { line: 3, character: biLines[3].indexOf("write") + 2 };
    const biWriteHover = await client.request("textDocument/hover", {
        textDocument: { uri: biUri }, position: biWritePos,
    });
    const biWriteValue = typeof biWriteHover?.contents === "string" ? biWriteHover.contents : biWriteHover?.contents?.value;
    if (!biWriteValue || !biWriteValue.includes("sys::write")) {
        fail(`sys::write hover 未返回内建说明（got ${JSON.stringify(biWriteHover)?.slice(0, 160)}）`);
    }
    const biComp = await client.request("textDocument/completion", {
        textDocument: { uri: biUri },
        position: { line: 5, character: biLines[5].length },
    });
    const biItems = (biComp?.items ?? biComp ?? []).map((it) => String(it.label ?? ""));
    if (!biItems.includes("write") || !biItems.includes("open") || biItems.includes("alloc")) {
        fail(`sys:: 命名空间补全不对（got ${biItems.slice(0, 12).join(",")}）`);
    }
    notes.push("命名空间内建的 hover / 补全 OK（memory::alloc、sys::write、sys::）");

    client.notify("workspace/didChangeConfiguration", { settings: { mortise: { args: [] } } });
    await new Promise((resolve) => setTimeout(resolve, 200));

    /* definition：`Widget w = ...` 里的 Widget → 类声明行（0-based line 2） */
    const declLine = symText.split("\n").findIndex((l) => l.startsWith("class Widget"));
    const useLine = symText.split("\n").findIndex((l) => l.includes("Widget w"));
    const defResult = await client.request("textDocument/definition", {
        textDocument: { uri: symUri },
        position: { line: useLine, character: 6 },
    });
    const defList = Array.isArray(defResult) ? defResult : (defResult ? [defResult] : []);
    if (!defList.some((loc) => loc.range?.start?.line === declLine)) {
        fail(`definition 未指向类声明（got ${JSON.stringify(defResult)?.slice(0, 160)}）`);
    }
    notes.push("definition OK");

    const refs = await client.request("textDocument/references", {
        textDocument: { uri: symUri },
        position: { line: declLine, character: 7 },
        context: { includeDeclaration: true },
    });
    if (!Array.isArray(refs) || refs.length < 3) fail(`references 少于 3 处（got ${refs?.length}）`);
    if (Array.isArray(refs) && !refs.some((r) => r.range?.start?.line === declLine)) fail("references 缺声明位置");
    notes.push(`references OK（${refs?.length ?? 0} 处）`);

    const prepare = await client.request("textDocument/prepareRename", {
        textDocument: { uri: symUri },
        position: { line: declLine, character: 7 },
    });
    if (prepare?.placeholder !== "Widget") fail(`prepareRename placeholder 不对（got ${JSON.stringify(prepare)}）`);

    const rename = await client.request("textDocument/rename", {
        textDocument: { uri: symUri },
        position: { line: declLine, character: 7 },
        newName: "Gadget",
    });
    const editList = rename?.changes?.[symUri] ?? [];
    if (editList.length < 3) fail(`rename 编辑数少于 3（got ${editList.length}）`);
    if (!editList.every((e) => e.newText === "Gadget")) fail("rename 的 newText 不全是 Gadget");
    notes.push(`rename OK（${editList.length} 处编辑）`);

    /* prepareRename 精确化：声明处/引用处返回精确 range；关键字/数字/未解析名返回 null */
    const symDeclCol = symText.split("\n")[declLine].indexOf("Widget");
    const prDecl = await client.request("textDocument/prepareRename", {
        textDocument: { uri: symUri },
        position: { line: declLine, character: symDeclCol + 1 },
    });
    if (prDecl?.placeholder !== "Widget" ||
        prDecl?.range?.start?.line !== declLine || prDecl?.range?.start?.character !== symDeclCol ||
        prDecl?.range?.end?.line !== declLine || prDecl?.range?.end?.character !== symDeclCol + "Widget".length) {
        fail(`prepareRename 声明处 range 不精确（got ${JSON.stringify(prDecl)?.slice(0, 200)}）`);
    }
    const symUseCol = symText.split("\n")[useLine].indexOf("Widget");
    const prUse = await client.request("textDocument/prepareRename", {
        textDocument: { uri: symUri },
        position: { line: useLine, character: symUseCol + 1 },
    });
    if (prUse?.placeholder !== "Widget" ||
        prUse?.range?.start?.line !== useLine || prUse?.range?.start?.character !== symUseCol ||
        prUse?.range?.end?.character !== symUseCol + "Widget".length) {
        fail(`prepareRename 引用处 range 不精确（got ${JSON.stringify(prUse)?.slice(0, 200)}）`);
    }
    const prKeyword = await client.request("textDocument/prepareRename", {
        textDocument: { uri: symUri },
        position: { line: declLine, character: 1 },     /* class 关键字 */
    });
    if (prKeyword !== null) fail(`prepareRename 对关键字应为 null（got ${JSON.stringify(prKeyword)?.slice(0, 120)}）`);
    const symNumLine = symText.split("\n").findIndex((l) => l.includes("new Widget(3)"));
    const symNumCol = symText.split("\n")[symNumLine].indexOf("3");
    const prNumber = await client.request("textDocument/prepareRename", {
        textDocument: { uri: symUri },
        position: { line: symNumLine, character: symNumCol },
    });
    if (prNumber !== null) fail(`prepareRename 对数字字面量应为 null（got ${JSON.stringify(prNumber)?.slice(0, 120)}）`);
    const prUndefLine = fixText.split("\n").findIndex((l) => l.includes("hepler"));
    const prUndef = await client.request("textDocument/prepareRename", {
        textDocument: { uri: fixUri },     /* 未定义函数名：rename 也没有可用声明 */
        position: { line: prUndefLine, character: fixText.split("\n")[prUndefLine].indexOf("hepler") + 1 },
    });
    if (prUndef !== null) fail(`prepareRename 对未解析名应为 null（got ${JSON.stringify(prUndef)?.slice(0, 120)}）`);
    notes.push("prepareRename 精确化 OK（声明/引用精确 range，关键字/数字/未解析名 null）");

    /* 6b 工作区跨文件定义：Other 声明在 other.mortise，use.mortise 里引用 */
    const otherText = ["package wslib;", "", "class Other {", "    public s32 v;", "}", ""].join("\n");
    const otherPath = join(work, "other.mortise");
    const usePath = join(work, "use.mortise");
    writeFileSync(otherPath, otherText);
    const otherUri = uriFor(otherPath);
    const useUri = uriFor(usePath);
    const useText = ["package wsapp;", "", "s32 main() {", "    Other o = new Other();", "    return o.v;", "}", ""].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: useUri, languageId: "mortise", version: 1, text: useText },
    });
    await waitForDiagnostics(client, useUri).catch(() => null);
    const useLines = useText.split("\n");
    const wsUseLine = useLines.findIndex((l) => l.includes("Other o"));
    const wsUseCol = useLines[wsUseLine].indexOf("Other") + 1;
    const crossDef = await client.request("textDocument/definition", {
        textDocument: { uri: useUri },
        position: { line: wsUseLine, character: wsUseCol },
    });
    const crossList = Array.isArray(crossDef) ? crossDef : (crossDef ? [crossDef] : []);
    const otherDeclLine = otherText.split("\n").findIndex((l) => l.startsWith("class Other"));
    const hit = crossList.find((loc) => loc.uri === otherUri && loc.range?.start?.line === otherDeclLine);
    if (!hit) fail(`跨文件 definition 未命中 other.mortise（got ${JSON.stringify(crossDef)?.slice(0, 200)}）`);
    notes.push("跨文件 definition OK（工作区符号索引）");


    /* 6c-0 库单元**拆在多个文件**里（同一个 `library namespace`，编译器允许 `--obj a b -o lib.o`）：
     * 两个文件都要作为源码输入；用户看到的是"undefined function"（不是真错） */
    {
        const splitDir = join(work, "libsplit");
        mkdirSync(splitDir);
        writeFileSync(join(splitDir, "part_a.mortise"),
            ["package ws.split;", "library namespace spl;", "public class SA { public s32 v; public SA(s32 x) { this.v = x; } }", ""].join("\n"));
        writeFileSync(join(splitDir, "part_b.mortise"),
            ["package ws.split;", "library namespace spl;", "public s32 use_sa(s32 k) { SA a = new SA(k); return a.v + 1; }", ""].join("\n"));
        const splitPath = join(work, "splitapp.mortise");
        const splitUri = uriFor(splitPath);
        const splitText = ["package wsp;", "import ws.split.spl::*;", "s32 main() { return use_sa(3) == 4 ? 0 : 1; }", ""].join("\n");
        const splitWait = waitForDiagnostics(client, splitUri);
        client.notify("textDocument/didOpen", {
            textDocument: { uri: splitUri, languageId: "mortise", version: 1, text: splitText },
        });
        const splitDiag = await splitWait;
        const splitErrors = (splitDiag.params?.diagnostics ?? []).filter((d) => d.severity === 1);
        if (splitErrors.length) fail(`拆分库单元（同 namespace 两文件）出现假报错（${splitErrors.map((d) => d.message).join(" | ")}）`);
        notes.push("拆分库单元零假报错 OK（两文件同 library namespace）");
    }

    /* 6c 诊断的 import 解析：工作区库单元作为**源码输入**、随附 stdlib 走 --stdlib 源码收录
     * （：.lib 元数据缺泛型参数表、dep 行传递加载会产生假报错） */
    const importPath = join(work, "importapp.mortise");
    const importUri = uriFor(importPath);
    const importText = ["package ws;", "import ws.mlib::*;", "s32 main() { return twice(2) == 4 ? 0 : 1; }", ""].join("\n");
    const importWait = waitForDiagnostics(client, importUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: importUri, languageId: "mortise", version: 1, text: importText },
    });
    const importDiag = await importWait;
    const importErrors = (importDiag.params?.diagnostics ?? []).filter((d) => d.severity === 1);
    if (importErrors.length) fail(`工作区 import 解析失败（${importErrors.map((d) => d.message).join(" | ")}）`);
    notes.push("工作区 import 诊断 OK（库源码作输入）");

    /* codeAction：import 路径拼写建议 → 整段替换（ws.mlibb → ws.mlib） */
    const ipPath = join(work, "importtypo.mortise");
    const ipUri = uriFor(ipPath);
    const ipLines = ["package ws;", "import ws.mlibb::*;", "s32 main() { return 0; }", ""];
    const ipText = ipLines.join("\n");
    const ipWait = waitForDiagnostics(client, ipUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: ipUri, languageId: "mortise", version: 1, text: ipText },
    });
    const ipDiag = await ipWait;
    const ipErr = (ipDiag.params?.diagnostics ?? []).find((d) => /(cannot resolve import 'ws\.mlibb'|namespace 'mlibb')/.test(d.message ?? ""));
    if (!ipErr) fail(`未产生 import 路径拼写建议（got ${JSON.stringify(ipDiag.params?.diagnostics)?.slice(0, 200)}）`);
    const ipActions = await client.request("textDocument/codeAction", {
        textDocument: { uri: ipUri }, range: ipErr.range, context: { diagnostics: [ipErr] },
    });
    const ipAction = (ipActions ?? []).find((a) => String(a.title).includes("替换为 'mlib'"));
    if (!ipAction) fail(`import 路径建议未提供替换修复（got ${(ipActions ?? []).map((a) => a.title).join(",")}）`);
    const ipEdit = ipAction.edit?.changes?.[ipUri]?.[0];
    if (!ipEdit || ipEdit.newText !== "mlib" || ipEdit.range?.start?.line !== 1 ||
        ipEdit.range?.start?.character !== ipLines[1].indexOf("mlibb")) {
        fail(`import 路径替换编辑不对（got ${JSON.stringify(ipEdit)?.slice(0, 160)}）`);
    }
    notes.push("codeAction import 路径拼写替换 OK（mlibb→mlib）");

    const ioPath = join(work, "ioapp.mortise");
    const ioUri = uriFor(ioPath);
    const ioText = ["package ws;", "import mortise.io.stdio::*;", "s32 main() { print(\"x\"); return 0; }", ""].join("\n");
    const ioWait = waitForDiagnostics(client, ioUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: ioUri, languageId: "mortise", version: 1, text: ioText },
    });
    const ioDiag = await ioWait;
    const ioErrors = (ioDiag.params?.diagnostics ?? []).filter((d) => d.severity === 1);
    if (ioErrors.length) fail(`stdlib import 解析失败（${ioErrors.map((d) => d.message).join(" | ")}）`);
    notes.push("stdlib import 诊断 OK（随附 stdlib 源码收录）");

    /* 6d 编辑**标准库库单元源码**：标准库按 --stdlib 源码收录，快照替代原文件，
     * 源码只进单元一次 ⇒ 不出现 duplicate declaration（.lib 的 dep 行会二次加载） */
    if (findCompiler) {
        for (const rel of ["stdlib/mortise/util/iterable.mortise", "stdlib/mortise/util/collection.mortise"]) {
            const abs = join(repoRoot, rel);
            if (!existsSync(abs)) continue;
            const libText = readFileSync(abs, "utf8");
            const libUri = uriFor(abs);
            const libWait = waitForDiagnostics(client, libUri);
            client.notify("textDocument/didOpen", {
                textDocument: { uri: libUri, languageId: "mortise", version: 1, text: libText },
            });
            const libDiag = await libWait;
            const libErrors = (libDiag.params?.diagnostics ?? []).filter((d) => d.severity === 1);
            if (libErrors.length) fail(`编辑 ${rel} 出现假报错（${libErrors.map((d) => d.message).join(" | ")}）`);
            client.notify("textDocument/didClose", { textDocument: { uri: libUri } });
        }
        notes.push("编辑标准库源码零假报错 OK（无 duplicate declaration）");

        /* 6e 泛型类走**源码**而非 .lib 元数据：`ArrayList<s64>` 必须能实例化
         * （旧实现在这里报 cannot instantiate generic class ... from library metadata
         * `List<T>` 已拆成接口，实例化的是实现类 `ArrayList`） */
        const genPath = join(work, "genericapp.mortise");
        const genUri = uriFor(genPath);
        const genText = [
            "package ws;",
            "import mortise.util.list::*;",
            "s32 main() {",
            "    ArrayList<s64> v = new ArrayList<s64>(4);",
            "    v.push(7);",
            "    return v.size() == 1 ? 0 : 1;",
            "}",
            "",
        ].join("\n");
        const genWait = waitForDiagnostics(client, genUri);
        client.notify("textDocument/didOpen", {
            textDocument: { uri: genUri, languageId: "mortise", version: 1, text: genText },
        });
        const genDiag = await genWait;
        const genErrors = (genDiag.params?.diagnostics ?? []).filter((d) => d.severity === 1);
        if (genErrors.length) fail(`泛型 ArrayList<s64> 出现假报错（${genErrors.map((d) => d.message).join(" | ")}）`);
        notes.push("泛型类实例化零假报错 OK（ArrayList<s64> 走源码）");
    }

    /* 系统库目录：--syslibdir 透传 → 从 syslibdir 的 .o 元数据解析 import */
    if (syslibBuilt) {
        const sysDocPath = join(work, "sysdoc.mortise");
        const sysDocUri = uriFor(sysDocPath);
        const sysDocText = ["package ws;", "import ws.syslib::*;", "s32 main() { return triple(2) == 6 ? 0 : 1; }", ""].join("\n");
        const sysWait = waitForDiagnostics(client, sysDocUri);
        client.notify("textDocument/didOpen", {
            textDocument: { uri: sysDocUri, languageId: "mortise", version: 1, text: sysDocText },
        });
        const sysDiag = await sysWait;
        const sysErrors = (sysDiag.params?.diagnostics ?? []).filter((d) => d.severity === 1);
        if (sysErrors.length) fail(`系统库 import 解析失败（${sysErrors.map((d) => d.message).join(" | ")}）`);
        notes.push("系统库目录 import 诊断 OK（--syslibdir）");
    } else if (findCompiler) {
        skip("系统库对象未构建，跳过 --syslibdir 诊断测试");
    }
    /* 6d 跨文件 references / rename：twice 声明在 lib/mathlib.mortise，引用在 refapp.mortise */
    const refPath = join(work, "refapp.mortise");
    const refUri = uriFor(refPath);
    const libUri = uriFor(join(work, "lib", "mathlib.mortise"));
    const refText = ["package ws;", "import ws.mlib::*;", "s32 main() { return twice(2) == 4 ? 0 : 1; }", ""].join("\n");
    /* 另一个磁盘上的消费方（闭文件）：跨文件精确重命名应一并覆盖 */
    const ref2Path = join(work, "refapp2.mortise");
    const ref2Uri = uriFor(ref2Path);
    writeFileSync(ref2Path, ["package ws;", "import ws.mlib::*;", "s32 twiceUser() { return twice(3); }", ""].join("\n"));



    const refWait = waitForDiagnostics(client, refUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: refUri, languageId: "mortise", version: 1, text: refText },
    });
    await refWait.catch(() => null);
    /* signatureHelp：跨文件符号（lib 里的 twice）的签名提示 */
    const sigLine = refText.split("\n").findIndex((l) => l.includes("twice("));
    const sigCol = refText.split("\n")[sigLine].indexOf("twice(") + 6;
    const sigHelp = await client.request("textDocument/signatureHelp", {
        textDocument: { uri: refUri },
        position: { line: sigLine, character: sigCol },
    });
    const sig0 = sigHelp?.signatures?.[0];
    if (!sig0 || !String(sig0.label).includes("twice")) fail("signatureHelp 未找到 twice 签名");
    if (!Array.isArray(sig0?.parameters) || !sig0.parameters.length) fail("signatureHelp 参数列表为空");
    notes.push(`signatureHelp OK（${sig0.label}）`);

    /* documentLink：import 行链接到工作区里声明该 package/namespace 的源文件 */
    const docLinks = await client.request("textDocument/documentLink", { textDocument: { uri: refUri } });
    if (!Array.isArray(docLinks) || !docLinks.length) fail("documentLink 未返回链接");
    if (!docLinks.some((l) => l.target === libUri && l.range?.start?.line === 1)) {
        fail(`documentLink 未链接到库源码（got ${JSON.stringify(docLinks)?.slice(0, 200)}）`);
    }
    notes.push(`documentLink OK（${docLinks.length} 条）`);

    /* completion 合并工作区符号：前缀 `twi` 应补出跨文件函数 twice */
    const compLine = refText.split("\n").findIndex((l) => l.includes("twice("));
    const compCol = refText.split("\n")[compLine].indexOf("twice(") + 3;
    const dynComp = await client.request("textDocument/completion", {
        textDocument: { uri: refUri },
        position: { line: compLine, character: compCol },
    });
    const twiceItem = (dynComp?.items ?? []).find((it) => it.label === "twice");
    if (!twiceItem) fail("completion 未包含工作区符号 twice");
    if (twiceItem && twiceItem.kind !== 3) fail(`completion twice 的 kind 不是 Function（${twiceItem.kind}）`);
    notes.push("completion workspace symbols OK（跨文件 twice）");

    /* 调用层级：twice 的 incoming（调用者）与 main 的 outgoing（被调） */
    const chLines = refText.split("\n");
    const chLine = chLines.findIndex((l) => l.includes("twice("));
    const chCol = chLines[chLine].indexOf("twice") + 1;
    const chItems = await client.request("textDocument/prepareCallHierarchy", {
        textDocument: { uri: refUri },
        position: { line: chLine, character: chCol },
    });
    if (!Array.isArray(chItems) || !chItems.length || chItems[0].name !== "twice") {
        fail(`prepareCallHierarchy 未返回 twice（got ${JSON.stringify(chItems)?.slice(0, 160)}）`);
    }
    const incoming = await client.request("callHierarchy/incomingCalls", { item: chItems[0] });
    if (!Array.isArray(incoming) || !incoming.length) fail("incomingCalls 为空");
    if (!incoming.every((c) => c.from?.uri && Array.isArray(c.fromRanges) && c.fromRanges.length)) {
        fail("incomingCalls 缺少 from/fromRanges");
    }
    const mainLine2 = chLines.findIndex((l) => l.includes("s32 main"));
    const mainCol2 = chLines[mainLine2].indexOf("main") + 1;
    const mainItems = await client.request("textDocument/prepareCallHierarchy", {
        textDocument: { uri: refUri },
        position: { line: mainLine2, character: mainCol2 },
    });
    if (!Array.isArray(mainItems) || mainItems[0]?.name !== "main") fail("prepareCallHierarchy 未返回 main");
    const outgoing = await client.request("callHierarchy/outgoingCalls", { item: mainItems[0] });
    if (!Array.isArray(outgoing) || !outgoing.some((o) => o.to?.name === "twice")) {
        fail(`outgoingCalls 未包含 twice（got ${JSON.stringify(outgoing)?.slice(0, 200)}）`);
    }
    notes.push(`call hierarchy OK（incoming ${incoming.length}，outgoing ${outgoing.length}）`);

    /* 引用计数：默认以**行内提示**显示在签名右侧（：从码镜头上方挪到右边）；
     * 关闭 `inlayHints.referenceCounts` 后才回退到代码镜头；两态都验 */
    const libText = readFileSync(join(work, "lib", "mathlib.mortise"), "utf8");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: libUri, languageId: "mortise", version: 1, text: libText },
    });
    await new Promise((resolve) => setTimeout(resolve, 300));
    const refHintReq = {
        textDocument: { uri: libUri },
        range: { start: { line: 0, character: 0 }, end: { line: 400, character: 0 } },
    };
    const refHints = await client.request("textDocument/inlayHint", refHintReq);
    const refHint = (refHints ?? []).find((h) => String(h.label ?? "").includes("处引用"));
    if (!refHint) fail(`引用计数未以行内提示出现在签名右侧（got ${JSON.stringify(refHints)?.slice(0, 200)}）`);
    else {
        const hm = /(\d+) 处引用/.exec(String(refHint.label ?? ""));
        if (!hm || Number(hm[1]) < 2) fail(`行内提示的 twice 引用计数不符（label=${refHint.label}）`);
        else notes.push(`引用计数行内提示 OK（twice ${hm[1]} 处引用，位于签名右侧）`);
    }
    /* 默认不再发代码镜头（同一信息不重复出现在行上方） */
    const lensesDefault = await client.request("textDocument/codeLens", { textDocument: { uri: libUri } });
    if (Array.isArray(lensesDefault) && lensesDefault.length) {
        fail(`referenceCounts 默认开启时不应再发 codeLens（got ${lensesDefault.length}）`);
    }
    /* 关闭 referenceCounts → 回退到代码镜头 */
    client.notify("workspace/didChangeConfiguration", {
        settings: { mortise: { inlayHints: { referenceCounts: false } } },
    });
    await new Promise((resolve) => setTimeout(resolve, 200));
    const lenses = await client.request("textDocument/codeLens", { textDocument: { uri: libUri } });
    const twiceLens = (lenses ?? []).find((l) => l.data?.name === "twice");
    if (!twiceLens) fail(`codeLens 未包含 twice（got ${JSON.stringify(lenses)?.slice(0, 200)}）`);
    const resolvedLens = await client.request("codeLens/resolve", twiceLens);
    const lensMatch = /(\d+) 处引用/.exec(String(resolvedLens?.title ?? ""));
    if (!lensMatch || Number(lensMatch[1]) < 2) {
        fail(`codeLens twice 引用计数不符（title=${resolvedLens?.title}）`);
    }
    if (resolvedLens?.command?.command !== "mortise.showReferences") {
        fail(`codeLens 未带 mortise.showReferences 命令（got ${JSON.stringify(resolvedLens?.command)?.slice(0, 160)}）`);
    }
    const lensLocations = resolvedLens.command?.arguments?.[2];
    if (!Array.isArray(lensLocations) || !lensLocations.length) fail("codeLens 命令未附引用位置列表");
    notes.push(`codeLens OK（关闭 referenceCounts 后回退：twice ${lensMatch[1]} 处引用，命令带 ${lensLocations.length} 个位置）`);

    /* 并发 codeLens resolve：同一文档/同一磁盘文件的 refs 只构建一次
     * 每个 resolve 各自扫工作区会把编译器进程与 refs 缓存按并发数放大，真实工程里曾 OOM */
    const fanText = ["package fan;", "", ...Array.from({ length: 8 }, (_, i) => `public s32 fan${i}(s32 x) { return x + ${i}; }`), ""].join("\n");
    const fanPath = join(work, "fan.mortise");
    writeFileSync(fanPath, fanText);
    const fanUsePath = join(work, "fanuse.mortise");
    writeFileSync(fanUsePath, ["package fan;", "", "s32 useAll() {", ...Array.from({ length: 8 }, (_, i) => `    fan${i}(1);`), "    return 0;", "}", ""].join("\n"));
    const fanUri = uriFor(fanPath);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: fanUri, languageId: "mortise", version: 1, text: fanText },
    });
    await new Promise((resolve) => setTimeout(resolve, 200));
    await client.request("mortise/resetStats", {});
    const fanLenses = await client.request("textDocument/codeLens", { textDocument: { uri: fanUri } });
    if (!Array.isArray(fanLenses) || fanLenses.length < 8) {
        fail(`并发 codeLens 用例未拿到 8 个镜头（got ${fanLenses?.length ?? 0}）`);
    } else {
        const t0 = Date.now();
        const fanResolved = await Promise.all(fanLenses.map((lens) => client.request("codeLens/resolve", lens)));
        const firstMs = Date.now() - t0;
        const stats1 = await client.request("mortise/stats", {});
        if (!fanResolved.every((lens) => /\d+ 处引用/.test(String(lens?.title ?? "")))) {
            fail("并发 codeLens resolve 结果缺少引用计数");
        }
        if (Number(stats1?.refs?.docBuilds) > 2) {
            fail(`并发 codeLens 重复构建当前文档 refs：docBuilds=${stats1?.refs?.docBuilds}`);
        }
        if (Number(stats1?.refs?.diskBuilds) > 3) {
            fail(`并发 codeLens 重复构建磁盘 refs：diskBuilds=${stats1?.refs?.diskBuilds}`);
        }
        const t1 = Date.now();
        await Promise.all(fanLenses.map((lens) => client.request("codeLens/resolve", lens)));
        const secondMs = Date.now() - t1;
        const stats2 = await client.request("mortise/stats", {});
        if (Number(stats2?.refs?.builds) !== Number(stats1?.refs?.builds)) {
            fail(`第二次并发 resolve 未命中 refs 缓存：${stats1?.refs?.builds} → ${stats2?.refs?.builds}`);
        }
        notes.push(`并发 codeLens resolve OK（${fanLenses.length} 个，首次 ${firstMs} ms / 二次 ${secondMs} ms，refs 构建 ${stats1?.refs?.builds} 次）`);
    }
    client.notify("workspace/didChangeConfiguration", { settings: { mortise: { inlayHints: { referenceCounts: true } } } });
    await new Promise((resolve) => setTimeout(resolve, 150));
    /* workspace/symbol：工作区符号搜索 */
    const wsSyms = await client.request("workspace/symbol", { query: "twice" });
    if (!Array.isArray(wsSyms) || !wsSyms.length) fail("workspace/symbol 未返回结果");
    if (!wsSyms.some((x) => x.location?.uri === libUri)) fail("workspace/symbol 结果未包含库文件里的 twice");
    if (!wsSyms.every((x) => Number.isInteger(x.kind) && x.location?.range)) fail("workspace/symbol 结果缺少 kind/range");
    notes.push(`workspace/symbol OK（${wsSyms.length} 条）`);

    /* didChangeWatchedFiles：新建文件后索引可见，删除后失效 */
    const watchPath = join(work, "watchme.mortise");
    writeFileSync(watchPath, ["package app;", "class WatchMe { public s32 v; }", ""].join("\n"));
    client.notify("workspace/didChangeWatchedFiles", { changes: [{ uri: uriFor(watchPath), type: 1 }] });
    await new Promise((resolve) => setTimeout(resolve, 200));
    const watchFound = await client.request("workspace/symbol", { query: "WatchMe" });
    if (!Array.isArray(watchFound) || !watchFound.some((x) => x.name === "WatchMe")) {
        fail("didChangeWatchedFiles 后新文件符号未进入索引");
    }
    rmSync(watchPath);
    client.notify("workspace/didChangeWatchedFiles", { changes: [{ uri: uriFor(watchPath), type: 3 }] });
    await new Promise((resolve) => setTimeout(resolve, 200));
    const watchGone = await client.request("workspace/symbol", { query: "WatchMe" });
    if (Array.isArray(watchGone) && watchGone.some((x) => x.name === "WatchMe")) {
        fail("didChangeWatchedFiles 删除文件后索引未失效");
    }
    notes.push("didChangeWatchedFiles OK（新建/删除失效重建）");


    const refLines = refText.split("\n");
    const twiceLine = refLines.findIndex((l) => l.includes("twice("));
    const twiceCol = refLines[twiceLine].indexOf("twice") + 1;
    const wsRefs = await client.request("textDocument/references", {
        textDocument: { uri: refUri },
        position: { line: twiceLine, character: twiceCol },
        context: { includeDeclaration: true },
    });
    if (!Array.isArray(wsRefs) || wsRefs.length < 3) fail(`跨文件 references 少于 3 处（got ${wsRefs?.length}）`);
    if (Array.isArray(wsRefs) && !wsRefs.some((r) => r.uri === libUri)) fail("references 未包含库文件里的声明");
    if (Array.isArray(wsRefs) && !wsRefs.some((r) => r.uri === refUri)) fail("references 未包含当前文档的引用");
    if (Array.isArray(wsRefs) && !wsRefs.some((r) => r.uri === ref2Uri)) fail("references 未包含另一个磁盘消费方");
    notes.push(`跨文件 references OK（${wsRefs?.length ?? 0} 处，精确）`);

    const wsRename = await client.request("textDocument/rename", {
        textDocument: { uri: refUri },
        position: { line: twiceLine, character: twiceCol },
        newName: "thrice",
    });
    const wsChanges = wsRename?.changes ?? {};
    const changedUris = Object.keys(wsChanges);
    for (const want of [libUri, refUri, ref2Uri]) {
        if (!changedUris.includes(want)) fail(`跨文件 rename 缺少 ${want.split("/").pop()}（got ${changedUris.join(",")}）`);
    }
    if (!changedUris.every((u) => wsChanges[u].every((e) => e.newText === "thrice"))) fail("跨文件 rename 的 newText 不对");
    const totalEdits = changedUris.reduce((n, u) => n + wsChanges[u].length, 0);
    if (totalEdits < 3) fail(`跨文件 rename 编辑数过少（${totalEdits}）`);
    notes.push(`跨文件 rename OK（${changedUris.length} 个文件、${totalEdits} 处，精确）`);

    /* 6e 语义引用（--refs-json）：同名不同作用域（两个类都有字段 v）不能被一起重命名 */
    const precisePath = join(work, "precise.mortise");
    const preciseUri = uriFor(precisePath);
    const preciseText = [
        "package lsp.precise;",
        "",
        "class A { public s32 v; public A(s32 x) { this.v = x; } }",
        "class B { public s32 v; public B(s32 x) { this.v = x; } }",
        "",
        "s32 main() {",
        "    A a = new A(1);",
        "    B b = new B(2);",
        "    return a.v + b.v;",
        "}",
        "",
    ].join("\n");
    const preciseWait = waitForDiagnostics(client, preciseUri);
    client.notify("textDocument/didOpen", {
        textDocument: { uri: preciseUri, languageId: "mortise", version: 1, text: preciseText },
    });
    await preciseWait.catch(() => null);
    const preciseLines = preciseText.split("\n");
    const aLine = preciseLines.findIndex((l) => l.includes("class A "));
    const bLine = preciseLines.findIndex((l) => l.includes("class B "));
    const retLine = preciseLines.findIndex((l) => l.includes("return a.v"));
    const aDotV = preciseLines[retLine].indexOf("a.v") + 2;   /* a.v 的 v 列 */
    const bDotV = preciseLines[retLine].indexOf("b.v") + 2;
    const pRename = await client.request("textDocument/rename", {
        textDocument: { uri: preciseUri },
        position: { line: retLine, character: aDotV },
        newName: "w",
    });
    const pEdits = pRename?.changes?.[preciseUri] ?? [];
    const pLines = pEdits.map((e) => e.range.start.line);
    if (pEdits.length < 2) fail(`精确 rename 编辑数过少（got ${pEdits.length}）`);
    if (pEdits.some((e) => e.range.start.line === bLine)) fail("精确 rename 误改到另一个类的同名字段");
    if (pEdits.some((e) => e.range.start.line === retLine && e.range.start.character === bDotV)) fail("精确 rename 误改到 b.v");
    if (!pLines.includes(aLine) || !pLines.includes(retLine)) fail("精确 rename 未覆盖 A.v 声明/or a.v 使用");
    notes.push(`精确 rename OK（${pEdits.length} 处，未波及同名 B.v）`);

    const pDef = await client.request("textDocument/definition", {
        textDocument: { uri: preciseUri },
        position: { line: retLine, character: aDotV },
    });
    const pDefList = Array.isArray(pDef) ? pDef : (pDef ? [pDef] : []);
    if (!pDefList.some((loc) => loc.range?.start?.line === aLine)) fail("精确 definition 未指向 A.v 声明行");
    notes.push("精确 definition OK");

    /* 局部变量 definition 指向变量名（name_loc）：decl 列应为名字起始列 */
    const nlPath = join(work, "nameloc.mortise");
    const nlUri = uriFor(nlPath);
    const nlText = ["package app;", "s32 f() {", "    s32 total = 1;", "    return total;", "}"].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: nlUri, languageId: "mortise", version: 1, text: nlText },
    });
    await new Promise((resolve) => setTimeout(resolve, 150));
    const totalCol = nlText.split("\n")[3].indexOf("total");
    const nlDef = await client.request("textDocument/definition", {
        textDocument: { uri: nlUri },
        position: { line: 3, character: totalCol + 1 },
    });
    const nlLoc = Array.isArray(nlDef) ? nlDef[0] : nlDef;
    if (!nlLoc || nlLoc.uri !== nlUri || nlLoc.range?.start?.line !== 2 || nlLoc.range?.start?.character !== 8) {
        fail(`局部变量 definition 未指向名字（got ${JSON.stringify(nlLoc)?.slice(0, 160)}）`);
    }
    notes.push("local definition name-loc OK");

    /* prepareRename：局部变量声明处（refs-json 的声明行列）与使用处都可重命名 */
    const nlDeclTotal = 8;   /* "    s32 total = 1;" 里 total 的列 */
    const nlPrepDecl = await client.request("textDocument/prepareRename", {
        textDocument: { uri: nlUri },
        position: { line: 2, character: nlDeclTotal + 1 },
    });
    if (nlPrepDecl?.placeholder !== "total" ||
        nlPrepDecl?.range?.start?.line !== 2 || nlPrepDecl?.range?.start?.character !== nlDeclTotal ||
        nlPrepDecl?.range?.end?.character !== nlDeclTotal + "total".length) {
        fail(`prepareRename 局部变量声明处不对（got ${JSON.stringify(nlPrepDecl)?.slice(0, 200)}）`);
    }
    const nlPrepUse = await client.request("textDocument/prepareRename", {
        textDocument: { uri: nlUri },
        position: { line: 3, character: totalCol + 1 },
    });
    if (nlPrepUse?.placeholder !== "total" ||
        nlPrepUse?.range?.start?.line !== 3 || nlPrepUse?.range?.start?.character !== totalCol ||
        nlPrepUse?.range?.end?.character !== totalCol + "total".length) {
        fail(`prepareRename 局部变量使用处不对（got ${JSON.stringify(nlPrepUse)?.slice(0, 200)}）`);
    }
    notes.push("prepareRename 局部变量 OK（声明处与使用处均可）");

    /* typeDefinition：变量/形参的静态类型 → 类声明（refs-json 的 type 字段） */
    const tdPath = join(work, "typedef.mortise");
    const tdUri = uriFor(tdPath);
    const tdText = [
        "package app;",
        "class Point {",
        "    public s32 x;",
        "    public Point(s32 x) { this.x = x; }",
        "}",
        "s32 use(Point p) { return p.x; }",
        "",
    ].join("\n");
    client.notify("textDocument/didOpen", {
        textDocument: { uri: tdUri, languageId: "mortise", version: 1, text: tdText },
    });
    await new Promise((resolve) => setTimeout(resolve, 200));
    const tdLine = tdText.split("\n").findIndex((l) => l.includes("p.x"));
    const tdCol = tdText.split("\n")[tdLine].indexOf("p.x");
    const tdResult = await client.request("textDocument/typeDefinition", {
        textDocument: { uri: tdUri },
        position: { line: tdLine, character: tdCol },
    });
    const tdLoc = Array.isArray(tdResult) ? tdResult[0] : tdResult;
    if (!tdLoc || tdLoc.uri !== tdUri || tdLoc.range?.start?.line !== 1) {
        fail(`typeDefinition 未指向 Point 声明（got ${JSON.stringify(tdLoc)?.slice(0, 160)}）`);
    }
    notes.push("typeDefinition OK（p → Point）");

    /* implementation：基类/接口 → 实现类（extends / implements；symbols-json 的 parent/implements） */
    const implPath = join(work, "implbase.mortise");
    const implUri = uriFor(implPath);
    const implText = [
        "package app;",
        "public class Base { public Base() { } }",
        "public class Derived extends Base { public Derived() { super(); } }",
        "s32 main() { Base b = new Derived(); return 0; }",
        "",
    ].join("\n");
    writeFileSync(implPath, implText);
    client.notify("workspace/didChangeWatchedFiles", { changes: [{ uri: implUri, type: 1 }] });
    await new Promise((resolve) => setTimeout(resolve, 250));
    client.notify("textDocument/didOpen", {
        textDocument: { uri: implUri, languageId: "mortise", version: 1, text: implText },
    });
    await new Promise((resolve) => setTimeout(resolve, 250));
    const implLine = implText.split("\n").findIndex((l) => l.includes("Base b"));
    const implCol = implText.split("\n")[implLine].indexOf("Base b");
    const implResult = await client.request("textDocument/implementation", {
        textDocument: { uri: implUri },
        position: { line: implLine, character: implCol },
    });
    const implLoc = Array.isArray(implResult) ? implResult[0] : implResult;
    if (!implLoc || implLoc.uri !== implUri || implLoc.range?.start?.line !== 2) {
        fail(`implementation 未指向 Derived（got ${JSON.stringify(implResult)?.slice(0, 200)}）`);
    }
    notes.push("implementation OK（Base → Derived）");

    /* 类型层级：Base 的 subtypes → Derived；Derived 的 supertypes → Base */
    const thBaseLine = implText.split("\n").findIndex((l) => l.includes("class Base"));
    const thBaseCol = implText.split("\n")[thBaseLine].indexOf("Base");
    const thBase = await client.request("textDocument/prepareTypeHierarchy", {
        textDocument: { uri: implUri },
        position: { line: thBaseLine, character: thBaseCol },
    });
    if (!Array.isArray(thBase) || thBase[0]?.name !== "Base") fail(`prepareTypeHierarchy 未返回 Base（got ${JSON.stringify(thBase)?.slice(0, 160)}）`);
    const thSubs = await client.request("typeHierarchy/subtypes", { item: thBase[0] });
    if (!Array.isArray(thSubs) || !thSubs.some((x) => x.name === "Derived")) fail(`Base 的 subtypes 缺 Derived（got ${JSON.stringify(thSubs)?.slice(0, 160)}）`);
    const thDerivedLine = implText.split("\n").findIndex((l) => l.includes("class Derived"));
    const thDerivedCol = implText.split("\n")[thDerivedLine].indexOf("Derived");
    const thDerived = await client.request("textDocument/prepareTypeHierarchy", {
        textDocument: { uri: implUri },
        position: { line: thDerivedLine, character: thDerivedCol },
    });
    const thSupers = await client.request("typeHierarchy/supertypes", { item: thDerived?.[0] });
    if (!Array.isArray(thSupers) || !thSupers.some((x) => x.name === "Base")) fail(`Derived 的 supertypes 缺 Base（got ${JSON.stringify(thSupers)?.slice(0, 160)}）`);
    notes.push("type hierarchy OK（Base ↔ Derived）");

    }

    /* 7 关闭 */
    await client.request("shutdown", null);
    client.notify("exit", null);
    const code = await new Promise((res) => child.on("exit", res));
    if (code !== 0) fail(`exit 退出码 ${code}（期望 0）`);
} catch (err) {
    fail(`异常：${err?.message ?? err}`);
} finally {
    try { child.kill(); } catch { /* ignore */ }
    try { rmSync(work, { recursive: true, force: true }); } catch { /* ignore */ }
    if (stderr.trim()) notes.push(`server stderr：\n${stderr.trim().split("\n").slice(-40).join("\n")}`);
}

const passed = problems.length === 0;
console.log(`LSP 端到端：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
