/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP 工具实现（mortise.*）：
 *   mortise_version / mortise_check / mortise_build / mortise_run /
 *   mortise_format / mortise_symbols / mortise_deps / mortise_tokens
 *
 * 约定：所有路径参数都必须在 --root 工作区内；编译器调用一律 argv 直传（不经过 shell）
 * 返回给协议层的是字符串（JSON / 纯文本），由 server.mjs 包成 MCP content
 */
import { createRequire } from "node:module";
import { readFileSync, statSync } from "node:fs";
import { join } from "node:path";

import {
    extensionRoot,
    detectStdlibDir,
    makeTempDir,
    pathInsideAny,
    removeDir,
    runCompiler,
    runProgram,
    clip,
    MAX_TIMEOUT_MS,
} from "./compiler-bridge.mjs";

const require = createRequire(import.meta.url);
const { formatIndentation } = require(join(extensionRoot, "src", "lsp", "format.js"));
const { pathToUri } = require(join(extensionRoot, "src", "lspconvert.js"));
const workspacediag = require(join(extensionRoot, "src", "workspacediag.js"));

/* 已送进 LSP 会话的文档内容（按会话分桶："errors"/"warnings" → Map<uri, text>），
 * 用于避免 hover/definition 每次都重发 didOpen（服务器侧会重建索引/诊断，纯浪费） */
const sentDocs = new Map();

/* 工作区符号/诊断复用 LSP 服务器的索引与诊断（懒启动；进程退出时由 stdio 关闭收尾）
 * `--warnings` 只能在 initialize 时确定，故按 warnings 开关**分桶缓存**（最多两个会话） */
const lspSessions = new Map();
function lspClientFor(ctx, { warnings = false } = {}) {
    const key = warnings ? "warnings" : "errors";
    const cached = lspSessions.get(key);
    if (cached) return cached;
    const session = (async () => {
        const { LspClient } = require(join(extensionRoot, "src", "lspclient.js"));
        const client = new LspClient({
            serverPath: join(extensionRoot, "src", "lsp", "server.js"),
            cwd: ctx.root,
        });
        client.on("exit", () => { lspSessions.delete(key); });
        const sessionRoots = Array.isArray(ctx.roots) && ctx.roots.length ? ctx.roots : [ctx.root];
        const rootUri = pathToUri(ctx.root);
        await client.initialize({
            processId: process.pid,
            rootUri,
            workspaceFolders: sessionRoots.map((r, i) => ({ uri: pathToUri(r), name: `workspace-${i}` })),
            capabilities: { workspace: { symbol: {}, diagnostics: {} }, textDocument: {} },
            initializationOptions: {
                compilerPath: ctx.compiler || "",
                args: warnings ? ["--warnings"] : [],
            },
        });
        return client;
    })().catch((err) => {
        lspSessions.delete(key);
        throw err;
    });
    lspSessions.set(key, session);
    return session;
}

/* 工具调用参数错误（协议层会包成 isError:true，而不是 JSON-RPC 错误） */
export class ToolError extends Error {}

const str = { type: "string" };
const bool = { type: "boolean" };
const int = { type: "integer" };
const strArray = { type: "array", items: { type: "string" } };

function requireString(args, key, { allowEmpty = false } = {}) {
    const v = args?.[key];
    if (typeof v !== "string" || (!allowEmpty && v.trim() === "")) throw new ToolError(`参数 '${key}' 必须是非空字符串`);
    return v;
}

function optionalString(args, key) {
    const v = args?.[key];
    if (v === undefined || v === null) return "";
    if (typeof v !== "string") throw new ToolError(`参数 '${key}' 必须是字符串`);
    return v;
}

function optionalBoolean(args, key, def) {
    const v = args?.[key];
    if (v === undefined || v === null) return def;
    if (typeof v !== "boolean") throw new ToolError(`参数 '${key}' 必须是布尔值`);
    return v;
}

function optionalInt(args, key, def, { min = 1, max = 1 << 30 } = {}) {
    const v = args?.[key];
    if (v === undefined || v === null) return def;
    if (!Number.isInteger(v) || v < min || v > max) throw new ToolError(`参数 '${key}' 必须是 ${min}..${max} 的整数`);
    return v;
}

