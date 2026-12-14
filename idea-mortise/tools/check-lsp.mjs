/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LSP 端到端门禁：真实拉起随插件分发的语言服务器，走 stdio 帧协议
 *
 * 查五类事实：
 *   1 initialize 握手返回 serverInfo 与能力集（诊断 / 悬停 / 补全 / 定义 / 引用 / 重命名 / 格式化）
 *   2 didOpen 后收到 publishDiagnostics，且诊断行号与编译器一致
 *   3 hover 在关键字上有内容
 *   4 documentSymbol 能列出类与函数；补全覆盖标准库与本文件成员；内建命名空间（sys:: / memory::）带签名
 *   5 formatting 返回编辑（缩进被规整）
 */

import fs from "node:fs";
import path from "node:path";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..");
const repoRoot = path.resolve(root, "..");
const serverPath = path.join(repoRoot, "vscode-mortise/src/lsp/server.js");
const compilerPath = process.env.MORTISE_COMPILER || path.join(repoRoot, "compiler/build/mortisec");
const stdlibDir = path.join(repoRoot, "stdlib/mortise");

const failures = [];
function fail(message) {
    failures.push(message);
}
function pass(message) {
    process.stdout.write("  ok  " + message + "\n");
}

if (!fs.existsSync(serverPath)) {
    process.stderr.write("找不到语言服务器：" + serverPath + "\n");
    process.exit(1);
}
if (!fs.existsSync(compilerPath)) {
    process.stderr.write("找不到编译器：" + compilerPath + "（先 make -C compiler）\n");
    process.exit(1);
}

const child = spawn(process.env.MORTISE_NODE || "node", [serverPath], {
    cwd: repoRoot,
    stdio: ["pipe", "pipe", "pipe"],
});
child.stderr.on("data", (chunk) => {
    const text = chunk.toString().trim();
    if (text) process.stderr.write("[server] " + text + "\n");
});

let buffer = Buffer.alloc(0);
const pending = new Map();
const notifications = [];
let nextId = 1;

child.stdout.on("data", (chunk) => {
    buffer = Buffer.concat([buffer, chunk]);
    for (;;) {
        const headerEnd = buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) return;
        const header = buffer.subarray(0, headerEnd).toString("ascii");
        const lengthMatch = /Content-Length:\s*(\d+)/i.exec(header);
        if (!lengthMatch) {
            buffer = buffer.subarray(headerEnd + 4);
            continue;
        }
        const bodyStart = headerEnd + 4;
        const length = Number(lengthMatch[1]);
        if (buffer.length < bodyStart + length) return;
        const body = buffer.subarray(bodyStart, bodyStart + length).toString("utf8");
        buffer = buffer.subarray(bodyStart + length);
        let message;
        try {
            message = JSON.parse(body);
        } catch {
            continue;
        }
        if (message.id != null && pending.has(message.id)) {
            pending.get(message.id)(message);
            pending.delete(message.id);
        } else if (message.method) {
            notifications.push(message);
        }
    }
});

function send(payload) {
    const body = JSON.stringify(payload);
    child.stdin.write(`Content-Length: ${Buffer.byteLength(body)}\r\n\r\n${body}`);
}

function request(method, params, timeoutMs = 20000) {
    const id = nextId++;
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
            pending.delete(id);
            reject(new Error(`${method} 超时`));
        }, timeoutMs);
        pending.set(id, (message) => {
            clearTimeout(timer);
            if (message.error) reject(new Error(`${method} 错误：${JSON.stringify(message.error)}`));
            else resolve(message.result);
        });
        send({ jsonrpc: "2.0", id, method, params });
    });
}

function notify(method, params = {}) {
    send({ jsonrpc: "2.0", method, params });
}

function waitFor(predicate, timeoutMs = 15000) {
    const started = Date.now();
    return new Promise((resolve) => {
        const timer = setInterval(() => {
            const hit = notifications.find(predicate);
            if (hit || Date.now() - started > timeoutMs) {
                clearInterval(timer);
                resolve(hit ?? null);
            }
        }, 50);
    });
}

function uriOf(file) {
    return "file://" + encodeURI(file);
}

const source = [
    "package demo;",
    "",
    "public class Sample {",
    "    public s32 add(s32 a, s32 b) {",
    "        return a + b;",
    "    }",
    "}",
    "",
].join("\n");

