#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Mortise MCP 服务器（stdio 传输，零依赖）
 *
 * 协议：JSON-RPC 2.0，每行一条消息（MCP stdio transport 的 newline-delimited JSON）
 * 能力：tools（mortise.* 工具）+ resources（仓库文档 / 标准库 API 与源码，只读）
 *
 * 启动：
 *   node src/mcp/server.mjs [--root <工作区>] [--compiler <mortisec>] [--help] [--version]
 * 或由 MCP 客户端在配置里拉起（见 README「MCP 服务器」一节）
 *
 * 约束：
 *  - stdout 只写协议消息；日志写 stderr（MORTISE_MCP_DEBUG=1 时更详细）；
 *  - 工具收到的路径必须在 --root 工作区内（防止越权读写）；
 *  - 所有编译器调用都是 argv 直传，不经过 shell
 */
import { readdirSync, readFileSync, statSync } from "node:fs";
import { join } from "node:path";
import readline from "node:readline";

import { extensionRoot, pathInsideAny, resolveCompiler, resolveRoots } from "./compiler-bridge.mjs";
import { TOOL_DEFS, ToolError, createHandlers } from "./tools.mjs";

const SUPPORTED_PROTOCOLS = ["2025-06-18", "2025-03-26", "2024-11-05"];
const DEFAULT_PROTOCOL = SUPPORTED_PROTOCOLS[0];
const SERVER_NAME = "mortise-mcp";
const DEBUG = process.env.MORTISE_MCP_DEBUG === "1";

let extVersion = "0.2.0";
try {
    extVersion = JSON.parse(readFileSync(join(extensionRoot, "package.json"), "utf8")).version || extVersion;
} catch { /* ignore */ }

const SERVER_INFO = {
    name: SERVER_NAME,
    title: "Mortise（VS Code 扩展随附的 MCP 服务器）",
    version: extVersion,
};

/* MCP 日志：客户端用 logging/setLevel 设最低级别，服务器用
 * notifications/message 推送结构化日志
 * 级别顺序沿用 syslog：debug < info < notice < warning < error < critical < alert < emergency */
const LOG_LEVELS = ["debug", "info", "notice", "warning", "error", "critical", "alert", "emergency"];
let logLevel = "info";

function levelEnabled(level) {
    const a = LOG_LEVELS.indexOf(level);
    const b = LOG_LEVELS.indexOf(logLevel);
    if (a < 0 || b < 0) return true;
    return a >= b;
}

/* 日志发送器由 main() 注入；未注入时静默（--help 等早期路径） */
let logSink = null;
function setLogSink(fn) { logSink = fn; }
function logMessage(level, data, logger) {
    if (!levelEnabled(level)) return;
    if (!logSink) return;
    try { logSink({ level, logger: logger ?? "mortise-mcp", data }); } catch { /* ignore */ }
}

