#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP 自检：Java 侧工具清单与随插件分发的 Node MCP 服务器逐项比对
 *
 * 做的事：
 *   1. 编译 mcp 包并运行 McpToolManifest，取 Java 侧真实 descriptor（名称 / schema / 只读注解）
 *   2. 真实拉起 Node MCP 服务器：initialize → notifications/initialized → tools/list → tools/call
 *   3. 双向比对工具名集合；校验每个工具的入参 schema 是合法 object schema，且 required 都在 properties 内
 *   4. 校验 mortise-mcp.xml 的扩展点声明指向 MortiseMcpToolsProvider
 *
 * 用法：node tools/check-mcp.mjs [--root <工作区>] [--keep]
 * 退出码：全部通过 0；任一失败 1
 */
import { spawn, spawnSync } from "node:child_process";
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const projectDir = resolve(here, "..");
const repoRoot = resolve(projectDir, "..");

const failures = [];
const notes = [];
const cleanups = [];

function cleanup(action) {
    cleanups.push(action);
}

function ok(message) {
    console.log(`ok   ${message}`);
}

function fail(message) {
    failures.push(message);
    console.log(`FAIL ${message}`);
}

function note(message) {
    notes.push(message);
    console.log(`note ${message}`);
}

/* ---------- 参数 ---------- */

function parseArgs(argv) {
    const out = { root: repoRoot, keep: false };
    for (let i = 0; i < argv.length; i++) {
        const arg = argv[i];
        if (arg === "--root") { out.root = resolve(argv[++i] ?? repoRoot); continue; }
        if (arg.startsWith("--root=")) { out.root = resolve(arg.slice("--root=".length)); continue; }
        if (arg === "--keep") { out.keep = true; continue; }
        if (arg === "--help" || arg === "-h") { out.help = true; continue; }
        throw new Error(`未知参数：${arg}（支持 --root / --keep / --help）`);
    }
    return out;
}

const options = parseArgs(process.argv.slice(2));
if (options.help) {
    console.log("用法：node tools/check-mcp.mjs [--root <工作区>] [--keep]");
    process.exit(0);
}

/* ---------- 环境定位 ---------- */

const ideaHome = process.env.MORTISE_IDEA_HOME
    || join(process.env.HOME ?? "", ".local/share/JetBrains/Toolbox/apps/intellij-idea");
const javac = join(ideaHome, "jbr", "bin", "javac");
const java = join(ideaHome, "jbr", "bin", "java");
const classpathFile = join(projectDir, "build", "compile-classpath.txt");

/* 运行时目录：构建产物优先；干净检出时按 manifest 从源码拼装到临时目录 */
function resolveRuntimeDir() {
    const built = join(projectDir, "build", "generated", "runtime-resources", "mortise-runtime");
    if (existsSync(join(built, "src", "mcp", "server.mjs"))) return { dir: built, assembled: false };
    const staged = mkdtempSync(join(tmpdir(), "mortise-mcp-runtime-"));
    cleanups.push(() => {
        if (!options.keep) removeQuietly(staged);
    });
    for (const entry of runtimeManifestEntries()) {
        const source = entry.startsWith("src/")
            ? join(repoRoot, "vscode-mortise", entry)
            : join(projectDir, "runtime", entry);
        if (!existsSync(source)) continue;
        const target = join(staged, entry);
        mkdirSync(dirname(target), { recursive: true });
        copyFileSync(source, target);
    }
    return { dir: staged, assembled: true };
}

const runtime = resolveRuntimeDir();
const runtimeDir = runtime.dir;
const nodeServerCandidates = [
    join(runtimeDir, "src", "mcp", "server.mjs"),
    join(repoRoot, "vscode-mortise", "src", "mcp", "server.mjs"),
];
const compilerCandidates = [
    join(repoRoot, "compiler", "build", "mortisec"),
    process.env.MORTISE_COMPILER ?? "",
];