function parseJsonOutput(text, what) {
    const raw = String(text ?? "").trim();
    if (!raw) throw new ToolError(`${what} 没有输出（编译可能失败）`);
    try {
        return JSON.parse(raw);
    } catch (err) {
        const c = clip(raw, 4096);
        throw new ToolError(`${what} 输出不是合法 JSON：${err.message}；原文：${c.text}`);
    }
}

/* 公共上下文由 server.mjs 创建：{root, compiler} */
export function createHandlers(ctx) {
    const { root } = ctx;
    /* 多根工作区：roots 为全部合法边界（缺省回退到单个 root） */
    const roots = Array.isArray(ctx.roots) && ctx.roots.length ? ctx.roots : [root];
    /* 编译器缺失时不阻止服务器启动（initialize/tools/list 仍可用），只在调用需要编译器的工具时报可操作错误 */
    const compilerOf = () => {
        if (!ctx.compiler) {
            throw new ToolError(
                "未找到 mortisec：请用 --compiler 指定，或设置 MORTISE_COMPILER，" +
                "或把 mortisec 放进 PATH / <root>/compiler/build/",
            );
        }
        return ctx.compiler;
    };
    /* 把文件内容同步进某个 LSP 会话：首次 didOpen，内容变化时 didChange（版本递增），
     * 内容完全相同则什么都不发——hover/definition 这类只读查询不该每次重建服务器状态 */
    function ensureDocSynced(client, sessionKey, file, text) {
        const bucketName = sessionKey ?? "errors";
        let bucket = sentDocs.get(bucketName);
        if (!bucket) {
            bucket = new Map();
            sentDocs.set(bucketName, bucket);
        }
        const uri = pathToUri(file);
        const prev = bucket.get(uri);
        if (prev === text) return { uri, opened: false, changed: false };
        const version = prev === undefined ? 1 : (bucket.get(`${uri}#v`) ?? 1) + 1;
        if (prev === undefined) {
            client.notify("textDocument/didOpen", {
                textDocument: { uri, languageId: "mortise", version, text },
            });
        } else {
            client.notify("textDocument/didChange", {
                textDocument: { uri, version }, contentChanges: [{ text }],
            });
        }
        bucket.set(uri, text);
        bucket.set(`${uri}#v`, version);
        return { uri, opened: prev === undefined, changed: prev !== undefined };
    }

    const stdlibOf = (args) => {
        const user = optionalString(args, "stdlib");
        if (user) return pathInsideAny(roots, user, { what: "stdlib 目录" });
        return detectStdlibDir(root, compilerOf());
    };
    const stdlibArgs = (args) => {
        const dir = stdlibOf(args);
        return dir ? ["--stdlib", dir] : [];
    };
    const commonFlags = (args) => {
        const out = [];
        if (optionalBoolean(args, "warnings", false) === true) out.push("--warnings");
        if (optionalBoolean(args, "debug", false) === true) out.push("-g");
        if (optionalBoolean(args, "noGc", false) === true) out.push("--no-gc");
        if (optionalBoolean(args, "noIcf", false) === true) out.push("--no-icf");
        if (optionalBoolean(args, "boundsCheck", false) === true) out.push("--bounds-check");
        return out;
    };

    const result = {
        "mortise_version": async () => {
            const r = await runCompiler(compilerOf(), ["version"]);
            return {
                ok: r.code === 0,
                compiler: compilerOf(),
                root,
                output: r.stdout.trim() || r.stderr.trim(),
                node: process.version,
                platform: `${process.platform}-${process.arch}`,
            };
        },

        "mortise_check": async (args) => {
            const text = optionalString(args, "text");
            const warnings = optionalBoolean(args, "warnings", true);
            const flags = [...(warnings ? ["--warnings"] : []), ...stdlibArgs(args)];
            let dir = null;
            let file;
            try {
                if (text.trim() !== "") {
                    dir = makeTempDir("mortise-mcp-check-");
                    file = join(dir, "snippet.mortise");
                    const { writeFileSync } = await import("node:fs");
                    writeFileSync(file, text, "utf8");
                } else {
                    file = pathInsideAny(roots, requireString(args, "path"), {
                        mustExist: true, ext: [".mortise", ".mor"], what: "path",
                    });
                }
                const r = await runCompiler(compilerOf(), ["--diagnostics-json", file, ...flags], { cwd: root, signal: ctx.signal });
                let parsed = null;
                try { parsed = JSON.parse(String(r.stdout ?? "").trim() || "null"); } catch { parsed = null; }
                const diagnostics = Array.isArray(parsed?.diagnostics) ? parsed.diagnostics : [];
                const stderr = clip(r.stderr, 8192);
                return {
                    ok: r.code === 0,
                    exitCode: r.code,
                    diagnostics,
                    diagnosticCount: diagnostics.length,
                    warningsAsErrors: parsed?.warningsAsErrors === true,
                    stderr: stderr.text,
                    stderrTruncated: stderr.truncated,
                    durationMs: r.durationMs,
                };
            } finally {
                if (dir) removeDir(dir);
            }
        },

        "mortise_build": async (args) => {
            const entry = pathInsideAny(roots, requireString(args, "entry"), {
                mustExist: true, ext: [".mortise", ".mor"], what: "entry",
            });
            const userOut = optionalString(args, "out");
            const out = userOut
                ? pathInsideAny(roots, userOut, { ext: [".elf"], what: "out" })
                : join(makeTempDir("mortise-mcp-build-"), "prog.elf");
            const heap = optionalInt(args, "heapSize", 0, { min: 65536, max: 1073741824 });
            const flags = [...commonFlags(args), ...stdlibArgs(args)];
            if (heap > 0) flags.push("--heap-size", String(heap));
            const r = await runCompiler(compilerOf(), ["--elf", entry, "-o", out, ...flags], { cwd: root, signal: ctx.signal });
            let sizeBytes = -1;
            try { sizeBytes = statSync(out).size; } catch { /* ignore */ }
            return {
                ok: r.code === 0,
                exitCode: r.code,
                outputPath: r.code === 0 ? out : null,
                sizeBytes,
                stdout: clip(r.stdout, 8192).text,
                stderr: clip(r.stderr, 16384).text,
                durationMs: r.durationMs,
            };
        },

        "mortise_run": async (args) => {
            const entry = pathInsideAny(roots, requireString(args, "entry"), {
                mustExist: true, ext: [".mortise", ".mor"], what: "entry",
            });
            const progArgs = args?.args;
            if (progArgs !== undefined && progArgs !== null) {
                if (!Array.isArray(progArgs) || progArgs.some((x) => typeof x !== "string"))
                    throw new ToolError("参数 'args' 必须是字符串数组");
            }
            const stdin = optionalString(args, "stdin");
            const timeoutMs = optionalInt(args, "timeoutMs", 5000, { min: 100, max: MAX_TIMEOUT_MS });
            const heap = optionalInt(args, "heapSize", 0, { min: 65536, max: 1073741824 });
            const flags = [...commonFlags(args), ...stdlibArgs(args)];
            if (heap > 0) flags.push("--heap-size", String(heap));
            const dir = makeTempDir("mortise-mcp-run-");
            const elf = join(dir, "prog.elf");
            try {
                ctx.reportProgress?.(1, 2, "编译中");
                const build = await runCompiler(compilerOf(), ["--elf", entry, "-o", elf, ...flags], { cwd: root, signal: ctx.signal });
                if (build.code !== 0) {
                    return {
                        ok: false,
                        phase: "build",
                        exitCode: build.code,
                        stdout: clip(build.stdout, 8192).text,
                        stderr: clip(build.stderr, 16384).text,
                        durationMs: build.durationMs,
                    };
                }
                ctx.reportProgress?.(2, 2, "运行中");
                const run = await runProgram(elf, progArgs ?? [], { cwd: root, timeoutMs, input: stdin, signal: ctx.signal });
                const out = clip(run.stdout, 256 * 1024);
                const err = clip(run.stderr, 64 * 1024);
                return {
                    ok: run.code === 0 && !run.timedOut && run.signal === null,
                    phase: "run",
                    exitCode: run.code,
                    signal: run.signal,
                    timedOut: run.timedOut,
                    stdout: out.text,
                    stdoutTruncated: out.truncated,
                    stderr: err.text,
                    stderrTruncated: err.truncated,
                    durationMs: run.durationMs,
                };
            } finally {
                removeDir(dir);
            }
        },

        "mortise_format": async (args) => {
            const text = requireString(args, "text", { allowEmpty: true });
            if (text.length > 2 * 1024 * 1024) throw new ToolError("text 超过 2 MiB，拒绝格式化");
            const o = args?.options ?? {};
            if (o !== null && typeof o !== "object") throw new ToolError("参数 'options' 必须是对象");
            const options = {
                tabSize: Number.isInteger(o.tabSize) && o.tabSize > 0 ? o.tabSize : 4,
                insertSpaces: o.insertSpaces !== false,
                lineWidth: Number.isInteger(o.lineWidth) && o.lineWidth > 0 ? o.lineWidth : 0,
                alignCaseValues: o.alignCaseValues === true,
            };
            const formatted = formatIndentation(text, options);
            return { ok: true, changed: formatted !== text, text: formatted, options };
        },

        "mortise_symbols": async (args) => {
            const file = pathInsideAny(roots, requireString(args, "path"), {
                mustExist: true, ext: [".mortise", ".mor"], what: "path",
            });
            const r = await runCompiler(compilerOf(), ["--symbols-json", file], { cwd: root, signal: ctx.signal });
            if (r.code !== 0 && !String(r.stdout ?? "").trim())
                throw new ToolError(`--symbols-json 失败：${clip(r.stderr, 4096).text || "(无输出)"}`);
            return parseJsonOutput(r.stdout, "--symbols-json");
        },

        "mortise_deps": async (args) => {
            const file = pathInsideAny(roots, requireString(args, "path"), {
                mustExist: true, ext: [".mortise", ".mor"], what: "path",
            });
            const r = await runCompiler(compilerOf(), ["--deps-json", file, ...stdlibArgs(args)], { cwd: root, signal: ctx.signal });
            if (r.code !== 0 && !String(r.stdout ?? "").trim())
                throw new ToolError(`--deps-json 失败：${clip(r.stderr, 4096).text || "(无输出)"}`);
            return parseJsonOutput(r.stdout, "--deps-json");
        },

        "mortise_refs": async (args) => {
            const file = pathInsideAny(roots, requireString(args, "path"), {
                mustExist: true, ext: [".mortise", ".mor"], what: "path",
            });
            const docOnly = optionalBoolean(args, "docOnly", true);
            const flags = [...(docOnly ? ["--refs-doc-only"] : []), ...stdlibArgs(args)];
            const r = await runCompiler(ctx.compiler, ["--refs-json", file, ...flags], { cwd: root });
            if (r.code !== 0 && !String(r.stdout ?? "").trim())
                throw new ToolError(`--refs-json 失败：${clip(r.stderr, 4096).text || "(无输出)"}`);
            return parseJsonOutput(r.stdout, "--refs-json");
        },

        "mortise_hover": async (args) => {
            const file = pathInsideAny(roots, requireString(args, "path"), {
                mustExist: true, ext: [".mortise", ".mor"], what: "path",
            });
            const line = optionalInt(args, "line", 1, { min: 1, max: 1000000 });
            const col = optionalInt(args, "col", 1, { min: 1, max: 1000000 });
            const client = await lspClientFor(ctx, { warnings: false });
            /* LSP 的行列都是 0 起；MCP 参数用 1 起（与诊断一致，便于人读） */
            const text = (() => { try { return readFileSync(file, "utf8"); } catch { return ""; } })();
            const { uri } = ensureDocSynced(client, "errors", file, text);
            const result = await client.request("textDocument/hover", {
                textDocument: { uri }, position: { line: line - 1, character: col - 1 },
            });
            const conv = require(join(extensionRoot, "src", "lspconvert.js"));
            const hover = conv.convertHover(result);
            return hover ? { found: true, markdown: hover.markdown } : { found: false, markdown: "" };
        },

        "mortise_definition": async (args) => {
            const file = pathInsideAny(roots, requireString(args, "path"), {
                mustExist: true, ext: [".mortise", ".mor"], what: "path",
            });
            const line = optionalInt(args, "line", 1, { min: 1, max: 1000000 });
            const col = optionalInt(args, "col", 1, { min: 1, max: 1000000 });
            const client = await lspClientFor(ctx, { warnings: false });
            const text = (() => { try { return readFileSync(file, "utf8"); } catch { return ""; } })();
            const { uri } = ensureDocSynced(client, "errors", file, text);
            const result = await client.request("textDocument/definition", {
                textDocument: { uri }, position: { line: line - 1, character: col - 1 },
            });
            const conv = require(join(extensionRoot, "src", "lspconvert.js"));
            const locations = conv.convertLocations(result).map((loc) => ({
                uri: loc.uri,
                file: loc.uri.startsWith("file://") ? loc.uri.slice("file://".length) : loc.uri,
                line: loc.range.start.line + 1,
                col: loc.range.start.character + 1,
            }));
            return { count: locations.length, locations };
        },

        "mortise_workspace_symbols": async (args) => {
            const query = optionalString(args, "query");
            const limit = optionalInt(args, "limit", 100, { min: 1, max: 500 });
            const client = await lspClientFor(ctx, { warnings: false });
            const result = await client.request("workspace/symbol", { query });
            const symbols = Array.isArray(result) ? result.slice(0, limit) : [];
            return { count: symbols.length, truncated: Array.isArray(result) && result.length > limit, symbols };
        },

        "mortise_workspace_check": async (args) => {
            const limit = optionalInt(args, "limit", 50, { min: 1, max: 200 });
            /* warnings=true 时用带 `--warnings` 初始化的 LSP 会话（语言警告也计入）；
             * false 时只报编译器错误。两个会话各自缓存 */
            const warnings = optionalBoolean(args, "warnings", true);
            const client = await lspClientFor(ctx, { warnings });
            ctx.reportProgress?.(1, 1, "收集工作区诊断");
            const report = await client.request("workspace/diagnostic", { previousResultIds: [] });
            /* 与扩展共用同一套扁平化（severity 归一 0..3、过滤 unchanged/无诊断项、length 回退），
             * 再映射成 MCP 的 1-based 形状——避免两处转换逻辑漂移 */
            const flat = workspacediag.reportToDiagnostics(report);
            const SEVERITY_TEXT = ["error", "warning", "info", "hint"];
            const files = flat.byUri.slice(0, limit).map((entry) => ({
                file: entry.uri.startsWith("file://") ? entry.uri.slice("file://".length) : entry.uri,
                diagnostics: entry.diagnostics.map((d) => ({
                    line: d.line + 1,
                    col: d.col + 1,
                    severity: SEVERITY_TEXT[d.severity] ?? "error",
                    message: d.message,
                })),
            }));
            return {
                ok: flat.diagnosticCount === 0,
                fileCount: Math.min(flat.fileCount, limit),
                diagnosticCount: flat.diagnosticCount,
                filesWithDiagnostics: files.length,
                truncated: flat.fileCount > limit,
                warnings,
                files,
            };
        },

        "mortise_tokens": async (args) => {
            const file = pathInsideAny(roots, requireString(args, "path"), {
                mustExist: true, ext: [".mortise", ".mor"], what: "path",
            });
            const r = await runCompiler(compilerOf(), ["--tokens-json", file], { cwd: root });
            if (r.code !== 0 && !String(r.stdout ?? "").trim())
                throw new ToolError(`--tokens-json 失败：${clip(r.stderr, 4096).text || "(无输出)"}`);
            return parseJsonOutput(r.stdout, "--tokens-json");
        },
    };
    /* 挂上 ctx：server 在每个请求前把 AbortSignal 写进 ctx.signal（取消支持） */
    result.ctx = ctx;
    return result;
}