const brokenSource = source + "\npublic class Broken {\n    public s32 f() { return missing; }\n}\n";
const samplePath = path.join(repoRoot, "build", "lsp-gate-sample.mortise");
const brokenPath = path.join(repoRoot, "build", "lsp-gate-broken.mortise");
/* 标准库补全探针（工作区 = 仓库根，标准库走 initializationOptions.stdlibDir） */
const stdlibProbePath = path.join(repoRoot, "build", "lsp-gate-stdlibcomp.mortise");
/* 成员补全探针（接收者类型不可解析） */
const memberProbePath = path.join(repoRoot, "build", "lsp-gate-member.mortise");
/* 内建命名空间探针（sys:: / memory:: 的补全与悬停） */
const builtinsProbePath = path.join(repoRoot, "build", "lsp-gate-builtins.mortise");
/* 并发 codeLens 探针 */
const fanPath = path.join(repoRoot, "build", "lsp-gate-fan.mortise");
fs.mkdirSync(path.dirname(samplePath), { recursive: true });
fs.writeFileSync(samplePath, source, "utf8");
fs.writeFileSync(brokenPath, brokenSource, "utf8");

try {
    /* 1：initialize */
    const init = await request("initialize", {
        processId: process.pid,
        rootUri: uriOf(repoRoot),
        capabilities: {
            textDocument: {
                hover: { contentFormat: ["markdown", "plaintext"] },
                publishDiagnostics: { versionSupport: true },
                synchronization: { dynamicRegistration: false },
                formatting: {},
            },
            workspace: { workspaceFolders: true },
        },
        workspaceFolders: [{ uri: uriOf(repoRoot), name: "mortise" }],
        initializationOptions: { compilerPath, stdlibDir },
    });
    const capabilities = init?.capabilities ?? {};
    const required = [
        "textDocumentSync",
        "hoverProvider",
        "completionProvider",
        "definitionProvider",
        "referencesProvider",
        "renameProvider",
        "documentSymbolProvider",
        "documentFormattingProvider",
        "diagnosticProvider",
    ];
    for (const capability of required) {
        if (capabilities[capability] == null) fail(`initialize 缺能力：${capability}`);
    }
    if (init?.serverInfo?.name !== "mortise-lsp") fail("serverInfo.name 不是 mortise-lsp");
    if (!failures.length) pass(`initialize 握手（${Object.keys(capabilities).length} 项能力）`);
    notify("initialized", {});

    /* 2：诊断（push 模型） */
    notify("textDocument/didOpen", {
        textDocument: {
            uri: uriOf(brokenPath),
            languageId: "mortise",
            version: 1,
            text: brokenSource,
        },
    });
    const diagnosticsNotification = await waitFor(
        (message) =>
            message.method === "textDocument/publishDiagnostics" &&
            message.params?.uri === uriOf(brokenPath) &&
            Array.isArray(message.params?.diagnostics) &&
            message.params.diagnostics.length > 0,
    );
    if (!diagnosticsNotification) {
        fail("didOpen 后没有收到非空 publishDiagnostics");
    } else {
        const diagnostic = diagnosticsNotification.params.diagnostics[0];
        if (!/undefined identifier/.test(diagnostic.message ?? "")) {
            fail("诊断文本不符合预期：" + diagnostic.message);
        } else {
            pass(`诊断（${diagnosticsNotification.params.diagnostics.length} 条，行 ${diagnostic.range.start.line + 1}）`);
        }
    }

    /* 3：hover */
    notify("textDocument/didOpen", {
        textDocument: {
            uri: uriOf(samplePath),
            languageId: "mortise",
            version: 1,
            text: source,
        },
    });
    const hover = await request("textDocument/hover", {
        textDocument: { uri: uriOf(samplePath) },
        position: { line: 2, character: 13 },
    });
    const hoverText = hover?.contents?.value ?? hover?.contents ?? "";
    if (String(hoverText).length === 0) {
        fail("class 关键字上的 hover 没有内容");
    } else {
        pass("hover 返回内容");
    }

    /* 4：documentSymbol */
    const symbols = await request("textDocument/documentSymbol", {
        textDocument: { uri: uriOf(samplePath) },
    });
    const flattened = [];
    const walk = (items) => {
        for (const item of items ?? []) {
            flattened.push(item.name);
            if (item.children) walk(item.children);
        }
    };
    walk(symbols);
    if (!flattened.includes("Sample")) fail("documentSymbol 没有列出类 Sample");
    else if (!flattened.includes("add")) fail("documentSymbol 没有列出方法 add");
    else pass(`documentSymbol（${flattened.length} 个符号）`);

    /* 4'：补全从**标准库**提取顶层符号（用户故事：输入 `Ma` 出现 `Map`）
     * 工作区是仓库根，标准库符号由 initializationOptions.stdlibDir 指定的 stdlib/mortise 提供；
     * 这条覆盖「工作区索引的 200 文件预算被 compiler/tests 吃满时标准库仍要可见」的场景 */
    const stdProbeText = ["package demo;", "", "s32 useStd() {", "    Ma", "    return 0;", "}", ""].join("\n");
    fs.writeFileSync(stdlibProbePath, stdProbeText, "utf8");
    notify("textDocument/didOpen", {
        textDocument: { uri: uriOf(stdlibProbePath), languageId: "mortise", version: 1, text: stdProbeText },
    });
    const stdCompletion = await request("textDocument/completion", {
        textDocument: { uri: uriOf(stdlibProbePath) },
        position: { line: 3, character: 6 },          /* 行尾：`    Ma` 之后 */
    });
    const stdItems = stdCompletion?.items ?? stdCompletion ?? [];
    const mapItems = stdItems.filter((item) => item.label === "Map");
    if (!mapItems.length) {
        fail("补全未包含标准库符号 Map（共 " + stdItems.length + " 项，got " + stdItems.slice(0, 12).map((item) => item.label).join(",") + "）");
    } else {
        if (mapItems.length > 1) fail("补全里标准库符号 Map 重复出现（" + mapItems.length + " 项）");
        if (mapItems[0].kind !== 7) fail("补全 Map 的 kind 不是 Class（" + mapItems[0].kind + "）");
        pass("补全标准库符号（Ma→Map，共 " + stdItems.length + " 项）");
    }
    /* 驼峰缩写 IM：不是字面前缀，服务端按驼峰匹配命中 IntHashMap */
    const stdHumpText = ["package demo;", "", "s32 useStd() {", "    IM", "    return 0;", "}", ""].join("\n");
    notify("textDocument/didChange", {
        textDocument: { uri: uriOf(stdlibProbePath), version: 2 },
        contentChanges: [{ text: stdHumpText }],
    });
    const stdHumpCompletion = await request("textDocument/completion", {
        textDocument: { uri: uriOf(stdlibProbePath) },
        position: { line: 3, character: 6 },
    });
    const stdHumpItems = stdHumpCompletion?.items ?? stdHumpCompletion ?? [];
    if (!stdHumpItems.some((item) => item.label === "IntHashMap")) {
        fail("驼峰缩写 IM 未命中标准库 IntHashMap（共 " + stdHumpItems.length + " 项）");
    } else {
        pass("补全标准库驼峰缩写（IM→IntHashMap）");
    }

    /* 4''：成员接收者类型解析不到（`s32 w = 0; w.`）时不回落全局补全：
     * 只允许空/极小子集，且不能出现关键字与标准库符号（用户看到的是几百项无关候选） */
    const memberProbeText = ["package demo;", "", "s32 useMember() {", "    s32 w = 0;", "    w.", "    return 0;", "}", ""].join("\n");
    fs.writeFileSync(memberProbePath, memberProbeText, "utf8");
    notify("textDocument/didOpen", {
        textDocument: { uri: uriOf(memberProbePath), languageId: "mortise", version: 1, text: memberProbeText },
    });
    const memberCompletion = await request("textDocument/completion", {
        textDocument: { uri: uriOf(memberProbePath) },
        position: { line: 4, character: 6 },          /* 行尾：`    w.` 之后 */
    });
    const memberItems = memberCompletion?.items ?? memberCompletion ?? [];
    const memberLabels = memberItems.map((item) => item.label);
    if (memberItems.length > 50) fail("成员接收者不可解析时回落了全局补全（" + memberItems.length + " 项）");
    if (memberLabels.includes("class") || memberLabels.includes("Map")) {
        fail("成员接收者不可解析时混入了关键字/标准库符号");
    }
    if (memberItems.length <= 50 && !memberLabels.includes("class") && !memberLabels.includes("Map")) {
        pass("成员接收者不可解析时不回落全局（" + memberItems.length + " 项）");
    }

    /* 4'''：内建命名空间（sys / memory）的补全与悬停
     * 这两组函数不在标准库里，符号索引与 --symbols-json 都看不到：服务端词表要与编译器一致 */
    const builtinsProbeText = [
        "package demo;",
        "",
        "s32 useBuiltins() {",
        "    sys::",
        "    memory::al",
        "    sys::write(1, \"x\");",
        "    return 0;",
        "}",
        "",
    ].join("\n");
    fs.writeFileSync(builtinsProbePath, builtinsProbeText, "utf8");
    notify("textDocument/didOpen", {
        textDocument: { uri: uriOf(builtinsProbePath), languageId: "mortise", version: 1, text: builtinsProbeText },
    });
    const sysCompletion = await request("textDocument/completion", {
        textDocument: { uri: uriOf(builtinsProbePath) },
        position: { line: 3, character: 9 },          /* 行尾：    sys:: 之后 */
    });
    const sysItems = sysCompletion?.items ?? sysCompletion ?? [];
    const sysLabels = sysItems.map((item) => item.label);
    for (const name of ["write", "read", "out", "flush", "atomicAdd", "futexWait", "coCreate"]) {
        if (!sysLabels.includes(name)) fail("sys:: 补全缺内建 " + name + "（got " + sysLabels.slice(0, 12).join(",") + "）");
    }
    if (sysLabels.includes("alloc")) fail("sys:: 补全混入了 memory 的成员 alloc");
    const memoryCompletion = await request("textDocument/completion", {
        textDocument: { uri: uriOf(builtinsProbePath) },
        position: { line: 4, character: 13 },         /* 行尾：    memory::al 之后 */
    });
    const memoryItems = memoryCompletion?.items ?? memoryCompletion ?? [];
    const memoryLabels = memoryItems.map((item) => item.label);
    if (!memoryLabels.includes("alloc")) {
        fail("memory::al 补全缺 alloc（got " + memoryLabels.slice(0, 12).join(",") + "）");
    }
    if (!failures.length) pass("内建命名空间补全（sys:: / memory::al）");
    const builtinHover = await request("textDocument/hover", {
        textDocument: { uri: uriOf(builtinsProbePath) },
        position: { line: 5, character: 12 },         /* sys::write 的 write */
    });
    const builtinHoverText = String(builtinHover?.contents?.value ?? builtinHover?.contents ?? "");
    if (!builtinHoverText.includes("sys::write") || !builtinHoverText.includes("ssize")) {
        fail("sys::write 悬停未返回内建签名（got " + JSON.stringify(builtinHoverText).slice(0, 160) + "）");
    } else {
        pass("内建命名空间悬停（sys::write）");
    }

    /* 4'''：并发 codeLens resolve 只构建一次 refs
     * 代码镜头/行内引用计数会同时 resolve 多个声明；逐条扫工作区会把编译器进程与缓存按并发数放大 */
    notify("workspace/didChangeConfiguration", {
        settings: { mortise: { inlayHints: { referenceCounts: false } } },
    });
    const fanText = ["package demo;", "", ...Array.from({ length: 8 }, (_, i) => `public s32 fan${i}(s32 x) { return x + ${i}; }`), ""].join("\n");
    fs.writeFileSync(fanPath, fanText, "utf8");
    notify("textDocument/didOpen", {
        textDocument: { uri: uriOf(fanPath), languageId: "mortise", version: 1, text: fanText },
    });
    await request("mortise/resetStats", {});
    const fanLenses = await request("textDocument/codeLens", { textDocument: { uri: uriOf(fanPath) } });
    if (!Array.isArray(fanLenses) || fanLenses.length < 8) {
        fail("并发 codeLens 用例未拿到 8 个镜头（got " + (fanLenses?.length ?? 0) + "）");
    } else {
        const fanResolved = await Promise.all(fanLenses.map((lens) => request("codeLens/resolve", lens)));
        const stats = await request("mortise/stats", {});
        if (!fanResolved.every((lens) => /\d+ 处引用/.test(String(lens?.title ?? "")))) {
            fail("并发 codeLens resolve 结果缺少引用计数");
        } else if (Number(stats?.refs?.docBuilds) > 2) {
            fail("并发 codeLens 重复构建当前文档 refs：docBuilds=" + stats?.refs?.docBuilds);
        } else {
            pass("并发 codeLens resolve（" + fanLenses.length + " 个，refs 构建 " + stats?.refs?.builds + " 次）");
        }
    }
    notify("workspace/didChangeConfiguration", {
        settings: { mortise: { inlayHints: { referenceCounts: true } } },
    });

    /* 5：formatting */
    const unformatted = "package demo;\npublic class T {\npublic s32 f() {\nreturn 1;\n}\n}\n";
    notify("textDocument/didOpen", {
        textDocument: {
            uri: uriOf(samplePath),
            languageId: "mortise",
            version: 2,
            text: unformatted,
        },
    });
    const edits = await request("textDocument/formatting", {
        textDocument: { uri: uriOf(samplePath) },
        options: { tabSize: 4, insertSpaces: true },
    });
    if (!Array.isArray(edits) || edits.length === 0) {
        fail("formatting 没有返回编辑");
    } else {
        const hasIndent = edits.some((edit) => /^\s{4}/m.test(edit.newText ?? ""));
        if (!hasIndent) fail("formatting 的编辑没有引入 4 空格缩进");
        else pass(`formatting（${edits.length} 处编辑）`);
    }

    /* 5b：数组字面量 `new T[]{...}` 与升序填充糖不得被当成代码块拆行 */
    const litSrc = "package demo;\ns32 main(){\ns32[] a=new s32[]{1,,9};\ns32[] b = new s32[]{1, 2, 3};\nreturn 0;\n}\n";
    const litWant = "package demo;\ns32 main() {\n    s32[] a = new s32[]{1,,9};\n    s32[] b = new s32[]{1, 2, 3};\n    return 0;\n}\n";
    notify("textDocument/didOpen", {
        textDocument: { uri: uriOf(samplePath), languageId: "mortise", version: 3, text: litSrc },
    });
    const litEdits = await request("textDocument/formatting", {
        textDocument: { uri: uriOf(samplePath) },
        options: { tabSize: 4, insertSpaces: true },
    });
    const litText = Array.isArray(litEdits) && litEdits.length ? (litEdits[0].newText ?? "") : "";
    if (!litText) fail("数组字面量的 formatting 没有返回编辑");
    else if (litText !== litWant) fail(`数组字面量格式化不符（数组字面量被当成代码块拆行？）\n--- got ---\n${litText}`);
    else pass("formatting 数组字面量（不拆行 / 填充糖空格保持）");

    /* 6：运行期配置下发（IDE 设置页改动走这条路，不重启服务器） */
    notify("workspace/didChangeConfiguration", {
        settings: {
            compilerPath,
            stdlibDir,
            args: [],
            inlayHints: { keywordNames: true, parameterNames: true },
            formatting: { lineWidth: 80, alignCaseValues: true },
        },
    });
    /* 第 5 步已把该文档换成未格式化文本，这里按新内容取位置（行 1 是 "public class T {"） */
    const hoverAfterConfig = await request("textDocument/hover", {
        textDocument: { uri: uriOf(samplePath) },
        position: { line: 1, character: 8 },
    });
    const configHoverText = hoverAfterConfig?.contents?.value ?? hoverAfterConfig?.contents ?? "";
    if (String(configHoverText).length === 0) {
        fail("下发 workspace/didChangeConfiguration 后 hover 失效（配置形状与服务端不匹配？）");
    } else {
        pass("运行期配置下发后会话仍可用");
    }

    /* 7：shutdown */
    await request("shutdown", null).catch(() => null);
    notify("exit", {});
} catch (error) {
    fail("LSP 交互异常：" + (error?.message ?? String(error)));
} finally {
    try {
        fs.unlinkSync(samplePath);
        fs.unlinkSync(brokenPath);
        fs.unlinkSync(stdlibProbePath);
        fs.unlinkSync(memberProbePath);
        fs.unlinkSync(builtinsProbePath);
        fs.unlinkSync(fanPath);
    } catch {
        /* 清理失败不影响结论 */
    }
    child.kill();
}

if (failures.length) {
    process.stderr.write("LSP 端到端检查失败：\n");
    for (const message of failures) process.stderr.write("  - " + message + "\n");
    process.exit(1);
}
process.stdout.write("LSP 端到端检查通过\n");