function firstFile(candidates) {
    for (const candidate of candidates) {
        if (!candidate) continue;
        try {
            if (statSync(candidate).isFile()) return candidate;
        } catch { /* 下一个候选 */ }
    }
    return null;
}

const serverEntry = firstFile(nodeServerCandidates);
const compilerPath = firstFile(compilerCandidates);

/* ---------- JSON Schema 校验 ---------- */

const TYPE_NAMES = new Set(["null", "boolean", "object", "array", "number", "string", "integer"]);

function schemaProblems(schema, where, depth = 0) {
    const problems = [];
    if (schema === null || typeof schema !== "object" || Array.isArray(schema)) {
        return [`${where} 不是对象`];
    }
    /* 空 schema 即「任意值」：JSON Schema 合法形态，数组元素形状由编译器 JSON 决定 */
    if (depth > 0 && Object.keys(schema).length === 0) return problems;
    if (schema.type === undefined && schema.oneOf === undefined && schema.anyOf === undefined
        && schema.const === undefined && schema.enum === undefined) {
        problems.push(`${where} 缺少 type`);
    }
    if (schema.type !== undefined) {
        const types = Array.isArray(schema.type) ? schema.type : [schema.type];
        for (const type of types) {
            if (!TYPE_NAMES.has(type)) problems.push(`${where}.type 非法：${String(type)}`);
        }
    }
    if (schema.properties !== undefined) {
        if (schema.type !== "object") problems.push(`${where} 有 properties 但 type 不是 object`);
        if (typeof schema.properties !== "object" || Array.isArray(schema.properties)) {
            problems.push(`${where}.properties 不是对象`);
        } else {
            for (const [key, value] of Object.entries(schema.properties)) {
                problems.push(...schemaProblems(value, `${where}.properties.${key}`, depth + 1));
            }
        }
    }
    if (schema.required !== undefined) {
        if (!Array.isArray(schema.required) || schema.required.some((item) => typeof item !== "string")) {
            problems.push(`${where}.required 不是字符串数组`);
        } else if (schema.properties && typeof schema.properties === "object") {
            for (const key of schema.required) {
                if (!Object.hasOwn(schema.properties, key)) {
                    problems.push(`${where}.required 含未声明属性：${key}`);
                }
            }
        }
    }
    if (schema.additionalProperties !== undefined && typeof schema.additionalProperties !== "boolean"
        && typeof schema.additionalProperties !== "object") {
        problems.push(`${where}.additionalProperties 类型非法`);
    }
    if (schema.items !== undefined) {
        if (schema.type !== "array") problems.push(`${where} 有 items 但 type 不是 array`);
        problems.push(...schemaProblems(schema.items, `${where}.items`, depth + 1));
    }
    return problems;
}

/** MCP 工具入参 schema 的硬约束 */
function inputSchemaProblems(schema, where) {
    const problems = schemaProblems(schema, where);
    if (schema === null || typeof schema !== "object") return problems;
    if (schema.type !== "object") problems.push(`${where}.type 必须是 object`);
    if (schema.properties === undefined) problems.push(`${where} 缺少 properties`);
    if (typeof schema.additionalProperties !== "boolean") {
        problems.push(`${where}.additionalProperties 必须是布尔值`);
    }
    return problems;
}

/* ---------- Java 侧工具清单 ---------- */

