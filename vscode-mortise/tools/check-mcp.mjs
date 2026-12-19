#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP 服务器端到端自检（零依赖）
 *
 * 起一个真实的 `node src/mcp/server.mjs`（stdio JSON-RPC），逐项验证：
 *   1 initialize / 协议版本 / serverInfo / capabilities
 *   2 tools/list：8 个工具、描述与 inputSchema 完整
 *   3 mortise_version / mortise_check（text 合法、text 非法、文件）
 *   4 mortise_format（未格式化 → 缩进/运算符空格）
 *   5 mortise_symbols / mortise_deps / mortise_tokens JSON 形状
 *   6 mortise_build（产物存在且非空）
 *   7 mortise_run（stdout / 参数 / exit 3 / stdin / 超时）
 *   8 resources/list 与 resources/read；未知资源错误码
 *   9 安全边界（工作区外路径被拒）、未知方法/未知工具错误码、出错后 ping 仍可用
 *  10 stdin 关闭后服务器以 0 退出
 *
 * 用法：cd vscode-mortise && node tools/check-mcp.mjs
 * 编译器不存在时打印 SKIP 并退出 0（与 check-extension 的集成测试同规则）
 */
import { spawn } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const extensionRoot = resolve(here, "..");
const repoRoot = resolve(extensionRoot, "..");
const serverPath = join(extensionRoot, "src", "mcp", "server.mjs");
const compiler =
    (process.env.MORTISE_COMPILER || "").trim() ||
    join(repoRoot, "compiler", "build", "mortisec");

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const sectionDone = (before, message) => { if (problems.length === before) notes.push(message); };

if (!existsSync(compiler)) {
    console.log(`SKIP(mcp): 未找到编译器 ${compiler}（先在 compiler/ 下 make）`);
    process.exit(0);
}

class RpcError extends Error {
    constructor(code, message) { super(message); this.code = code; }
}

function startServer(roots = [repoRoot]) {
    const rootArgs = roots.flatMap((r) => ["--root", r]);
    const child = spawn(process.execPath, [serverPath, ...rootArgs, "--compiler", compiler], {
        cwd: repoRoot,
        stdio: ["pipe", "pipe", "pipe"],
    });
    let buf = "";
    let stderr = "";
    const pending = new Map();
    const messages = [];
    let nextId = 1;
    let lastId = 0;
    let closed = false;

    const onLine = (line) => {
        if (!line.trim()) return;
        let msg;
        try { msg = JSON.parse(line); } catch { return; }
        messages.push(msg);
        if (msg.id === undefined || msg.id === null) return;   /* 服务器不主动发通知，忽略 */
        const p = pending.get(msg.id);
        if (!p) return;
        pending.delete(msg.id);
        clearTimeout(p.timer);
        if (msg.error) p.reject(new RpcError(msg.error.code, msg.error.message));
        else p.resolve(msg.result);
    };
    child.stdout.on("data", (d) => {
        buf += d.toString("utf8");
        let i;
        while ((i = buf.indexOf("\n")) >= 0) {
            onLine(buf.slice(0, i));
            buf = buf.slice(i + 1);
        }
    });
    child.stderr.on("data", (d) => { stderr += d.toString("utf8"); });
    child.on("exit", () => { closed = true; for (const p of pending.values()) { clearTimeout(p.timer); p.reject(new Error("服务器已退出")); } });

    const request = (method, params, timeoutMs = 30000) => new Promise((res, rej) => {
        const id = nextId++;
        lastId = id;
        const timer = setTimeout(() => {
            pending.delete(id);
            rej(new Error(`请求超时：${method}`));
        }, timeoutMs);
        pending.set(id, { resolve: res, reject: rej, timer });
        child.stdin.write(JSON.stringify({ jsonrpc: "2.0", id, method, params }) + "\n");
    });
    const notify = (method, params) => child.stdin.write(JSON.stringify({ jsonrpc: "2.0", method, params }) + "\n");
    const raw = (line) => child.stdin.write(line + "\n");
    const waitMessage = (predicate, timeoutMs = 5000) => new Promise((res, rej) => {
        const started = Date.now();
        const timer = setInterval(() => {
            const hit = messages.find(predicate);
            if (hit) { clearInterval(timer); res(hit); return; }
            if (Date.now() - started > timeoutMs) { clearInterval(timer); rej(new Error("等待原始响应超时")); }
        }, 30);
    });
    const close = async () => {
        if (closed) return 0;
        child.stdin.end();
        return await new Promise((res) => {
            if (closed) return res(child.exitCode ?? 0);
            child.once("exit", (code) => res(code ?? 0));
            setTimeout(() => { try { child.kill("SIGKILL"); } catch { /* ignore */ } res(-1); }, 5000);
        });
    };
    return { request, notify, raw, waitMessage, close, stderr: () => stderr, messages, lastId: () => lastId };
}

/* 工具返回：content[0].text 是 JSON（结构化工具）或纯文本；返回 {isError, text, json} */
async function callTool(client, name, args = {}) {
    const result = await client.request("tools/call", { name, arguments: args });
    const text = result?.content?.[0]?.text ?? "";
    let json = null;
    try { json = JSON.parse(text); } catch { /* 纯文本工具 */ }
    return { isError: result?.isError === true, text, json, structured: result?.structuredContent ?? null };
}