/* 内置 MCP prompts：常见工作流的工具调用顺序 */
const PROMPTS = [
    {
        name: "check-file",
        title: "检查单个 Mortise 文件",
        description: "指定文件的语义检查与修复建议（基于 mortise_check 的 JSON 诊断）",
        arguments: [{ name: "path", description: "工作区内的 .mortise/.mor 路径", required: true }],
        build: (args) => [
            `用 mortise_check 检查文件 \`${args.path ?? "<path>"}\`（warnings=true）`,
            "然后：1) 按行列汇总诊断（1-based）；2) 对每条错误给出最小修复建议；3) 无诊断时指出该文件通过的检查",
            "文件不做修改，除非明确要求",
        ],
    },
    {
        name: "fix-file",
        title: "修复单个文件的诊断",
        description: "用 mortise_check 找诊断并逐个修复，每轮修复后重跑检查",
        arguments: [{ name: "path", description: "工作区内的 .mortise/.mor 路径", required: true }],
        build: (args) => [
            `循环修复文件 \`${args.path ?? "<path>"}\`：`,
            "1) 调 mortise_check（path 模式、warnings=true）拿诊断；",
            "2) 一次只改一处最小代码（不重排格式、不动无关代码）；",
            "3) 重新检查确认该条消失、且没有引入新问题；",
            "4) 重复直到诊断数为 0，最后用 mortise_run 或 mortise_build 验证仍可构建",
        ],
    },
    {
        name: "workspace-health",
        title: "工作区体检",
        description: "整个工作区的诊断汇总，按文件排序给出优先修复清单",
        arguments: [{ name: "limit", description: "最多检查的文件数（默认 50）", required: false }],
        build: (args) => [
            `用 mortise_workspace_check 体检整个工作区（limit=${args.limit ?? "50"}，warnings=true）`,
            "然后：1) 给出「文件 → 诊断数」汇总表（按诊断数降序）；2) 列出前 5 条最值得先修的诊断及原因；3) 为 0 时说明检查的文件数与耗时",
            "可用 mortise_workspace_symbols 了解项目结构",
        ],
    },
    {
        name: "explain-code",
        title: "解释一段 Mortise 代码",
        description: "结合符号、引用、词法信息解释文件结构与关键逻辑",
        arguments: [{ name: "path", description: "工作区内的 .mortise/.mor 路径", required: true }],
        build: (args) => [
            `解释文件 \`${args.path ?? "<path>"}\`：先用 mortise_symbols 取声明结构、mortise_refs 取引用/调用关系（docOnly=false 可看全量）`,
            "输出：1) 顶层结构（类/接口/函数）；2) 关键数据流；3) 所有权/借用或格式化约束（参考 mortise://docs 与 mortise://spec 资源）",
        ],
    },
    {
        name: "format-file",
        title: "格式化约束检查",
        description: "内置格式化器的格式化规则检查与差异",
        arguments: [{ name: "path", description: "工作区内的 .mortise/.mor 路径", required: true }],
        build: (args) => [
            `读取 \`${args.path ?? "<path>"}\` 的内容，用 mortise_format 格式化（lineWidth=100），比较差异并只列出需要改动的地方（不直接写回）`,
            "如需应用，列出将写回的行，等确认",
        ],
    },
];

const INSTRUCTIONS =
    "Mortise 语言工具链：可在工作区里检查/编译/运行 Mortise 程序、格式化源码、读取符号/依赖/词法 JSON，" +
    "并读取仓库文档与标准库源码（resources）；路径参数都相对工作区根目录；" +
    "mortise_run 的程序 stdin 与服务器协议通道隔离";

function log(...parts) {
    if (DEBUG) process.stderr.write(`[mortise-mcp] ${parts.join(" ")}\n`);
}

/* ---------- CLI 参数 ---------- */

function parseCli(argv) {
    /* `--root` 可重复：每个工作区根都作为工具的合法边界（多根工作区） */
    const out = { roots: [], compiler: "", help: false, version: false };
    for (let i = 0; i < argv.length; i++) {
        const a = argv[i];
        if (a === "--root") { const v = argv[++i] ?? ""; if (v) out.roots.push(v); continue; }
        if (a.startsWith("--root=")) { const v = a.slice("--root=".length); if (v) out.roots.push(v); continue; }
        if (a === "--compiler") { out.compiler = argv[++i] ?? ""; continue; }
        if (a.startsWith("--compiler=")) { out.compiler = a.slice("--compiler=".length); continue; }
        if (a === "--help" || a === "-h") { out.help = true; continue; }
        if (a === "--version") { out.version = true; continue; }
        throw new Error(`未知参数：${a}（支持 --root/--compiler/--help/--version）`);
    }
    return out;
}

function usage() {
    return [
        "usage: node src/mcp/server.mjs [--root <工作区>]... [--compiler <mortisec>] [--help] [--version]",
        "",
        "MCP（Model Context Protocol）stdio 服务器：JSON-RPC 2.0，每行一条消息",
        "  --root      工具路径的边界，**可重复**（多根工作区；默认 $MORTISE_ROOT，其次当前目录）",
        "  --compiler  mortisec 路径（默认 $MORTISE_COMPILER，其次 PATH、<root>/compiler/build）",
        "  工具：mortise_version / check / build / run / format / symbols / deps / tokens",
        "  资源：mortise://docs/*、mortise://intro、mortise://spec、mortise://stdlib/api、mortise://stdlib/source/*",
        "调试：MORTISE_MCP_DEBUG=1 时把日志写到 stderr（stdout 只走协议）",
    ].join("\n");
}

/* ---------- 资源（只读） ---------- */