function javaManifest() {
    if (!existsSync(javac) || !existsSync(classpathFile)) {
        return { ok: false, reason: `缺少 javac 或 ${classpathFile}` };
    }
    const classpath = readFileSync(classpathFile, "utf8").trim();
    const outDir = mkdtempSync(join(tmpdir(), "mortise-mcp-classes-"));
    try {
        const sources = [];
        const walk = (dir) => {
            for (const entry of readdirSafe(dir)) {
                const full = join(dir, entry);
                if (statSafe(full)?.isDirectory()) { walk(full); continue; }
                if (entry.endsWith(".java")) sources.push(full);
            }
        };
        walk(join(projectDir, "src", "main", "java", "com", "mortise", "idea", "mcp"));
        if (!sources.length) return { ok: false, reason: "mcp 包没有 Java 源文件" };

        const compile = runSync(javac, [
            "-proc:none", "-encoding", "UTF-8", "-nowarn", "-d", outDir, "-cp", classpath,
            "-sourcepath", join(projectDir, "src", "main", "java"), ...sources,
        ]);
        if (compile.status !== 0) {
            return { ok: false, reason: `javac 失败：${compile.stderr.trim().split("\n").slice(0, 3).join(" / ")}` };
        }
        const run = runSync(java, ["-Dfile.encoding=UTF-8", "-cp", `${outDir}${pathSeparator()}${classpath}`,
            "com.mortise.idea.mcp.McpToolManifest"]);
        if (run.status !== 0) {
            return { ok: false, reason: `McpToolManifest 执行失败：${run.stderr.trim().split("\n")[0] ?? ""}` };
        }
        const parsed = JSON.parse(run.stdout);
        return { ok: true, tools: parsed.tools, outDir, classpath, classes: outDir };
    } catch (error) {
        removeQuietly(outDir);
        return { ok: false, reason: `Java 工具清单异常：${error?.message ?? error}` };
    }
}

function pathSeparator() {
    return process.platform === "win32" ? ";" : ":";
}

function readdirSafe(dir) {
    try {
        return readdirSync(dir);
    } catch {
        return [];
    }
}

function statSafe(path) {
    try {
        return statSync(path);
    } catch {
        return null;
    }
}

function removeQuietly(dir) {
    try {
        rmSync(dir, { recursive: true, force: true });
    } catch { /* 临时目录残留不影响结果 */ }
}

function runSync(command, args) {
    return spawnSync(command, args, { encoding: "utf8" });
}

/* ---------- Node MCP 服务器 ---------- */

class StdioClient {
    constructor(command, args, cwd) {
        this.child = spawn(command, args, { cwd, stdio: ["pipe", "pipe", "pipe"] });
        this.buffer = "";
        this.stderr = "";
        this.pending = new Map();
        this.nextId = 1;
        this.child.stdout.on("data", (chunk) => this.onData(chunk));
        this.child.stderr.on("data", (chunk) => { this.stderr += chunk.toString(); });
    }

    onData(chunk) {
        this.buffer += chunk.toString();
        let index;
        while ((index = this.buffer.indexOf("\n")) >= 0) {
            const line = this.buffer.slice(0, index).trim();
            this.buffer = this.buffer.slice(index + 1);
            if (!line) continue;
            let message;
            try {
                message = JSON.parse(line);
            } catch {
                continue;
            }
            if (message.id !== undefined && this.pending.has(message.id)) {
                const settle = this.pending.get(message.id);
                this.pending.delete(message.id);
                settle(message);
            }
        }
    }

    request(method, params, timeoutMs = 20000) {
        const id = this.nextId++;
        return new Promise((resolvePromise, rejectPromise) => {
            const timer = setTimeout(() => {
                this.pending.delete(id);
                rejectPromise(new Error(`${method} 超时（${timeoutMs} ms）`));
            }, timeoutMs);
            this.pending.set(id, (message) => {
                clearTimeout(timer);
                if (message.error) rejectPromise(new Error(`${method} 失败：${JSON.stringify(message.error)}`));
                else resolvePromise(message.result);
            });
            this.child.stdin.write(`${JSON.stringify({ jsonrpc: "2.0", id, method, params })}\n`);
        });
    }

    notify(method, params) {
        this.child.stdin.write(`${JSON.stringify({ jsonrpc: "2.0", method, params })}\n`);
    }