/* MCP tools/list 用的清单（描述面向 AI 客户端；schema 只用 object/properties/required/items 等） */
export const TOOL_DEFS = [
    {
        name: "mortise_version",
        description: "返回 Mortise 编译器版本、可执行文件路径、工作区根目录与运行环境（确认工具链可用）。",
        inputSchema: { type: "object", properties: {}, additionalProperties: false },
    },
    {
        name: "mortise_check",
        description: "用 mortisec 做语义/类型检查，返回 JSON 诊断（1-based 行号）。可传文件 path，或直接传 text（临时文件检查，不写工作区）。",
        inputSchema: {
            type: "object",
            properties: {
                path: { type: "string", description: "工作区内的 .mortise/.mor 文件（与 text 二选一）" },
                text: { type: "string", description: "要检查的源码文本（优先于 path；用于未保存内容/片段）" },
                warnings: { type: "boolean", description: "是否带 --warnings 检查语言警告（默认 true）" },
                stdlib: { type: "string", description: "自定义标准库目录（工作区内；默认自动探测 <root>/stdlib/mortise/lang）" },
            },
            additionalProperties: false,
        },
    },
    {
        name: "mortise_build",
        description: "把入口文件编译成 Linux x86_64 ELF 可执行文件（--elf）。默认输出到系统临时目录；需要保留产物时传工作区内的 out 路径。",
        inputSchema: {
            type: "object",
            properties: {
                entry: { type: "string", description: "入口 .mortise/.mor（工作区内）" },
                out: { type: "string", description: "输出 .elf 路径（工作区内）；省略则写到临时目录" },
                warnings: { type: "boolean", description: "是否带 --warnings" },
                debug: { type: "boolean", description: "-g：产出调试行号（DWARF）" },
                noGc: { type: "boolean", description: "--no-gc：保留全部函数/类/方法/字段" },
                noIcf: { type: "boolean", description: "--no-icf：关闭函数体去重" },
                boundsCheck: { type: "boolean", description: "--bounds-check：打开数组越界检查（调试）" },
                heapSize: { type: "integer", description: "运行时堆字节数（64 KiB–1 GiB；默认 1 MiB）" },
                stdlib: { type: "string", description: "自定义标准库目录" },
            },
            required: ["entry"],
            additionalProperties: false,
        },
    },
    {
        name: "mortise_run",
        description: "编译并运行入口文件（编译到临时 ELF 后执行，stdin/args/超时可控），返回退出码、stdout、stderr；不会把内容写进工作区。",
        inputSchema: {
            type: "object",
            properties: {
                entry: { type: "string", description: "入口 .mortise/.mor（工作区内）" },
                args: { type: "array", items: { type: "string" }, description: "传给程序的命令行参数（argv[1..]）" },
                stdin: { type: "string", description: "写入程序 stdin 的文本" },
                timeoutMs: { type: "integer", description: "运行超时毫秒（100–30000，默认 5000）" },
                warnings: { type: "boolean", description: "编译时带 --warnings" },
                debug: { type: "boolean", description: "-g" },
                noGc: { type: "boolean", description: "--no-gc" },
                noIcf: { type: "boolean", description: "--no-icf" },
                boundsCheck: { type: "boolean", description: "--bounds-check" },
                heapSize: { type: "integer", description: "运行时堆字节数" },
                stdlib: { type: "string", description: "自定义标准库目录" },
            },
            required: ["entry"],
            additionalProperties: false,
        },
    },
    {
        name: "mortise_format",
        description: "用扩展内置格式化器格式化 Mortise 源码（缩进/空白/语句重排/可选折行与 case 对齐），返回格式化后的全文。",
        inputSchema: {
            type: "object",
            properties: {
                text: { type: "string", description: "要格式化的源码文本" },
                options: {
                    type: "object",
                    description: "格式化选项（同 LSP formatting.*）",
                    properties: {
                        tabSize: { type: "integer", description: "缩进宽度（默认 4）" },
                        insertSpaces: { type: "boolean", description: "false 用 Tab（默认 true）" },
                        lineWidth: { type: "integer", description: ">0 时按宽度折行（默认 0 = 不折）" },
                        alignCaseValues: { type: "boolean", description: "switch case 值列右对齐（默认 false）" },
                    },
                    additionalProperties: false,
                },
            },
            required: ["text"],
            additionalProperties: false,
        },
    },
    {
        name: "mortise_symbols",
        description: "返回文件的声明级符号 JSON（--symbols-json）：函数/类/字段/方法等，含位置与 detail（LSP documentSymbol 同源）。",
        inputSchema: {
            type: "object",
            properties: { path: { type: "string", description: "工作区内 .mortise/.mor" } },
            required: ["path"],
            additionalProperties: false,
        },
    },
    {
        name: "mortise_deps",
        description: "返回依赖 JSON（--deps-json）：输入文件、已加载库、自动并入的标准库源码，供构建集成使用。",
        inputSchema: {
            type: "object",
            properties: {
                path: { type: "string", description: "工作区内 .mortise/.mor" },
                stdlib: { type: "string", description: "自定义标准库目录" },
            },
            required: ["path"],
            additionalProperties: false,
        },
    },
    {
        name: "mortise_refs",
        description: "返回语义引用/调用 JSON（--refs-json）：变量/形参/函数/字段的引用位置与声明位置、调用关系（caller→callee）。用于“这个符号在哪用/谁调用了我”。",
        inputSchema: {
            type: "object",
            properties: {
                path: { type: "string", description: "工作区内 .mortise/.mor" },
                docOnly: { type: "boolean", description: "只导出该文档（第一个输入）的引用；默认 true（额外输入仅用于声明定位）" },
                stdlib: { type: "string", description: "自定义标准库目录" },
            },
            required: ["path"],
            additionalProperties: false,
        },
    },
    {
        name: "mortise_hover",
        description: "查询某位置的悬停信息（关键字/类型/符号签名/局部变量类型），返回 markdown；复用 LSP 的 hover 能力。",
        inputSchema: {
            type: "object",
            properties: {
                path: { type: "string", description: "工作区内 .mortise/.mor" },
                line: { type: "integer", description: "行号（1-based，默认 1）" },
                col: { type: "integer", description: "列号（1-based，默认 1）" },
            },
            required: ["path"],
            additionalProperties: false,
        },
    },
    {
        name: "mortise_definition",
        description: "跳转到某位置的声明（跨文件，返回 file/line/col 列表）；复用 LSP 的定义跳转。",
        inputSchema: {
            type: "object",
            properties: {
                path: { type: "string", description: "工作区内 .mortise/.mor" },
                line: { type: "integer", description: "行号（1-based，默认 1）" },
                col: { type: "integer", description: "列号（1-based，默认 1）" },
            },
            required: ["path"],
            additionalProperties: false,
        },
    },
    {
        name: "mortise_workspace_check",
        description: "对整个工作区做一次诊断（复用 LSP 的 workspace/diagnostic）：返回每个文件的诊断（1-based 行列，severity error/warning）与总数；文件数上限可调，warnings=false 时只报编译器错误。",
        inputSchema: {
            type: "object",
            properties: {
                limit: { type: "integer", description: "最多检查的文件数（1–200，默认 50）" },
                warnings: { type: "boolean", description: "是否包含 warning（当前由服务端能力决定，默认 true）" },
            },
            additionalProperties: false,
        },
    },
    {
        name: "mortise_workspace_symbols",
        description: "在工作区里搜索声明级符号（类/接口/枚举/函数/方法/字段/枚举常量），按名字子串匹配，带定义位置；复用 LSP 的 workspace 索引。",
        inputSchema: {
            type: "object",
            properties: {
                query: { type: "string", description: "名字子串（空字符串 = 列出前 N 个）" },
                limit: { type: "integer", description: "最多返回条数（1–500，默认 100）" },
            },
            additionalProperties: false,
        },
    },
    {
        name: "mortise_tokens",
        description: "返回词法 token JSON（--tokens-json）：语法高亮/编辑器集成用；只做词法，不做语义分析。",
        inputSchema: {
            type: "object",
            properties: { path: { type: "string", description: "工作区内 .mortise/.mor" } },
            required: ["path"],
            additionalProperties: false,
        },
    },
];