function discoverResources(root) {
    const map = new Map();
    const add = (abs, uri, name, mimeType) => {
        try {
            if (!statSync(abs).isFile()) return;
            map.set(uri, { abs, name, mimeType });
        } catch { /* ignore */ }
    };
    const addDir = (dir, filter, uriOf, nameOf, mimeType) => {
        let entries = [];
        try { entries = readdirSync(dir).sort(); } catch { return; }
        for (const f of entries) {
            if (!filter(f)) continue;
            add(join(dir, f), uriOf(f), nameOf(f), mimeType);
        }
    };

    addDir(join(root, "docs"), (f) => f.endsWith(".md"),
        (f) => `mortise://docs/${f.slice(0, -3)}`, (f) => `docs/${f}`, "text/markdown");
    add(join(root, "mortise.md"), "mortise://intro", "项目简介（mortise.md）", "text/markdown");
    add(join(root, "mortise-spec.md"), "mortise://spec", "语言规范（mortise-spec.md）", "text/markdown");
    add(join(root, "stdlib", "README.md"), "mortise://stdlib/api", "标准库 API 总览", "text/markdown");
    /* 标准库源码：分层布局（`lang/`、`util/`、`util/concurrent/`…），根下只有子目录 ⇒ 递归；
     * URI 用相对 `stdlib/mortise` 的路径，如 `mortise://stdlib/source/util/list` */
    const addStdlibTree = (dir, rel) => {
        let entries = [];
        try { entries = readdirSync(dir, { withFileTypes: true }); } catch { return; }
        entries.sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
        for (const ent of entries) {
            if (ent.name.startsWith(".")) continue;
            const full = join(dir, ent.name);
            const childRel = rel ? `${rel}/${ent.name}` : ent.name;
            if (ent.isDirectory()) { addStdlibTree(full, childRel); continue; }
            if (!ent.isFile() || !ent.name.endsWith(".mortise")) continue;
            add(full, `mortise://stdlib/source/${childRel.slice(0, -8)}`, `标准库源码 ${childRel}`, "text/plain");
        }
    };
    addStdlibTree(join(root, "stdlib", "mortise"), "");
    return map;
}

/* ---------- JSON-RPC over stdio ---------- */