    close() {
        try { this.child.stdin.end(); } catch { /* 已关闭 */ }
        try { this.child.kill("SIGKILL"); } catch { /* 已退出 */ }
    }
}

async function nodeServerTools() {
    if (!serverEntry) return { ok: false, reason: "找不到 MCP 服务器入口（vscode-mortise/src/mcp/server.mjs 或构建产物）" };
    const args = [serverEntry, "--root", options.root];
    if (compilerPath) args.push("--compiler", compilerPath);
    const client = new StdioClient(process.execPath, args, options.root);
    try {
        const init = await client.request("initialize", {
            protocolVersion: "2025-06-18",
            capabilities: { roots: {}, tools: {} },
            clientInfo: { name: "mortise-check-mcp", version: "0.1.0" },
        });
        if (!init?.capabilities?.tools) return { ok: false, reason: "initialize 未声明 tools 能力" };
        if (!init?.serverInfo?.name) return { ok: false, reason: "initialize 未给 serverInfo" };
        client.notify("notifications/initialized", {});
        const listed = await client.request("tools/list", {});
        const tools = Array.isArray(listed?.tools) ? listed.tools : [];
        const versionCall = await client.request("tools/call", { name: "mortise_version", arguments: {} });
        const checkCall = await client.request("tools/call", {
            name: "mortise_check",
            arguments: { text: "fn main() { let value: s32 = \"text\"; }", warnings: true },
        });
        return { ok: true, init, tools, versionCall, checkCall };
    } finally {
        client.close();
    }
}

/* ---------- 校验 ---------- */

function checkXml() {
    const file = join(projectDir, "src", "main", "resources", "META-INF", "mortise-mcp.xml");
    if (!existsSync(file)) {
        fail("mortise-mcp.xml 不存在");
        return;
    }
    const text = readFileSync(file, "utf8");
    if (!/mcpServer\.mcpToolsProvider/.test(text)) fail("mortise-mcp.xml 缺少 mcpServer.mcpToolsProvider 扩展点");
    else ok("mortise-mcp.xml 扩展点 mcpServer.mcpToolsProvider");
    if (!/com\.mortise\.idea\.mcp\.MortiseMcpToolsProvider/.test(text)) {
        fail("mortise-mcp.xml 未指向 com.mortise.idea.mcp.MortiseMcpToolsProvider");
    } else {
        ok("mortise-mcp.xml 实现类 MortiseMcpToolsProvider");
    }
}

/* Java 侧工具有效性：manifest 的 calls 模式逐个调用 13 个工具，校验 JSON 形状 */
function checkJavaCalls(classpath, classes) {
    const env = { ...process.env };
    if (existsSync(runtimeDir)) env.MORTISE_RUNTIME_DIR = runtimeDir;
    const run = spawnSync(java, ["-Dfile.encoding=UTF-8", "-Duser.dir=" + options.root,
        "-cp", `${classes}${pathSeparator()}${classpath}`, "com.mortise.idea.mcp.McpToolManifest", "calls"],
        { encoding: "utf8", env });
    if (run.status !== 0) {
        fail(`Java 调用探针失败：${(run.stderr ?? "").trim().split("\n").slice(-3).join(" / ")}`);
        return;
    }
    let report;
    try {
        report = JSON.parse(run.stdout);
    } catch {
        fail("Java 调用探针输出不是 JSON");
        return;
    }
    for (const notice of report.skipped ?? []) note(notice);
    let bad = 0;
    for (const call of report.calls ?? []) {
        if (call.error) {
            fail(`Java ${call.name} 调用失败：${call.error}`);
            bad++;
            continue;
        }
        if (call.errorResult) {
            fail(`Java ${call.name} 返回 isError`);
            bad++;
            continue;
        }
        if (!call.structuredContent) {
            fail(`Java ${call.name} 缺 structuredContent`);
            bad++;
            continue;
        }
        try {
            const parsed = JSON.parse(call.text);
            if (typeof parsed !== "object" || parsed === null) {
                fail(`Java ${call.name} JSON 不是对象`);
                bad++;
            }
        } catch {
            fail(`Java ${call.name} 文本不是 JSON`);
            bad++;
        }
    }
    if (bad === 0) ok(`Java 侧工具调用：${(report.calls ?? []).length} 个工具产出结构化 JSON`);
}