/* MCP tool annotations（2025-06-18）：只读/幂等提示，客户端可据此决定是否要用户确认 */
const TOOL_ANNOTATIONS = {
    "mortise_version": { title: "编译器版本", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_check": { title: "语义检查", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_build": { title: "编译为 ELF", readOnlyHint: false, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_run": { title: "编译并运行", readOnlyHint: false, destructiveHint: false, idempotentHint: false, openWorldHint: false },
    "mortise_format": { title: "格式化源码", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_symbols": { title: "声明符号", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_deps": { title: "依赖信息", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_refs": { title: "引用与调用", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_hover": { title: "悬停信息", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_definition": { title: "跳转定义", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_workspace_check": { title: "工作区诊断", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_workspace_symbols": { title: "工作区符号搜索", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
    "mortise_tokens": { title: "词法 token", readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false },
};
for (const def of TOOL_DEFS) {
    if (TOOL_ANNOTATIONS[def.name]) def.annotations = TOOL_ANNOTATIONS[def.name];
}

/* MCP outputSchema（2025-06-18）：结构化输出契约；客户端可据此校验 structuredContent
 * 只描述稳定的顶层形状（数组元素不逐字段约束，避免与编译器 JSON 版本强耦合） */
const sStr = { type: "string" };
const sInt = { type: "integer" };
const sBool = { type: "boolean" };
const sArr = (item) => ({ type: "array", items: item ?? {} });
const sObj = (properties, required = []) => ({ type: "object", properties, required, additionalProperties: true });
const nullableString = { type: ["string", "null"] };
const TOOL_OUTPUT_SCHEMAS = {
    "mortise_version": sObj({
        ok: sBool, compiler: sStr, root: sStr, output: sStr, node: sStr, platform: sStr,
    }, ["ok", "compiler", "root", "output"]),
    "mortise_check": sObj({
        ok: sBool, exitCode: sInt, diagnosticCount: sInt, diagnostics: sArr(),
        warningsAsErrors: sBool, stderr: sStr, stderrTruncated: sBool, durationMs: sInt,
    }, ["ok", "exitCode", "diagnostics", "diagnosticCount"]),
    "mortise_build": sObj({
        ok: sBool, exitCode: sInt, outputPath: nullableString, sizeBytes: sInt,
        stdout: sStr, stderr: sStr, durationMs: sInt,
    }, ["ok", "exitCode", "outputPath", "sizeBytes"]),
    "mortise_run": sObj({
        ok: sBool, phase: sStr, exitCode: sInt, signal: nullableString, timedOut: sBool,
        stdout: sStr, stdoutTruncated: sBool, stderr: sStr, stderrTruncated: sBool, durationMs: sInt,
    }, ["ok"]),
    "mortise_format": sObj({
        ok: sBool, changed: sBool, text: sStr,
        options: sObj({ tabSize: sInt, insertSpaces: sBool, lineWidth: sInt, alignCaseValues: sBool }),
    }, ["ok", "changed", "text", "options"]),
    "mortise_symbols": sObj({ format: sStr, files: sArr(str), symbols: sArr() }, ["format", "symbols"]),
    "mortise_deps": sObj({ format: sStr, files: sArr(str) }, ["format"]),
    "mortise_refs": sObj({ format: sStr, files: sArr(str), refs: sArr(), calls: sArr() }, ["format"]),
    "mortise_hover": sObj({ found: sBool, markdown: sStr }, ["found", "markdown"]),
    "mortise_definition": sObj({ count: sInt, locations: sArr() }, ["count", "locations"]),
    "mortise_workspace_check": sObj({ ok: sBool, fileCount: sInt, diagnosticCount: sInt, filesWithDiagnostics: sInt, truncated: sBool, warnings: sBool, files: sArr() }, ["ok", "fileCount", "diagnosticCount", "filesWithDiagnostics", "files"]),
    "mortise_workspace_symbols": sObj({ count: sInt, truncated: sBool, symbols: sArr() }, ["count", "truncated", "symbols"]),
    "mortise_tokens": sObj({ format: sStr, files: sArr(str), tokens: sArr() }, ["format", "tokens"]),
};
for (const def of TOOL_DEFS) {
    if (TOOL_OUTPUT_SCHEMAS[def.name]) def.outputSchema = TOOL_OUTPUT_SCHEMAS[def.name];
}