function main() {
    let cli;
    try {
        cli = parseCli(process.argv.slice(2));
    } catch (err) {
        process.stderr.write(`mortise-mcp: ${err.message}\n`);
        process.exit(2);
    }
    if (cli.help) { process.stdout.write(usage() + "\n"); return; }
    if (cli.version) {
        process.stdout.write(`${SERVER_NAME} ${extVersion}（协议 ${SUPPORTED_PROTOCOLS.join(" / ")}）\n`);
        return;
    }

    let roots;
    try {
        roots = resolveRoots(cli.roots);
    } catch (err) {
        process.stderr.write(`mortise-mcp: ${err.message}\n`);
        process.exit(2);
    }
    const root = roots[0];
    let compiler = "";
    try {
        compiler = resolveCompiler(root, cli.compiler);
    } catch (err) {
        /* 编译器缺失不阻塞启动：initialize / tools/list / resources 仍可用，调用编译类工具时再报错 */
        process.stderr.write(`mortise-mcp: 警告：${err.message}\n`);
    }
    const resources = discoverResources(root);
    const handlers = createHandlers({ root, roots, compiler });
    log(`roots=${roots.join(",")}`, `compiler=${compiler || "(未找到)"}`, `resources=${resources.size}`, `prompts=${PROMPTS.length}`);

    let clientProtocol = "";

    /* ---------- 请求取消----------
     * 客户端发 `notifications/cancelled {requestId}` 时，abort 对应请求的 AbortController：
     * 工具里跑的编译器/程序子进程收到 SIGKILL，随后请求以 -32800（RequestCancelled）收尾 */
    const inFlight = new Map();   /* id → AbortController */

    /* ---------- 资源订阅----------
     * `resources/subscribe` 登记 URI，之后后台每 `MORTISE_MCP_WATCH_MS`（默认 1000ms，>=200）
     * 检查一次文件指纹（mtime + size）；变化时推 `notifications/resources/updated`
     * 只允许订阅「已知资源」（静态资源或工作区文件模板解析出的工作区内文件） */
    const subscriptions = new Map();   /* uri → { fingerprint, kind } */
    let watchTimer = null;
    const WATCH_MS = Math.max(200, Number(process.env.MORTISE_MCP_WATCH_MS) || 1000);

    const fingerprintOf = (absPath) => {
        try {
            const st = statSync(absPath);
            return `${st.mtimeMs}:${st.size}`;
        } catch {
            return "missing";
        }
    };
    /* 解析一个 uri：静态资源直接查表；工作区模板还原出绝对路径 */
    const resolveSubscribable = (uri) => {
        if (resources.has(uri)) return { kind: "static", path: null, fingerprint: "" };
        const prefix = "mortise://workspace/";
        if (typeof uri === "string" && uri.startsWith(prefix)) {
            const rel = decodeURIComponent(uri.slice(prefix.length));
            try {
                const abs = pathInsideAny(roots, rel, { mustExist: true, what: "工作区文件" });
                return { kind: "workspace", path: abs, fingerprint: fingerprintOf(abs) };
            } catch {
                return null;
            }
        }
        return null;
    };
    const notifyUpdated = (uri) => send({
        jsonrpc: "2.0", method: "notifications/resources/updated", params: { uri },
    });
    const startWatcher = () => {
        if (watchTimer) return;
        watchTimer = setInterval(() => {
            for (const [uri, info] of subscriptions) {
                if (info.kind !== "workspace" || !info.path) continue;
                const next = fingerprintOf(info.path);
                if (info.fingerprint && next !== info.fingerprint) {
                    info.fingerprint = next;
                    notifyUpdated(uri);
                } else if (!info.fingerprint) {
                    info.fingerprint = next;
                }
            }
        }, WATCH_MS);
        if (typeof watchTimer.unref === "function") watchTimer.unref();
    };
    const stopWatcher = () => {
        if (watchTimer) { clearInterval(watchTimer); watchTimer = null; }
    };

    const send = (obj) => {
        try {
            process.stdout.write(JSON.stringify(obj) + "\n");
        } catch (err) {
            log("write failed:", err?.message ?? err);
        }
    };
    const sendResult = (id, result) => send({ jsonrpc: "2.0", id, result });
    /* 日志走 notifications/message（不占 id，不影响请求/响应配对） */
    setLogSink((payload) => send({ jsonrpc: "2.0", method: "notifications/message", params: payload }));
    const sendError = (id, code, message, data) => {
        const error = { code, message };
        if (data !== undefined) error.data = data;
        send({ jsonrpc: "2.0", id, error });
    };

    const negotiateProtocol = (requested) => {
        const v = typeof requested === "string" ? requested : "";
        return SUPPORTED_PROTOCOLS.includes(v) ? v : DEFAULT_PROTOCOL;
    };

    const handleRequest = async (id, method, params, signal = null) => {
        switch (method) {
            case "initialize": {
                clientProtocol = params?.protocolVersion ?? "";
                return sendResult(id, {
                    protocolVersion: negotiateProtocol(clientProtocol),
                    capabilities: {
                        tools: { listChanged: false },
                        resources: { subscribe: true, listChanged: false },
                        logging: {},
                    },
                    serverInfo: SERVER_INFO,
                    instructions: INSTRUCTIONS,
                });
            }
            case "ping":
                return sendResult(id, {});
            case "tools/list":
                return sendResult(id, { tools: TOOL_DEFS });
            case "tools/call": {
                const name = params?.name;
                if (typeof name !== "string" || !name) return sendError(id, -32602, "tools/call 缺少 name");
                const handler = handlers[name];
                if (!handler) return sendError(id, -32602, `未知工具：${name}`);
                const args = params?.arguments ?? {};
                if (args !== null && typeof args !== "object") return sendError(id, -32602, "arguments 必须是对象");
                const startedAt = Date.now();
                handlers.ctx.signal = signal;
                /* MCP 进度：客户端在 params._meta.progressToken 里给 token，
                 * 工具实现若调用 ctx.reportProgress 就会推 notifications/progress */
                const token = params?._meta?.progressToken;
                handlers.ctx.reportProgress = token === undefined || token === null
                    ? null
                    : (progress, total, message) => send({
                        jsonrpc: "2.0",
                        method: "notifications/progress",
                        params: {
                            progressToken: token,
                            progress,
                            ...(total === undefined ? {} : { total }),
                            ...(message ? { message: String(message) } : {}),
                        },
                    });
                try {
                    const result = await handler(args);
                    /* 取消发生在工具内部被 SIGKILL 收尾、但工具没抛错的情况也要如实回报 */
                    if (signal?.aborted) {
                        logMessage("notice", `tools/call ${name} 已被客户端取消（${Date.now() - startedAt} ms）`, "mortise-mcp");
                        sendError(id, -32800, "请求已取消");
                        return;
                    }
                    logMessage("debug", `tools/call ${name} 完成（${Date.now() - startedAt} ms）`, "mortise-mcp");
                    const isObject = result !== null && typeof result === "object" && !Array.isArray(result);
                    const text = typeof result === "string" ? result : JSON.stringify(result, null, 2);
                    const payload = { content: [{ type: "text", text }], isError: false };
                    /* MCP 2025-06-18：结构化结果（与 content 文本等价；客户端可直接消费对象） */
                    if (isObject) payload.structuredContent = result;
                    return sendResult(id, payload);
                } catch (err) {
                    if (signal?.aborted) {
                        logMessage("notice", `tools/call ${name} 已被客户端取消`, "mortise-mcp");
                        sendError(id, -32800, "请求已取消");
                        return;
                    }
                    logMessage("warning", `tools/call ${name} 失败（${Date.now() - startedAt} ms）：${err?.message ?? err}`, "mortise-mcp");
                    const msg = err instanceof ToolError ? err.message : `工具执行失败：${err?.message ?? err}`;
                    log(`tool ${name} failed:`, msg);
                    return sendResult(id, { content: [{ type: "text", text: `错误：${msg}` }], isError: true });
                }
            }
            case "resources/list":
                return sendResult(id, {
                    resources: [...resources.entries()].map(([uri, r]) => ({
                        uri, name: r.name, mimeType: r.mimeType,
                    })),
                });
            case "resources/templates/list":
                return sendResult(id, {
                    resourceTemplates: [{
                        uriTemplate: "mortise://workspace/{+path}",
                        name: "工作区文件（只读，文本）",
                        description: "读取 --root 工作区内任意相对路径的文本文件（.mortise/.mor/.md/.json 等，≤2 MiB）",
                        mimeType: "text/plain",
                    }],
                });
            case "resources/subscribe": {
                const uri = params?.uri;
                if (typeof uri !== "string" || !uri) return sendError(id, -32602, "resources/subscribe 缺少 uri");
                const info = resolveSubscribable(uri);
                if (!info) return sendError(id, -32602, `不支持订阅的 uri：${uri}`);
                subscriptions.set(uri, info);
                startWatcher();
                logMessage("debug", `订阅资源 ${uri}（共 ${subscriptions.size} 个）`);
                return sendResult(id, {});
            }
            case "resources/unsubscribe": {
                const uri = params?.uri;
                if (typeof uri !== "string" || !uri) return sendError(id, -32602, "resources/unsubscribe 缺少 uri");
                const existed = subscriptions.delete(uri);
                if (!subscriptions.size) stopWatcher();
                logMessage("debug", `取消订阅资源 ${uri}（${existed ? "已移除" : "原本未订阅"}）`);
                return sendResult(id, {});
            }
            case "resources/read": {
                const uri = params?.uri;
                if (typeof uri !== "string" || !uri) return sendError(id, -32602, "resources/read 缺少 uri");
                /* 模板资源：mortise://workspace/<相对路径>（只读、限制在 root 内、≤2 MiB） */
                if (uri.startsWith("mortise://workspace/")) {
                    const rel = decodeURIComponent(uri.slice("mortise://workspace/".length));
                    let abs;
                    try {
                        abs = pathInsideAny(roots, rel, { mustExist: true, what: "工作区文件" });
                    } catch (err) {
                        return sendError(id, -32602, String(err?.message ?? err));
                    }
                    try {
                        const st = statSync(abs);
                        if (!st.isFile()) return sendError(id, -32002, `不是普通文件：${uri}`);
                        if (st.size > 2 * 1024 * 1024) return sendError(id, -32603, `文件超过 2 MiB，拒绝读取：${uri}`);
                        const ext = abs.slice(abs.lastIndexOf(".")).toLowerCase();
                        const mime = ext === ".md" ? "text/markdown" : (ext === ".json" ? "application/json" : "text/plain");
                        return sendResult(id, { contents: [{ uri, mimeType: mime, text: readFileSync(abs, "utf8") }] });
                    } catch (err) {
                        return sendError(id, -32603, `读取资源失败：${err?.message ?? err}`);
                    }
                }
                const r = resources.get(uri);
                if (!r) return sendError(id, -32002, `资源不存在：${uri}`);
                try {
                    return sendResult(id, {
                        contents: [{ uri, mimeType: r.mimeType, text: readFileSync(r.abs, "utf8") }],
                    });
                } catch (err) {
                    return sendError(id, -32603, `读取资源失败：${err?.message ?? err}`);
                }
            }
            case "prompts/list":
                return sendResult(id, { prompts: PROMPTS.map(({ name, title, description, arguments: args }) => ({ name, title, description, arguments: args })) });
            case "prompts/get": {
                const name = params?.name;
                const prompt = PROMPTS.find((p) => p.name === name);
                if (!prompt) return sendError(id, -32602, `未知 prompt：${name}`);
                const args = params?.arguments && typeof params.arguments === "object" ? params.arguments : {};
                return sendResult(id, {
                    description: prompt.description,
                    messages: prompt.build(args).map((text) => ({ role: "user", content: { type: "text", text } })),
                });
            }
            case "logging/setLevel": {
                const level = String(params?.level ?? "");
                if (!LOG_LEVELS.includes(level)) return sendError(id, -32602, `未知日志级别：${level}（支持 ${LOG_LEVELS.join("/")}）`);
                logLevel = level;
                logMessage("notice", `日志级别已设为 ${level}`);
                return sendResult(id, {});
            }
            case "shutdown":
                return sendResult(id, {});
            default:
                return sendError(id, -32601, `方法未实现：${method}`);
        }
    };

    const handleNotification = (method, params) => {
        if (method === "notifications/initialized") { log(`客户端已初始化（${clientProtocol || "未声明版本"}）`); return; }
        if (method === "notifications/cancelled") {
            const rid = params?.requestId;
            const controller = inFlight.get(rid);
            if (controller) {
                controller.abort();
                logMessage("notice", `已取消请求 ${rid}`);
            } else {
                logMessage("debug", `忽略取消：请求 ${rid} 不在执行中`);
            }
            return;
        }
        if (method === "exit") { stopWatcher(); process.exit(0); }
        log(`忽略通知：${method}`, JSON.stringify(params ?? {}).slice(0, 200));
    };

    const handleLine = (line) => {
        const text = line.trim();
        if (!text) return;
        let msg;
        try {
            msg = JSON.parse(text);
        } catch {
            return sendError(null, -32700, "JSON 解析失败");
        }
        if (!msg || typeof msg !== "object" || Array.isArray(msg)) return sendError(null, -32600, "无效的 JSON-RPC 消息");
        if (msg.jsonrpc !== "2.0") return sendError(msg.id ?? null, -32600, "缺少 jsonrpc: 2.0");
        if (typeof msg.method === "string") {
            if (msg.id === undefined || msg.id === null) { handleNotification(msg.method, msg.params); return; }
            const controller = new AbortController();
            inFlight.set(msg.id, controller);
            Promise.resolve(handleRequest(msg.id, msg.method, msg.params, controller.signal))
                .catch((err) => {
                    if (controller.signal.aborted) {
                        sendError(msg.id, -32800, "请求已取消");
                        return;
                    }
                    log("请求处理异常:", err?.stack ?? err);
                    sendError(msg.id, -32603, `内部错误：${err?.message ?? err}`);
                })
                .finally(() => { inFlight.delete(msg.id); });
            return;
        }
        /* 客户端回响应：服务器不发起请求，忽略 */
        log("忽略响应消息");
    };

    const rl = readline.createInterface({ input: process.stdin, crlfDelay: Infinity });
    rl.on("line", handleLine);
    rl.on("close", () => { log("stdin 关闭，退出"); stopWatcher(); process.exit(0); });
    process.stdin.on("error", (err) => log("stdin 错误:", err?.message ?? err));
    /* EPIPE：下游（客户端/管道）已关闭，静默退出 */
    process.stdout.on("error", (err) => {
        if (err?.code === "EPIPE") process.exit(0);
        process.stderr.write(`mortise-mcp: stdout 错误：${err?.message ?? err}\n`);
        process.exit(1);
    });
    process.on("SIGINT", () => process.exit(0));
    process.on("SIGTERM", () => process.exit(0));
    process.on("uncaughtException", (err) => {
        process.stderr.write(`mortise-mcp: 未捕获异常：${err?.stack ?? err}\n`);
        process.exit(1);
    });
    log("服务器已启动，等待客户端消息");
    return rl;
}

main();