/* 外部 MCP 客户端配置：mcpServers.mortise 的 command/args 必须能拉起随插件分发的服务器 */
function checkClientConfig(classpath, classes) {
    const env = { ...process.env };
    if (existsSync(runtimeDir)) env.MORTISE_RUNTIME_DIR = runtimeDir;
    const run = spawnSync(java, ["-Dfile.encoding=UTF-8", "-Duser.dir=" + options.root,
        "-cp", `${classes}${pathSeparator()}${classpath}`, "com.mortise.idea.mcp.McpToolManifest", "config"],
        { encoding: "utf8", env });
    if (run.status !== 0) {
        fail(`客户端配置生成失败：${(run.stderr ?? "").trim().split("\n").slice(-2).join(" / ")}`);
        return;
    }
    let config;
    try {
        config = JSON.parse(run.stdout);
    } catch {
        fail("客户端配置不是 JSON");
        return;
    }
    const server = config?.mcpServers?.mortise;
    if (!server) {
        fail("客户端配置缺 mcpServers.mortise");
        return;
    }
    if (typeof server.command !== "string" || !server.command) fail("客户端配置缺 command");
    if (!Array.isArray(server.args) || server.args.length === 0) {
        fail("客户端配置缺 args");
        return;
    }
    const entry = server.args[0];
    if (!String(entry).endsWith("server.mjs")) fail(`客户端配置 args[0] 不是 MCP 服务器入口：${entry}`);
    const rootIndex = server.args.indexOf("--root");
    if (rootIndex < 0 || !server.args[rootIndex + 1]) fail("客户端配置缺 --root");
    if (!server.args.includes("--compiler")) note("客户端配置没有 --compiler（未探测到 mortisec）");
    ok("客户端配置：mcpServers.mortise command/args 可拉起服务器");
}

function checkJavaTools(manifest) {
    const names = new Set();
    for (const tool of manifest.tools) {
        if (typeof tool.name !== "string" || !tool.name.startsWith("mortise_")) {
            fail(`Java 工具名非法：${String(tool.name)}`);
            continue;
        }
        if (names.has(tool.name)) fail(`Java 侧工具名重复：${tool.name}`);
        names.add(tool.name);
        if (!tool.title) fail(`${tool.name} 缺 title`);
        if (!tool.description) fail(`${tool.name} 缺 description`);
        const problems = inputSchemaProblems(tool.inputSchema, `${tool.name}.inputSchema`);
        for (const problem of problems) fail(problem);
        if (tool.outputSchema) {
            const outputProblems = schemaProblems(tool.outputSchema, `${tool.name}.outputSchema`);
            for (const problem of outputProblems) fail(problem);
            if (tool.outputSchema.type !== "object") fail(`${tool.name}.outputSchema.type 必须是 object`);
        } else {
            fail(`${tool.name} 缺 outputSchema`);
        }
        if (typeof tool.readOnly !== "boolean" || typeof tool.idempotent !== "boolean") {
            fail(`${tool.name} 注解缺 readOnly/idempotent`);
        }
    }
    if (names.size !== manifest.tools.length) fail("Java 侧工具数与会话数不一致");
    if (names.size !== 13) fail(`Java 侧工具数应为 13，实际 ${names.size}`);
    ok(`Java 侧工具清单：${names.size} 个，schema 合法`);
    return names;
}