/* outputSchema 的最小校验器（type/required/properties/items/enum/type 数组） */
function jsType(v) { return v === null ? "null" : (Array.isArray(v) ? "array" : typeof v); }
function typeMatches(v, t) {
    switch (t) {
        case "object": return v !== null && typeof v === "object" && !Array.isArray(v);
        case "array": return Array.isArray(v);
        case "integer": return Number.isInteger(v);
        case "number": return typeof v === "number";
        case "string": return typeof v === "string";
        case "boolean": return typeof v === "boolean";
        case "null": return v === null;
        default: return true;
    }
}
function validateSchema(value, schema, path, errors) {
    if (!schema || typeof schema !== "object") return;
    const types = Array.isArray(schema.type) ? schema.type : (schema.type ? [schema.type] : []);
    if (types.length && !types.some((t) => typeMatches(value, t))) {
        errors.push(`${path}: 类型应为 ${types.join("|")}，实为 ${jsType(value)}`);
        return;
    }
    if (types.includes("object") && value && typeof value === "object" && !Array.isArray(value)) {
        for (const req of schema.required ?? []) if (!(req in value)) errors.push(`${path}.${req}: 缺必填字段`);
        for (const [k, sub] of Object.entries(schema.properties ?? {})) {
            if (k in value) validateSchema(value[k], sub, `${path}.${k}`, errors);
        }
    }
    if (types.includes("array") && Array.isArray(value) && schema.items) {
        value.slice(0, 3).forEach((v, i) => validateSchema(v, schema.items, `${path}[${i}]`, errors));
    }
    if (Array.isArray(schema.enum) && !schema.enum.includes(value)) errors.push(`${path}: 值不在 enum 内`);
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const work = mkdtempSync(join(repoRoot, "compiler", "build", "mcp-test-"));
const file = (name, text) => {
    const p = join(work, name);
    writeFileSync(p, text, "utf8");
    return p;
};
const okFile = file("ok.mortise", "package app;\ns32 main() { return 0; }\n");
const badFile = file("bad.mortise", "package app;\ns32 main() { return nope + 1; }\n");
const echoFile = file("echo.mortise", 'package app;\nimport mortise.io.stdio::*;\ns32 main() { println("hi"); return 0; }\n');
const argvFile = file("argv.mortise", [
    "package app;",
    "import mortise.io.stdio::*;",
    "import mortise.lang.system::*;",
    "s32 main(char** args) { println(argCopy(args, 1)); return 3; }",
    "",
].join("\n"));
const stdinFile = file("stdin.mortise", [
    "package app;",
    "import mortise.io.stdio::*;",
    "s32 main() { char[] t = readToken(); println(t); return 0; }",
    "",
].join("\n"));
const spinFile = file("spin.mortise", "package app;\ns32 main() { while (true) { } return 0; }\n");

let client = null;
try {
    client = startServer();

    /* 1 初始化 */
    let before = problems.length;
    const init = await client.request("initialize", {
        protocolVersion: "2025-06-18",
        capabilities: {},
        clientInfo: { name: "check-mcp", version: "1" },
    });
    if (!["2025-06-18", "2025-03-26", "2024-11-05"].includes(init?.protocolVersion))
        fail(`initialize 协议版本异常：${init?.protocolVersion}`);
    if (init?.serverInfo?.name !== "mortise-mcp") fail(`serverInfo.name 不是 mortise-mcp：${JSON.stringify(init?.serverInfo)}`);
    if (typeof init?.serverInfo?.version !== "string" || !init.serverInfo.version) fail("serverInfo.version 缺失");
    if (!init?.capabilities?.tools || !init?.capabilities?.resources) fail("capabilities 缺 tools/resources");
    if (typeof init?.instructions !== "string" || !init.instructions) fail("initialize 缺 instructions");
    client.notify("notifications/initialized");
    sectionDone(before, `initialize OK（protocolVersion=${init?.protocolVersion}，serverInfo.name=mortise-mcp）`);

    /* 2 tools/list */
    before = problems.length;
    const list = await client.request("tools/list");
    const tools = Array.isArray(list?.tools) ? list.tools : [];
    const expected = [
        "mortise_version", "mortise_check", "mortise_build", "mortise_run",
        "mortise_format", "mortise_symbols", "mortise_deps", "mortise_refs",
        "mortise_hover", "mortise_definition",
        "mortise_workspace_check", "mortise_workspace_symbols", "mortise_tokens",
    ];
    const names = tools.map((t) => t.name);
    for (const n of expected) if (!names.includes(n)) fail(`tools/list 缺工具：${n}`);
    if (tools.length !== expected.length) fail(`tools/list 数量 ${tools.length}（期望 ${expected.length}）`);
    for (const t of tools) {
        if (typeof t.description !== "string" || t.description.length < 10) fail(`工具 ${t.name} 的 description 太短`);
        if (!t.inputSchema || t.inputSchema.type !== "object" || typeof t.inputSchema.properties !== "object")
            fail(`工具 ${t.name} 的 inputSchema 形状不对`);
    }
    for (const t of tools) {
        const a = t.annotations;
        if (!a || typeof a.title !== "string" || typeof a.readOnlyHint !== "boolean")
            fail(`工具 ${t.name} 缺 annotations/title/readOnlyHint`);
        if (!t.outputSchema || t.outputSchema.type !== "object")
            fail(`工具 ${t.name} 缺 outputSchema（type: object）`);
    }
    const schemas = new Map(tools.filter((t) => t.outputSchema).map((t) => [t.name, t.outputSchema]));
    const readonly = tools.filter((t) => t.annotations?.readOnlyHint).map((t) => t.name);
    if (readonly.length !== 11) fail(`只读工具数应为 11，实得 ${readonly.length}：${readonly.join(",")}`);
    const runTool = tools.find((t) => t.name === "mortise_run");
    if (!Array.isArray(runTool?.inputSchema?.required) || !runTool.inputSchema.required.includes("entry"))
        fail("mortise_run 的 inputSchema 缺 required: [entry]");
    sectionDone(before, `tools/list OK（${tools.length} 个工具，描述与 inputSchema 完整，annotations 齐全（11 个只读））`);

    /* 3 version / check */
    before = problems.length;
    const ver = await callTool(client, "mortise_version");
    if (ver.isError || ver.json?.ok !== true) fail(`mortise_version 失败：${ver.text.slice(0, 200)}`);
    if (!String(ver.json?.output ?? "").includes("mortise compiler")) fail(`version 输出不含 'mortise compiler'：${ver.json?.output}`);
    if (ver.json?.compiler !== compiler) fail(`version 返回的编译器路径不符：${ver.json?.compiler}`);
    if (ver.structured?.compiler !== compiler) fail("version 缺 structuredContent（或与文本不等价）");
    const okCheck = await callTool(client, "mortise_check", { text: readFileSync(okFile, "utf8") });
    if (okCheck.isError || okCheck.json?.ok !== true) fail(`合法片段检查应通过：${okCheck.text.slice(0, 300)}`);
    if (okCheck.json?.diagnosticCount !== 0) fail(`合法片段诊断数应为 0：${okCheck.json?.diagnosticCount}`);
    if (okCheck.structured?.ok !== true) fail("mortise_check 缺 structuredContent（ok）");
    const badCheck = await callTool(client, "mortise_check", { text: readFileSync(badFile, "utf8") });
    if (badCheck.isError || badCheck.json?.ok !== false) fail(`非法片段应报错：${badCheck.text.slice(0, 300)}`);
    const diags = Array.isArray(badCheck.json?.diagnostics) ? badCheck.json.diagnostics : [];
    if (!diags.some((d) => String(d.message).includes("undefined identifier")))
        fail(`非法片段诊断缺 undefined identifier：${JSON.stringify(diags).slice(0, 200)}`);
    const fileCheck = await callTool(client, "mortise_check", { path: badFile });
    if (fileCheck.isError || fileCheck.json?.ok !== false || !fileCheck.json?.diagnosticCount) fail("按 path 检查坏文件应报 1 条以上诊断");
    sectionDone(before, "mortise_version / mortise_check OK（text 合法/非法/文件路径、诊断内容）");

    /* 4 format */
    before = problems.length;
    const messy = "package app;\ns32 main() {\ns32 x=1;\nif(x>0){\nreturn x;\n}\nreturn 0;\n}\n";
    const fmt = await callTool(client, "mortise_format", { text: messy });
    if (fmt.isError || fmt.json?.ok !== true || fmt.json?.changed !== true) fail(`格式化成败/变更标记不对：${fmt.text.slice(0, 200)}`);
    const formatted = String(fmt.json?.text ?? "");
    if (!formatted.includes("    s32 x = 1;")) fail(`格式化未缩进/加空格：\n${formatted}`);
    if (!formatted.includes("    if (x > 0) {")) fail(`if 行格式化不符：\n${formatted}`);
    if (!formatted.includes("        return x;")) fail(`嵌套缩进不符：\n${formatted}`);
    const fmtSame = await callTool(client, "mortise_format", { text: formatted });
    if (fmtSame.json?.changed !== false) fail("已格式化文本再次格式化仍报 changed=true（不幂等）");
    sectionDone(before, "mortise_format OK（缩进/运算符空格/幂等）");

    /* 5 symbols / deps / tokens */
    before = problems.length;
    const sym = await callTool(client, "mortise_symbols", { path: okFile });
    if (sym.isError || sym.json?.format !== "mortise-symbols/1") fail(`symbols 格式不符：${sym.text.slice(0, 200)}`);
    if (!Array.isArray(sym.json?.symbols) || !sym.json.symbols.some((s) => s.name === "main")) fail("symbols 缺 main 符号");
    if (sym.structured?.format !== "mortise-symbols/1") fail("mortise_symbols 缺 structuredContent（format）");
    const deps = await callTool(client, "mortise_deps", { path: okFile });
    if (deps.isError || deps.json?.format !== "mortise-deps/1") fail(`deps 格式不符：${deps.text.slice(0, 200)}`);
    const toks = await callTool(client, "mortise_tokens", { path: okFile });
    if (toks.isError || toks.json?.format !== "mortise-tokens/1") fail(`tokens 格式不符：${toks.text.slice(0, 200)}`);
    if (!Array.isArray(toks.json?.tokens) || toks.json.tokens.length < 3) fail("tokens 为空或过少");
    sectionDone(before, "mortise_symbols / mortise_deps / mortise_tokens OK（JSON 形状与内容）");

    /* 5b refs */
    before = problems.length;
    const refsFile = file("refs.mortise", [
        "package app;",
        "s32 add(s32 a, s32 b) { return a + b; }",
        "s32 main() { return add(1, 2) + add(3, 4); }",
        "",
    ].join("\n"));
    const refs = await callTool(client, "mortise_refs", { path: refsFile });
    if (refs.isError || refs.json?.format !== "mortise-refs/1") fail(`refs 格式不符：${refs.text.slice(0, 200)}`);
    if (!Array.isArray(refs.json?.refs) || !refs.json.refs.some((r) => r.name === "add" && r.kind === "function"))
        fail("refs 缺 add 的函数引用");
    if (!Array.isArray(refs.json?.calls) || !refs.json.calls.some((c) => c.name === "add" && c.callerName === "main"))
        fail("refs 缺 main → add 的调用关系");
    const refsAll = await callTool(client, "mortise_refs", { path: refsFile, docOnly: false });
    if (refsAll.isError || refsAll.json?.format !== "mortise-refs/1") fail(`refs(docOnly=false) 失败：${refsAll.text.slice(0, 200)}`);
    sectionDone(before, "mortise_refs OK（引用/声明位置、main→add 调用关系、docOnly 开关）");

    /* 5b2 hover / definition（复用 LSP） */
    before = problems.length;
    {
        /* hoist 里 main 在第 2 行（1-based），return 关键字列 */
        const hover = await callTool(client, "mortise_hover", { path: refsFile, line: 3, col: 16 });
        if (hover.isError) fail(`hover 失败：${hover.text.slice(0, 200)}`);
        else if (hover.json?.found !== true) fail(`hover 应找到内容：${JSON.stringify(hover.json).slice(0, 200)}`);
        else if (!String(hover.json?.markdown ?? "").trim()) fail("hover 的 markdown 为空");
        const def = await callTool(client, "mortise_definition", { path: refsFile, line: 3, col: 21 });
        if (def.isError) fail(`definition 失败：${def.text.slice(0, 200)}`);
        else if (!(def.json?.count >= 1)) fail(`definition 应至少命中 1 个位置：${JSON.stringify(def.json).slice(0, 200)}`);
        else {
            const loc = def.json.locations[0];
            if (!Number.isInteger(loc.line) || loc.line < 1 || !Number.isInteger(loc.col) || loc.col < 1)
                fail(`definition 位置应为 1-based 整数：${JSON.stringify(loc)}`);
            if (!String(loc.uri).startsWith("file://")) fail(`definition 应返回 file:// URI：${loc.uri}`);
        }
        if (hover.structured?.found !== hover.json?.found) fail("hover 缺 structuredContent");
        if (def.structured?.count !== def.json?.count) fail("definition 缺 structuredContent");
    }
    sectionDone(before, "mortise_hover / mortise_definition OK（LSP 悬停与跨文件定义，1-based 位置）");

    /* 5b3 文档同步缓存：同一文件重复查询不重复 didOpen；内容变化后同一会话仍能命中 */
    before = problems.length;
    {
        /* 用可观察的方式验证：连续两次 hover 都应命中（若第二次因 didOpen 重建状态而失败会暴露） */
        const h1 = await callTool(client, "mortise_hover", { path: refsFile, line: 3, col: 16 });
        const h2 = await callTool(client, "mortise_hover", { path: refsFile, line: 3, col: 16 });
        if (h1.json?.found !== true || h2.json?.found !== true) fail("重复 hover 应稳定命中（文档同步缓存异常）");
        if (h1.json?.markdown !== h2.json?.markdown) fail("重复 hover 返回内容不一致");
        /* 内容变化（改文件后 hover 仍工作：内部走 didChange） */
        const changed = readFileSync(refsFile, "utf8").replace("+ add(3, 4)", "+ add(5, 6)");
        writeFileSync(refsFile, changed, "utf8");
        const h3 = await callTool(client, "mortise_hover", { path: refsFile, line: 3, col: 16 });
        if (h3.json?.found !== true) fail("文件内容变化后 hover 应仍命中（didChange 路径）");
    }
    sectionDone(before, "文档同步缓存 OK（重复查询稳定命中 / 内容变化后仍命中）");

    /* 5c 工作区符号搜索（复用 LSP workspace 索引；仓库测试夹具里必然有 Holder/Box 等名字） */
    before = problems.length;
    {
        const wsSym = await callTool(client, "mortise_workspace_symbols", { query: "Holder", limit: 10 });
        if (wsSym.isError) fail(`workspace_symbols 失败：${wsSym.text.slice(0, 300)}`);
        else if (!(wsSym.json?.count >= 1) || !wsSym.json.symbols.some((item) => item.name.includes("Holder")))
            fail(`workspace_symbols 未命中 Holder：${JSON.stringify(wsSym.json).slice(0, 300)}`);
        else if (!wsSym.json.symbols[0].location?.uri) fail("workspace_symbols 结果缺 location.uri");
        if (wsSym.structured?.count !== wsSym.json?.count) fail("workspace_symbols 缺 structuredContent");
        const empty = await callTool(client, "mortise_workspace_symbols", { query: "绝不可能命中的名字_zzz", limit: 5 });
        if (empty.isError || empty.json?.count !== 0) fail("workspace_symbols 空查询结果不符");
        const capped = await callTool(client, "mortise_workspace_symbols", { query: "", limit: 3 });
        if (capped.isError || capped.json?.symbols?.length !== 3) fail("workspace_symbols limit 截断不符");
    }
    sectionDone(before, "mortise_workspace_symbols OK（LSP workspace 索引命中 Holder / 空结果 / limit 截断）");

    /* 5d 工作区诊断（workspace/diagnostic）：仓库里必然有可诊断文件，只断言形状与数量关系 */
    before = problems.length;
    {
        const wsCheck = await callTool(client, "mortise_workspace_check", { limit: 20 });
        if (wsCheck.isError) fail(`workspace_check 失败：${wsCheck.text.slice(0, 300)}`);
        else {
            const r = wsCheck.json ?? {};
            if (typeof r.fileCount !== "number" || r.fileCount < 1) fail(`workspace_check 应检查到 ≥1 个文件，实得 ${r.fileCount}`);
            if (typeof r.diagnosticCount !== "number") fail("workspace_check 缺 diagnosticCount");
            if (!Array.isArray(r.files)) fail("workspace_check 缺 files 数组");
            else if (r.files.some((f) => !Array.isArray(f.diagnostics))) fail("workspace_check 的 files[].diagnostics 不是数组");
            if (r.ok !== (r.diagnosticCount === 0)) fail("workspace_check 的 ok 与 diagnosticCount 不一致");
            if (r.filesWithDiagnostics !== r.files.length) fail(`filesWithDiagnostics 应等于 files 条数（${r.filesWithDiagnostics} vs ${r.files.length}）`);
            for (const f of r.files) {
                for (const d of f.diagnostics) {
                    if (!["error", "warning", "info", "hint"].includes(d.severity))
                        fail(`诊断 severity 文本非法：${d.severity}`);
                    if (!Number.isInteger(d.line) || d.line < 1 || !Number.isInteger(d.col) || d.col < 1)
                        fail(`诊断行列应为 1-based 整数：${JSON.stringify(d)}`);
                }
            }
            if (wsCheck.structured?.fileCount !== r.fileCount) fail("workspace_check 缺 structuredContent");
            const tiny = await callTool(client, "mortise_workspace_check", { limit: 1 });
            if (tiny.isError || tiny.json?.fileCount !== 1) fail(`workspace_check limit=1 应只返回 1 个文件，实得 ${tiny.json?.fileCount}`);
            /* warnings 开关真实生效：false 时诊断数应 ≤ true 时的数量（同一仓库） */
            const noWarn = await callTool(client, "mortise_workspace_check", { limit: 20, warnings: false });
            if (noWarn.isError) fail(`workspace_check(warnings=false) 失败：${noWarn.text.slice(0, 200)}`);
            else if (typeof noWarn.json?.diagnosticCount !== "number") fail("workspace_check(warnings=false) 缺 diagnosticCount");
            else if (noWarn.json.diagnosticCount > (r.diagnosticCount ?? 0))
                fail(`warnings=false 的诊断数不应多于 true（${noWarn.json.diagnosticCount} > ${r.diagnosticCount}）`);
        }
    }
    sectionDone(before, "mortise_workspace_check OK（文件数/诊断数/ok 一致性/limit 截断/warnings 开关）");

    /* 6 build */
    before = problems.length;
    const outElf = join(work, "out.elf");
    const build = await callTool(client, "mortise_build", { entry: echoFile, out: outElf });
    if (build.isError || build.json?.ok !== true) fail(`构建失败：${build.text.slice(0, 300)}`);
    if (build.json?.outputPath !== outElf) fail(`构建输出路径不符：${build.json?.outputPath}`);
    if (!existsSync(outElf) || statSync(outElf).size <= 0) fail("构建产物不存在或为空");
    sectionDone(before, `mortise_build OK（产物 ${build.json?.sizeBytes} 字节）`);

    /* 7 run */
    before = problems.length;
    const runEcho = await callTool(client, "mortise_run", { entry: echoFile });
    if (runEcho.isError || runEcho.json?.ok !== true) fail(`运行 echo 失败：${runEcho.text.slice(0, 300)}`);
    if (runEcho.json?.stdout !== "hi\n") fail(`echo stdout 不符：${JSON.stringify(runEcho.json?.stdout)}`);
    if (runEcho.json?.exitCode !== 0) fail(`echo exit 不符：${runEcho.json?.exitCode}`);
    const runArgv = await callTool(client, "mortise_run", { entry: argvFile, args: ["foo"] });
    if (runArgv.json?.exitCode !== 3) fail(`argv 程序 exit 不符：${runArgv.json?.exitCode}`);
    if (runArgv.json?.stdout !== "foo\n") fail(`argv 程序 stdout 不符：${JSON.stringify(runArgv.json?.stdout)}`);
    if (runArgv.json?.ok !== false) fail("非 0 退出时 ok 应为 false");
    const runStdin = await callTool(client, "mortise_run", { entry: stdinFile, stdin: "hello\n" });
    if (runStdin.json?.stdout !== "hello\n") fail(`stdin 程序 stdout 不符：${JSON.stringify(runStdin.json?.stdout)}`);
    if (runStdin.json?.ok !== true) fail(`stdin 程序应成功：${runStdin.text.slice(0, 200)}`);
    const runSpin = await callTool(client, "mortise_run", { entry: spinFile, timeoutMs: 300 });
    if (runSpin.json?.timedOut !== true) fail(`超时程序未标记 timedOut：${runSpin.text.slice(0, 200)}`);
    sectionDone(before, "mortise_run OK（stdout / argv / exit 3 / stdin / 300ms 超时）");

    /* 7b outputSchema 校验（结构化输出契约） */
    before = problems.length;
    {
        const schemaCalls = [
            ["mortise_version", {}],
            ["mortise_check", { text: readFileSync(okFile, "utf8") }],
            ["mortise_format", { text: "package app;\ns32 main() {\ns32 x=1;\nreturn x;\n}\n" }],
            ["mortise_symbols", { path: okFile }],
            ["mortise_deps", { path: okFile }],
            ["mortise_refs", { path: refsFile }],
            ["mortise_hover", { path: refsFile, line: 3, col: 16 }],
            ["mortise_definition", { path: refsFile, line: 3, col: 21 }],
            ["mortise_workspace_check", { limit: 5 }],
            ["mortise_workspace_symbols", { query: "Holder", limit: 5 }],
            ["mortise_build", { entry: echoFile, out: join(work, "schema.elf") }],
            ["mortise_run", { entry: echoFile }],
            ["mortise_tokens", { path: okFile }],
        ];
        for (const [name, args] of schemaCalls) {
            const res = await callTool(client, name, args);
            const schema = schemas.get(name);
            if (!schema) { fail(`工具 ${name} 无 outputSchema 可校验`); continue; }
            if (res.isError) { fail(`${name} 调用失败，无法校验 outputSchema：${res.text.slice(0, 160)}`); continue; }
            if (!res.structured || typeof res.structured !== "object") { fail(`${name} 缺 structuredContent`); continue; }
            const errors = [];
            validateSchema(res.structured, schema, name, errors);
            if (errors.length) fail(`${name} 的 structuredContent 不符合 outputSchema：${errors.slice(0, 3).join("；")}`);
        }
    }
    sectionDone(before, `outputSchema 校验 OK（${schemas.size} 个工具，13 次调用）`);

    /* 8 resources */
    before = problems.length;
    const rl = await client.request("resources/list");
    const resList = Array.isArray(rl?.resources) ? rl.resources : [];
    if (resList.length < 10) fail(`resources/list 过少：${resList.length}`);
    for (const r of resList) {
        if (typeof r.uri !== "string" || typeof r.name !== "string" || typeof r.mimeType !== "string")
            fail(`资源条目字段不完整：${JSON.stringify(r)}`);
    }
    const spec = await client.request("resources/read", { uri: "mortise://spec" });
    const specText = spec?.contents?.[0]?.text ?? "";
    if (specText.length < 1000) fail(`mortise://spec 内容过短：${specText.length}`);
    const stdlibApi = await client.request("resources/read", { uri: "mortise://stdlib/api" });
    if ((stdlibApi?.contents?.[0]?.text ?? "").length < 100) fail("mortise://stdlib/api 内容过短");
    /* 标准库源码资源：分层布局下要能按层列出并读取（URI 是相对 `stdlib/mortise` 的路径） */
    const stdlibUris = resList.map((r) => r.uri).filter((u) => u.startsWith("mortise://stdlib/source/")).sort();
    if (stdlibUris.length < 31) fail(`mortise://stdlib/source/* 资源过少：${stdlibUris.length}（标准库 31 个库）`);
    for (const uri of ["mortise://stdlib/source/lang/math", "mortise://stdlib/source/util/concurrent/executor",
                       "mortise://stdlib/source/net/socket", "mortise://stdlib/source/io/stdio"]) {
        if (!stdlibUris.includes(uri)) fail(`标准库源码资源缺分层条目：${uri}`);
    }
    const mathSrc = await client.request("resources/read", { uri: "mortise://stdlib/source/lang/math" });
    if (!/library\s+namespace\s+math/.test(mathSrc?.contents?.[0]?.text ?? ""))
        fail("mortise://stdlib/source/lang/math 内容不是 math 库源码");
    const tmpl = await client.request("resources/templates/list");
    const templates = Array.isArray(tmpl?.resourceTemplates) ? tmpl.resourceTemplates : [];
    if (!templates.some((t) => String(t.uriTemplate).startsWith("mortise://workspace/")))
        fail(`resources/templates/list 缺工作区文件模板：${JSON.stringify(tmpl).slice(0, 200)}`);
    const wsRead = await client.request("resources/read", { uri: "mortise://workspace/" + encodeURIComponent("mortise-spec.md") });
    if ((wsRead?.contents?.[0]?.text ?? "").length < 1000) fail("通过模板读取工作区 mortise-spec.md 失败");
    let outsideRes = null;
    try { await client.request("resources/read", { uri: "mortise://workspace/" + encodeURIComponent("../../etc/passwd") }); } catch (e) { outsideRes = e; }
    if (!outsideRes) fail("模板资源未拦截工作区外路径");
    let rpcErr = null;
    try { await client.request("resources/read", { uri: "mortise://nope" }); } catch (e) { rpcErr = e; }
    if (rpcErr?.code !== -32002) fail(`未知资源错误码应为 -32002，实得 ${rpcErr?.code}`);
    sectionDone(before, `resources OK（${resList.length} 个静态资源 + 工作区文件模板，spec/stdlib/api 可读，越界/未知资源被拒）`);

    /* 12b 资源订阅：subscribe → 文件变化后收到 notifications/resources/updated；unsubscribe 后不再推 */
    before = problems.length;
    {
        const subInit = await client.request("initialize", {
            protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "sub", version: "1" },
        });
        if (subInit?.capabilities?.resources?.subscribe !== true) fail("capabilities.resources.subscribe 应为 true");
        const watched = file("watched.mortise", "package app;\ns32 main() { return 0; }\n");
        const uri = "mortise://workspace/" + encodeURIComponent(watched);
        await client.request("resources/subscribe", { uri });
        const countUpdates = () => client.messages.filter((m) => m.method === "notifications/resources/updated" && m.params?.uri === uri).length;
        const beforeCount = countUpdates();
        await sleep(500);
        if (countUpdates() !== beforeCount) fail("文件未变化时不应推送 updated");
        writeFileSync(watched, "package app;\ns32 main() { return 1; }\n", "utf8");
        await client.waitMessage((m) => m.method === "notifications/resources/updated" && m.params?.uri === uri, 8000);
        if (countUpdates() <= beforeCount) fail("文件变化后应推送 notifications/resources/updated");
        await client.request("resources/unsubscribe", { uri });
        const afterUnsub = countUpdates();
        writeFileSync(watched, "package app;\ns32 main() { return 2; }\n", "utf8");
        await sleep(600);
        if (countUpdates() !== afterUnsub) fail("取消订阅后不应再推送 updated");
        let badSub = null;
        try { await client.request("resources/subscribe", { uri: "mortise://nope" }); } catch (e) { badSub = e; }
        if (badSub?.code !== -32602) fail(`订阅未知资源应为 -32602，实得 ${badSub?.code}`);
    }
    sectionDone(before, "资源订阅 OK（subscribe 生效 / 变化推 updated / 未变化不推 / unsubscribe 后停止）");

    /* 9 安全 / 错误处理 / 存活 */
    before = problems.length;
    const outside = await callTool(client, "mortise_check", { path: "/etc/passwd" });
    if (outside.isError !== true || !String(outside.text).includes("工作区根目录内"))
        fail(`工作区外路径未被拒：${outside.text.slice(0, 200)}`);
    let unknownMethod = null;
    try { await client.request("nope/nothing"); } catch (e) { unknownMethod = e; }
    if (unknownMethod?.code !== -32601) fail(`未知方法错误码应为 -32601，实得 ${unknownMethod?.code}`);
    let unknownTool = null;
    try { await client.request("tools/call", { name: "nope_tool", arguments: {} }); } catch (e) { unknownTool = e; }
    if (unknownTool?.code !== -32602) fail(`未知工具错误码应为 -32602，实得 ${unknownTool?.code}`);
    const ping = await client.request("ping");
    if (ping === undefined || ping === null) fail("错误请求之后 ping 无响应");
    sectionDone(before, "安全与错误处理 OK（越界路径拒绝、-32601/-32602、出错后 ping 可用）");

    /* 9a 多根工作区：第二个 --root 里的文件同样可访问，两侧之外的仍被拒 */
    before = problems.length;
    {
        const second = mkdtempSync(join(repoRoot, "compiler", "build", "mcp-root2-"));
        const file2 = join(second, "second.mortise");
        writeFileSync(file2, "package app2;\ns32 main() { return 0; }\n", "utf8");
        const multi = startServer([repoRoot, second]);
        try {
            const init2 = await multi.request("initialize", {
                protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "multi-root", version: "1" },
            });
            if (!init2?.serverInfo?.name) fail("多根服务器 initialize 失败");
            const call = async (name, args) => {
                const res = await multi.request("tools/call", { name, arguments: args });
                return { isError: res?.isError === true, text: res?.content?.[0]?.text ?? "", json: (() => { try { return JSON.parse(res?.content?.[0]?.text ?? ""); } catch { return null; } })() };
            };
            const okIn2 = await call("mortise_check", { path: file2 });
            if (okIn2.isError) fail(`第二个根内的文件应可检查：${okIn2.text.slice(0, 200)}`);
            else if (okIn2.json?.ok !== true) fail(`第二个根内文件应通过检查：${JSON.stringify(okIn2.json).slice(0, 200)}`);
            const okIn1 = await call("mortise_check", { path: okFile });
            if (okIn1.isError) fail(`第一个根内的文件仍应可检查：${okIn1.text.slice(0, 200)}`);
            const outside = await call("mortise_check", { path: "/etc/passwd" });
            if (!outside.isError) fail("两个根之外的路径仍应被拒");
            /* 模板资源也应支持第二个根 */
            const readSecond = await multi.request("resources/read", {
                uri: "mortise://workspace/" + encodeURIComponent(file2),
            });
            if ((readSecond?.contents?.[0]?.text ?? "").length < 10) fail("模板资源未支持第二个根");
        } finally {
            try { await multi.close(); } catch { /* ignore */ }
            try { rmSync(second, { recursive: true, force: true }); } catch { /* ignore */ }
        }
    }
    sectionDone(before, "多根工作区 OK（第二个 --root 可访问 / 两个根之外仍被拒 / 模板资源同样支持）");

    /* 9b 协议边界：非法 JSON / 缺 jsonrpc → 标准错误码，且服务器不退出 */
    before = problems.length;
    client.raw("{oops");
    const parseErr = await client.waitMessage((m) => m?.error?.code === -32700);
    if (!parseErr) fail("非法 JSON 未返回 -32700");
    client.raw(JSON.stringify({ id: 999, method: "ping" }));
    const invalidReq = await client.waitMessage((m) => m?.id === 999 && m?.error?.code === -32600);
    if (!invalidReq) fail("缺 jsonrpc 的请求未返回 -32600");
    const ping2 = await client.request("ping");
    if (ping2 === undefined || ping2 === null) fail("协议错误之后服务器不可用");
    sectionDone(before, "协议边界 OK（-32700 / -32600，错误后服务器仍可用）");

    /* 9c MCP prompts：内置工作流提示词可列出、可取回（带参数替换） */
    before = problems.length;
    {
        const pl = await client.request("prompts/list");
        const prompts = Array.isArray(pl?.prompts) ? pl.prompts : [];
        const expect = ["check-file", "fix-file", "workspace-health", "explain-code", "format-file"];
        for (const name of expect) if (!prompts.some((p) => p.name === name)) fail(`prompts/list 缺 ${name}`);
        for (const p of prompts) {
            if (typeof p.description !== "string" || !p.description) fail(`prompt ${p.name} 缺 description`);
            if (!Array.isArray(p.arguments)) fail(`prompt ${p.name} 缺 arguments 数组`);
        }
        const got = await client.request("prompts/get", { name: "check-file", arguments: { path: "src/a.mortise" } });
        const text = got?.messages?.[0]?.content?.text ?? "";
        if (!text.includes("src/a.mortise")) fail(`prompts/get 未替换参数：${text.slice(0, 160)}`);
        if (got?.messages?.[0]?.role !== "user") fail("prompts/get 的 role 应为 user");
        let unknown = null;
        try { await client.request("prompts/get", { name: "nope-prompt", arguments: {} }); } catch (e) { unknown = e; }
        if (unknown?.code !== -32602) fail(`未知 prompt 错误码应为 -32602，实得 ${unknown?.code}`);
    }
    sectionDone(before, "MCP prompts OK（5 个内置提示 / 参数替换 / 未知 prompt -32602）");

    /* 9d MCP 日志：logging/setLevel 设置级别 + notifications/message 推送 */
    before = problems.length;
    {
        const countLogs = () => client.messages.filter((m) => m.method === "notifications/message" && m.params?.logger === "mortise-mcp").length;
        const logsSince = (n) => client.messages.filter((m) => m.method === "notifications/message" && m.params?.logger === "mortise-mcp").slice(n);
        /* 先设到 debug，随后一次 tools/call 应产生 debug 级通知 */
        const logsBefore = countLogs();
        await client.request("logging/setLevel", { level: "debug" });
        await sleep(120);
        const setLevelLogs = logsSince(logsBefore);
        if (!setLevelLogs.some((m) => ["notice", "debug"].includes(m.params?.level)))
            fail(`setLevel 后应收到通知（实得 ${JSON.stringify(setLevelLogs.map((m) => m.params?.level))}）`);
        await callTool(client, "mortise_version", {});
        await client.waitMessage((m) => m.method === "notifications/message" && /tools\/call mortise_version/.test(String(m.params?.data)));
        /* 未知级别 → -32602 */
        let unknown = null;
        try { await client.request("logging/setLevel", { level: "verbose" }); } catch (e) { unknown = e; }
        if (unknown?.code !== -32602) fail(`未知日志级别应为 -32602，实得 ${unknown?.code}`);
        /* 设回 warning：debug 级调用日志不再推送 */
        await client.request("logging/setLevel", { level: "warning" });
        const beforeCount = client.messages.filter((m) => m.method === "notifications/message").length;
        await callTool(client, "mortise_version", {});
        await sleep(120);
        const afterCount = client.messages.filter((m) => m.method === "notifications/message").length;
        if (afterCount !== beforeCount) fail(`warning 级别下不应再推 debug 日志（多了 ${afterCount - beforeCount} 条）`);
        await client.request("logging/setLevel", { level: "info" });
    }
    sectionDone(before, "MCP 日志 OK（setLevel 生效 / notifications/message / 未知级别 -32602）");

    /* 10b 请求取消：长任务执行中发 notifications/cancelled → 请求以 -32800 收尾且很快返回 */
    before = problems.length;
    {
        const startedAt = Date.now();
        const slow = client.request("tools/call", {
            name: "mortise_run",
            arguments: { entry: spinFile, timeoutMs: 30000 },
        });
        /* 等任务真的跑起来（≥300ms）再取消 */
        await sleep(500);
        client.notify("notifications/cancelled", { requestId: client.lastId(), reason: "测试取消" });
        let cancelledErr = null;
        try {
            const r = await slow;
            cancelledErr = { code: "resolved", message: JSON.stringify(r).slice(0, 120) };
        } catch (err) {
            cancelledErr = err;
        }
        const elapsed = Date.now() - startedAt;
        if (cancelledErr?.code !== -32800) fail(`取消后应以 -32800 收尾，实得 ${cancelledErr?.code ?? "成功"}（${cancelledErr?.message ?? ""}）`);
        if (elapsed > 10000) fail(`取消应尽快返回（实耗 ${elapsed} ms）`);
        if (!client.messages.some((m) => m.method === "notifications/message" && /取消/.test(String(m.params?.data))))
            fail("取消后应有日志通知（notifications/message）");
        /* 取消后服务器仍可用 */
        await client.request("ping");
    }
    sectionDone(before, "请求取消 OK（notifications/cancelled → -32800 / 快速返回 / 之后仍可用）");

    /* 10c 进度通知：tools/call 带 _meta.progressToken → 收到 notifications/progress（含 token） */
    before = problems.length;
    {
        const token = "probe-progress-1";
        const startedAt = Date.now();
        const res = await client.request("tools/call", {
            name: "mortise_run",
            arguments: { entry: echoFile, timeoutMs: 5000 },
            _meta: { progressToken: token },
        });
        if (res?.isError) fail(`带 progressToken 的 mortise_run 失败：${JSON.stringify(res).slice(0, 200)}`);
        const seen = client.messages.filter((m) => m.method === "notifications/progress" && m.params?.progressToken === token);
        if (!seen.length) fail("带 progressToken 的调用未收到 notifications/progress");
        else {
            const p = seen[0].params;
            if (typeof p.progress !== "number") fail(`progress 应为数字：${JSON.stringify(p)}`);
            if (p.total !== undefined && typeof p.total !== "number") fail(`total 应为数字或缺省：${JSON.stringify(p)}`);
            if (seen.length < 2) fail(`mortise_run 应至少推 2 条进度（编译/运行），实得 ${seen.length}`);
        }
        /* 未给 token 时不应推进度 */
        const beforeNoToken = client.messages.filter((m) => m.method === "notifications/progress").length;
        await client.request("tools/call", { name: "mortise_run", arguments: { entry: echoFile, timeoutMs: 5000 } });
        await sleep(150);
        const afterNoToken = client.messages.filter((m) => m.method === "notifications/progress").length;
        if (afterNoToken !== beforeNoToken) fail("未提供 progressToken 时不应推送进度");
        if (Date.now() - startedAt > 15000) fail("带进度的调用耗时异常");
    }
    sectionDone(before, "进度通知 OK（progressToken → notifications/progress / 无 token 不推）");

    /* 10 退出 */
    before = problems.length;
    const code = await client.close();
    if (code !== 0) fail(`stdin 关闭后退出码 ${code}（期望 0）`);

    sectionDone(before, "退出 OK（stdin EOF → exit 0）");
} catch (err) {
    fail(`异常：${err instanceof RpcError ? `[${err.code}] ${err.message}` : (err?.stack ?? err)}`);
} finally {
    try { if (client) await client.close(); } catch { /* ignore */ }
    try { rmSync(work, { recursive: true, force: true }); } catch { /* ignore */ }
}

if (problems.length) {
    const err = client?.stderr?.() ?? "";
    if (err.trim()) notes.push(`server stderr：${err.trim().split("\n").slice(-20).join("\n")}`);
}
const passed = problems.length === 0;
console.log(`MCP 端到端：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