function checkNodeTools(server) {
    const names = new Set();
    for (const tool of server.tools) {
        if (typeof tool.name !== "string") {
            fail("Node 侧工具缺名称");
            continue;
        }
        if (names.has(tool.name)) fail(`Node 侧工具名重复：${tool.name}`);
        names.add(tool.name);
        const problems = inputSchemaProblems(tool.inputSchema, `${tool.name}.inputSchema`);
        for (const problem of problems) fail(`Node ${problem}`);
        if (tool.outputSchema) {
            for (const problem of schemaProblems(tool.outputSchema, `${tool.name}.outputSchema`)) {
                fail(`Node ${problem}`);
            }
        }
        if (!tool.annotations || typeof tool.annotations.readOnlyHint !== "boolean") {
            fail(`Node ${tool.name} 缺 annotations.readOnlyHint`);
        }
    }
    ok(`Node 侧工具清单：${names.size} 个，schema 合法`);
    return names;
}

function checkNamesMatch(javaNames, nodeNames) {
    for (const name of javaNames) {
        if (!nodeNames.has(name)) fail(`Node 侧缺工具：${name}`);
    }
    for (const name of nodeNames) {
        if (!javaNames.has(name)) fail(`Java 侧缺工具：${name}`);
    }
    ok(`工具名双向一致：${javaNames.size} ↔ ${nodeNames.size}`);
}

function checkAnnotations(javaTools, nodeTools) {
    const nodeByName = new Map(nodeTools.map((tool) => [tool.name, tool]));
    for (const tool of javaTools) {
        const peer = nodeByName.get(tool.name);
        if (!peer || !peer.annotations) continue;
        if (Boolean(peer.annotations.readOnlyHint) !== tool.readOnly) {
            fail(`${tool.name} readOnlyHint 两侧不一致：Java=${tool.readOnly} Node=${peer.annotations.readOnlyHint}`);
        }
        if (Boolean(peer.annotations.idempotentHint) !== tool.idempotent) {
            fail(`${tool.name} idempotentHint 两侧不一致：Java=${tool.idempotent} Node=${peer.annotations.idempotentHint}`);
        }
    }
    ok("工具注解两侧一致（readOnly / idempotent）");
}

function checkCalls(server) {
    const version = server.versionCall;
    if (!version || version.isError === true) fail("mortise_version 调用失败");
    else {
        const text = version.content?.find((item) => item.type === "text")?.text ?? "";
        let payload = null;
        try {
            payload = JSON.parse(text);
        } catch {
            fail("mortise_version 返回不是 JSON");
        }
        if (payload) {
            if (payload.ok !== true) fail("mortise_version ok 不为 true");
            if (!payload.compiler) fail("mortise_version 缺 compiler");
            if (!payload.root) fail("mortise_version 缺 root");
            if (!version.structuredContent) fail("mortise_version 缺 structuredContent");
            else ok(`tools/call mortise_version：${String(payload.output ?? "").slice(0, 60)}`);
        }
    }

    const check = server.checkCall;
    if (!check || check.isError === true) fail("mortise_check 调用失败");
    else {
        const text = check.content?.find((item) => item.type === "text")?.text ?? "";
        let payload = null;
        try {
            payload = JSON.parse(text);
        } catch {
            fail("mortise_check 返回不是 JSON");
        }
        if (payload) {
            const diagnostics = Array.isArray(payload.diagnostics) ? payload.diagnostics : null;
            if (!diagnostics) fail("mortise_check 缺 diagnostics 数组");
            else if (diagnostics.length === 0) fail("mortise_check 对非法片段没有诊断");
            else if (typeof diagnostics[0]?.line !== "number" || diagnostics[0].line < 1) {
                fail("mortise_check 诊断行号不是 1-based");
            } else {
                ok(`tools/call mortise_check：${diagnostics.length} 条诊断 · ${diagnostics[0].message}`);
            }
        }
    }
}

function checkEnvironment() {
    if (!compilerPath) fail("找不到 mortisec：先构建 compiler");
    else ok(`mortisec：${compilerPath}`);
    if (!serverEntry) fail("找不到 Node MCP 服务器入口");
    else ok(`MCP 服务器入口：${serverEntry}`);
    if (!existsSync(join(projectDir, "runtime", "cli", "format.mjs"))) {
        fail("runtime/cli/format.mjs 不存在");
    } else {
        ok("格式化 CLI：runtime/cli/format.mjs");
    }
    const entries = runtimeManifestEntries();
    if (!entries.includes("src/mcp/server.mjs")) fail("runtime/manifest.txt 缺 src/mcp/server.mjs");
    else ok(`runtime/manifest.txt 条目 ${entries.length} 个（含 src/mcp/server.mjs）`);
    if (runtime.assembled) note("运行时目录按 manifest 从源码拼装（无 Gradle 构建产物）");
    else checkRuntimeArtifact(entries, runtimeDir);
}

function runtimeManifestEntries() {
    try {
        return readFileSync(join(projectDir, "runtime", "manifest.txt"), "utf8")
            .split("\n").map((line) => line.trim())
            .filter((line) => line && !line.startsWith("#"));
    } catch {
        fail("runtime/manifest.txt 不可读");
        return [];
    }
}

/** 构建产物完整性：清单逐项存在；与 vscode-mortise 源码逐字节一致（src/ 部分） */
function checkRuntimeArtifact(entries, runtimeDir) {
    let missing = 0;
    for (const entry of entries) {
        if (!existsSync(join(runtimeDir, entry))) {
            fail(`运行时产物缺文件：${entry}`);
            missing++;
        }
    }
    if (missing === 0) ok(`运行时产物完整：${entries.length} 个条目`);
    let drifted = 0;
    for (const entry of entries) {
        if (!entry.startsWith("src/")) continue;
        const built = join(runtimeDir, entry);
        const source = join(repoRoot, "vscode-mortise", entry);
        if (!existsSync(built) || !existsSync(source)) continue;
        if (readFileSync(built, "utf8") !== readFileSync(source, "utf8")) {
            note(`构建产物与源码不同：${entry}（重跑 Gradle 同步任务）`);
            drifted++;
        }
    }
    if (drifted === 0) ok("运行时产物与 vscode-mortise 源码一致");
}

/* ---------- 主流程 ---------- */

async function main() {
    console.log(`工作区：${options.root}`);
    checkEnvironment();
    checkXml();

    const javaSide = javaManifest();
    if (!javaSide.ok) {
        fail(`Java 侧工具清单不可用：${javaSide.reason}`);
        return;
    }
    if (!options.keep) cleanup(() => removeQuietly(javaSide.outDir));
    const javaNames = checkJavaTools(javaSide);
    checkJavaCalls(javaSide.classpath, javaSide.classes);
    checkClientConfig(javaSide.classpath, javaSide.classes);

    const serverSide = await nodeServerTools();
    if (!serverSide.ok) {
        fail(`Node MCP 服务器不可用：${serverSide.reason}`);
        return;
    }
    ok(`Node 服务器：${serverSide.init.serverInfo.name} ${serverSide.init.serverInfo.version}`
        + ` · 协议 ${serverSide.init.protocolVersion}`);
    const nodeNames = checkNodeTools(serverSide);
    checkNamesMatch(javaNames, nodeNames);
    checkAnnotations(javaSide.tools, serverSide.tools);
    checkCalls(serverSide);
}

try {
    await main();
} catch (error) {
    fail(`异常：${error?.message ?? error}`);
} finally {
    for (const action of cleanups.reverse()) {
        try {
            action();
        } catch { /* 清理失败不影响结论 */ }
    }
}

if (notes.length) {
    console.log("");
    for (const message of notes) console.log(`note ${message}`);
}
if (failures.length) {
    console.log("");
    console.log(`失败 ${failures.length} 项`);
    process.exit(1);
}
console.log("");
console.log("check-mcp ok");
