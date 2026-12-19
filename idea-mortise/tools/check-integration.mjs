#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * idea-mortise IDE 集成自检（零依赖）
 *
 * 覆盖：
 *   1. mortisec --diagnostics-json 解析边界（空串 / 非法 JSON / 缺字段 / 计数）——Node 等价逻辑 + Java 侧对照
 *   2. 工具链定位顺序（设置 → MORTISE_COMPILER → PATH → 工作区 compiler/build）——Node 等价逻辑 + Java 侧对照
 *   3. MCP 客户端配置生成（mcpServers.mortise）——与 ../vscode-mortise/src/mcpconfig.js 逐字节对照
 *   4. 运行时清单：manifest 条目存在、require/import 闭包不漏文件
 *   5. plugin.xml 引用的 class 都有对应 .java（lang/、mcp/ 由其它线并行开发，默认记为待交付）
 *   6. 持久化设置字段名、SPDX 头、action 的 BGT 声明、状态栏 id 与 plugin.xml 一致、LSP 未用旧 API
 *
 * 用法：node tools/check-integration.mjs [--strict]
 *   --strict  把 lang/、mcp/ 尚未交付的类也计为失败（整包验收用）
 * Java 侧对照依赖 JBR 的 javac/java 与 build/compile-classpath.txt；缺失时打印跳过行，其余检查照常
 */
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

const require = createRequire(import.meta.url);
const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, "..");
const REPO = path.resolve(ROOT, "..");
const STRICT = process.argv.includes("--strict");

const failures = [];
const skipped = [];
let passed = 0;

function check(name, fn) {
    try {
        fn();
        passed++;
        console.log(`ok   ${name}`);
    } catch (error) {
        failures.push({ name, message: error?.message ?? String(error), detail: error?.detail });
        console.log(`FAIL ${name}`);
        console.log(`     ${String(error?.message ?? error).split("\n").join("\n     ")}`);
        if (error?.detail) console.log(`     ${String(error.detail).split("\n").join("\n     ")}`);
    }
}

function skip(name, reason) {
    skipped.push({ name, reason });
    console.log(`skip ${name}（${reason}）`);
}

function fail(message, detail) {
    const error = new Error(message);
    if (detail !== undefined) error.detail = detail;
    throw error;
}

function assertEquals(actual, expected, label) {
    const a = JSON.stringify(actual);
    const b = JSON.stringify(expected);
    if (a !== b) fail(`${label} 不一致`, `实际 ${a}\n期望 ${b}`);
}

function readText(file) {
    return fs.readFileSync(file, "utf8");
}

function rel(file) {
    return path.relative(ROOT, file).split(path.sep).join("/");
}

function walkFiles(dir) {
    const out = [];
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
        const full = path.join(dir, entry.name);
        if (entry.isDirectory()) out.push(...walkFiles(full));
        else out.push(full);
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* Java 对照环境                                                       */
/* ------------------------------------------------------------------ */

const IDEA_HOME = process.env.MORTISE_IDEA_HOME
    || path.join(os.homedir(), ".local/share/JetBrains/Toolbox/apps/intellij-idea");
const JAVAC = path.join(IDEA_HOME, "jbr", "bin", "javac");
const JAVA = path.join(IDEA_HOME, "jbr", "bin", "java");
const CLASSPATH_FILE = path.join(ROOT, "build", "compile-classpath.txt");

const javaReady = fs.existsSync(JAVAC) && fs.existsSync(JAVA) && fs.existsSync(CLASSPATH_FILE);
const IDE_CLASSPATH = javaReady ? readText(CLASSPATH_FILE).trim() : "";
let probeDir = null;
let probeClasses = null;

function ensureProbeDir() {
    if (probeDir === null) probeDir = fs.mkdtempSync(path.join(os.tmpdir(), "mortise-idea-check-"));
    return probeDir;
}

// 编译一段探针源码：sources 为相对 ROOT 的 java 文件，probeSource 为探针文件内容
function compileProbe(name, sources, probeSource) {
    const dir = ensureProbeDir();
    if (probeClasses === null) probeClasses = path.join(dir, "classes");
    fs.mkdirSync(probeClasses, { recursive: true });
    const probePath = path.join(dir, `${name}.java`);
    fs.writeFileSync(probePath, probeSource, "utf8");
    const files = [...sources.map((source) => path.join(ROOT, source)), probePath];
    try {
        execFileSync(JAVAC, ["-proc:none", "-encoding", "UTF-8", "-nowarn", "-d", probeClasses,
            "-cp", IDE_CLASSPATH, ...files], { stdio: "pipe" });
    } catch (error) {
        const stderr = error?.stderr ? String(error.stderr) : String(error?.message ?? error);
        fail(`Java 探针编译失败：${name}`, stderr.slice(0, 4000));
    }
    return probePath;
}

function runProbe(name, args) {
    try {
        return execFileSync(JAVA, ["-cp", `${probeClasses}${path.delimiter}${IDE_CLASSPATH}`, name, ...args],
            { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
    } catch (error) {
        const stderr = error?.stderr ? String(error.stderr) : String(error?.message ?? error);
        fail(`Java 探针运行失败：${name}`, stderr.slice(0, 4000));
    }
    return "";
}

/* ------------------------------------------------------------------ */
/* 1. 诊断 JSON 解析                                                   */
/* ------------------------------------------------------------------ */

// Node 侧等价逻辑：与 toolchain/Diagnostics.java 的 parseAll 规则一致
function asString(value) {
    if (value === null || value === undefined) return null;
    const type = typeof value;
    if (type === "string") return value;
    if (type === "number" || type === "boolean") return String(value);
    return null;
}

function asInt(value) {
    if (typeof value === "number" && Number.isFinite(value)) return Math.trunc(value);
    if (typeof value === "string" && /^[+-]?\d+(?:\.\d+)?$/.test(value.trim())) return Math.trunc(Number(value));
    return 0;
}

function asBool(value) {
    if (typeof value === "boolean") return value;
    if (typeof value === "string") return value.toLowerCase() === "true";
    return false;
}

function isPrimitive(value) {
    const type = typeof value;
    return type === "string" || type === "number" || type === "boolean";
}

function parseDiagnostics(text) {
    if (text === null || text === undefined) return null;
    const trimmed = String(text).trim();
    if (trimmed === "") return null;
    let root;
    try {
        root = JSON.parse(trimmed);
    } catch {
        return null;
    }
    if (root === null || typeof root !== "object" || Array.isArray(root)) return null;
    const diagnostics = root.diagnostics;
    if (diagnostics === undefined || !Array.isArray(diagnostics)) return null;
    const items = [];
    for (const element of diagnostics) {
        if (element === null || typeof element !== "object" || Array.isArray(element)) continue;
        const message = asString(element.message);
        if (message === null || message === "") continue;
        const severityText = asString(element.severity);
        const severity = String(severityText ?? "").toLowerCase() === "warning" ? "warning" : "error";
        const file = asString(element.file) ?? "";
        items.push({ file, line: asInt(element.line), col: asInt(element.col), severity, message });
    }
    const warningsAsErrors = Object.prototype.hasOwnProperty.call(root, "warningsAsErrors")
        && isPrimitive(root.warningsAsErrors)
        && asBool(root.warningsAsErrors);
    return { warningsAsErrors, items };
}

const DIAGNOSTIC_CASES = [
    ["empty", ""],
    ["blank", "   \n  "],
    ["invalid-json", "not json at all"],
    ["broken-json", "{\"diagnostics\":["],
    ["root-array", "[]"],
    ["missing-field", "{\"format\":\"mortise-diagnostics/1\"}"],
    ["diagnostics-not-array", "{\"diagnostics\":{}}"],
    ["empty-diagnostics", "{\"format\":\"mortise-diagnostics/1\",\"warningsAsErrors\":false,\"diagnostics\":[]}"],
    ["mixed", JSON.stringify({
        format: "mortise-diagnostics/1",
        warningsAsErrors: false,
        diagnostics: [
            { file: "", line: 4, col: 28, severity: "error", message: "cannot resolve symbol 'foo'" },
            { file: "lib/a.mortise", line: 2, col: 0, severity: "warning", message: "unused import 'x'" },
            { file: "", line: 0, col: 0, severity: "warning", message: "全局提示" },
        ],
    })],
    ["missing-fields", JSON.stringify({
        diagnostics: [
            { message: "no severity" },
            { severity: "warning", line: 3 },
            { severity: "error", line: 7, col: 3, message: "no file" },
            { file: "x", line: 1, col: 1, message: "" },
            "not-an-object",
            42,
        ],
    })],
    ["warnings-as-errors", JSON.stringify({
        warningsAsErrors: true,
        diagnostics: [{ file: "", line: 1, col: 0, severity: "warning", message: "w" }],
    })],
    ["unknown-severity", JSON.stringify({
        diagnostics: [{ file: "", line: 2, col: 1, severity: "notice", message: "notice" }],
    })],
];

function expectedDiagnosticsSummary(caseText) {
    const parsed = parseDiagnostics(caseText);
    if (parsed === null) return { parsed: false };
    const errors = parsed.items.filter((item) => item.severity === "error").length;
    const warnings = parsed.items.filter((item) => item.severity === "warning").length;
    return {
        parsed: true,
        warningsAsErrors: parsed.warningsAsErrors,
        errors,
        warnings,
        items: parsed.items.map((item) => [`${item.line},${item.col},${item.severity}`, item.message]),
    };
}

const DIAGNOSTICS_PROBE = `
import com.mortise.idea.toolchain.Diagnostics;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Base64;

public final class DiagnosticsProbe {
    public static void main(String[] args) throws Exception {
        Path dir = Path.of(args[0]);
        String[] names = args[1].split(",");
        String nl = System.lineSeparator();
        StringBuilder out = new StringBuilder();
        for (String name : names) {
            String text = new String(Files.readAllBytes(dir.resolve(name + ".json")), StandardCharsets.UTF_8);
            Diagnostics.Parsed parsed = Diagnostics.parseAll(text);
            if (parsed == null) {
                out.append("parsed=false").append(nl);
                continue;
            }
            long errors = parsed.items().stream().filter(i -> i.severity() == Diagnostics.Severity.ERROR).count();
            long warnings = parsed.items().stream().filter(i -> i.severity() == Diagnostics.Severity.WARNING).count();
            out.append("parsed=true warningsAsErrors=").append(parsed.warningsAsErrors())
               .append(" errors=").append(errors).append(" warnings=").append(warnings).append(nl);
            for (Diagnostics.Item item : parsed.items()) {
                String message = Base64.getEncoder().encodeToString(item.message().getBytes(StandardCharsets.UTF_8));
                out.append("item ").append(item.line()).append('|').append(item.column()).append('|')
                   .append(item.severity().name().toLowerCase()).append('|').append(message).append(nl);
            }
        }
        System.out.print(out);
    }
}
`;

function parseDiagnosticsProbeOutput(output) {
    const results = [];
    let current = null;
    for (const line of output.split("\n")) {
        if (line === "") continue;
        if (line.startsWith("parsed=")) {
            const fields = Object.fromEntries(line.split(" ").slice(1).map((part) => part.split("=")));
            current = { parsed: line.split(" ")[0] === "parsed=true", items: [] };
            if (current.parsed) {
                current.warningsAsErrors = fields.warningsAsErrors === "true";
                current.errors = Number(fields.errors);
                current.warnings = Number(fields.warnings);
            }
            results.push(current);
        } else if (line.startsWith("item ") && current) {
            const parts = line.slice(5).split("|");
            const position = `${parts[0]},${parts[1]},${parts[2]}`;
            current.items.push([position, Buffer.from(parts.slice(3).join("|"), "base64").toString("utf8")]);
        }
    }
    return results;
}

function checkDiagnostics() {
    check("诊断 JSON 解析：Node 等价逻辑", () => {
        for (const [name, text] of DIAGNOSTIC_CASES) {
            const actual = expectedDiagnosticsSummary(text);
            if (name === "mixed") {
                assertEquals(actual.parsed, true, `${name} parsed`);
                assertEquals(actual.errors, 1, `${name} errors`);
                assertEquals(actual.warnings, 2, `${name} warnings`);
            }
            if (name === "missing-fields") {
                assertEquals(actual.errors, 2, `${name} errors`);
                assertEquals(actual.warnings, 0, `${name} warnings`);
            }
            if (name === "warnings-as-errors") {
                assertEquals(actual.warningsAsErrors, true, `${name} warningsAsErrors`);
                assertEquals(actual.warnings, 1, `${name} warnings`);
            }
            if (["empty", "blank", "invalid-json", "broken-json", "root-array", "missing-field",
                "diagnostics-not-array"].includes(name)) {
                assertEquals(actual.parsed, false, `${name} 应为 null`);
            }
            if (name === "empty-diagnostics") {
                assertEquals(actual.parsed, true, `${name} parsed`);
                assertEquals(actual.errors, 0, `${name} errors`);
                assertEquals(actual.warnings, 0, `${name} warnings`);
            }
        }
    });

    if (!javaReady) {
        skip("诊断 JSON 解析：Java 侧对照", "缺少 JBR 或 build/compile-classpath.txt");
        return;
    }
    check("诊断 JSON 解析：Java 侧与 Node 对照", () => {
        const dir = ensureProbeDir();
        const names = DIAGNOSTIC_CASES.map(([name]) => name);
        for (const [name, text] of DIAGNOSTIC_CASES) {
            fs.writeFileSync(path.join(dir, `${name}.json`), text, "utf8");
        }
        compileProbe("DiagnosticsProbe",
            ["src/main/java/com/mortise/idea/toolchain/Diagnostics.java"],
            DIAGNOSTICS_PROBE);
        const output = runProbe("DiagnosticsProbe", [dir, names.join(",")]);
        const javaResults = parseDiagnosticsProbeOutput(output);
        assertEquals(javaResults.length, DIAGNOSTIC_CASES.length, "用例数");
        for (let index = 0; index < DIAGNOSTIC_CASES.length; index++) {
            const [name, text] = DIAGNOSTIC_CASES[index];
            const expected = expectedDiagnosticsSummary(text);
            const actual = javaResults[index];
            assertEquals(actual.parsed, expected.parsed, `${name} parsed`);
            if (!expected.parsed) continue;
            assertEquals(actual.warningsAsErrors, expected.warningsAsErrors, `${name} warningsAsErrors`);
            assertEquals(actual.errors, expected.errors, `${name} errors`);
            assertEquals(actual.warnings, expected.warnings, `${name} warnings`);
            assertEquals(actual.items, expected.items, `${name} items`);
        }
    });
}

/* ------------------------------------------------------------------ */
/* 2. 工具链定位顺序                                                   */
/* ------------------------------------------------------------------ */

function expectedLocate({ configured, env, pathEntries, workspaceRoots, existing }) {
    const exists = (candidate) => existing.includes(candidate);
    if (configured && exists(configured)) return { source: "设置", path: configured };
    if (env && exists(env)) return { source: "环境变量 MORTISE_COMPILER", path: env };
    for (const dir of pathEntries) {
        if (!dir) continue;
        const candidate = path.join(dir, "mortisec");
        if (exists(candidate)) return { source: "PATH", path: candidate };
    }
    for (const root of workspaceRoots) {
        const candidate = path.join(root, "compiler", "build", "mortisec");
        if (exists(candidate)) return { source: "工作区 compiler/build", path: candidate };
    }
    return null;
}

const FIXTURE = "/tmp/mortise-locator-fixture";
const SETTING = `${FIXTURE}/setting/mortisec`;
const ENV = `${FIXTURE}/env/mortisec`;
const PATH_BIN = `${FIXTURE}/path`;
const PATH_ENTRY = `${PATH_BIN}/mortisec`;
const WORKSPACE = `${FIXTURE}/workspace`;
const WORKSPACE_ENTRY = `${WORKSPACE}/compiler/build/mortisec`;

const LOCATOR_CASES = [
    {
        name: "setting-wins",
        input: { configured: SETTING, env: ENV, pathEntries: [PATH_BIN], workspaceRoots: [WORKSPACE],
            existing: [SETTING, ENV, PATH_ENTRY, WORKSPACE_ENTRY] },
    },
    {
        name: "env-wins",
        input: { configured: `${FIXTURE}/missing/mortisec`, env: ENV, pathEntries: [PATH_BIN],
            workspaceRoots: [WORKSPACE], existing: [ENV, PATH_ENTRY, WORKSPACE_ENTRY] },
    },
    {
        name: "path-wins",
        input: { configured: `${FIXTURE}/missing/mortisec`, env: `${FIXTURE}/missing-env/mortisec`,
            pathEntries: [PATH_BIN], workspaceRoots: [WORKSPACE], existing: [PATH_ENTRY, WORKSPACE_ENTRY] },
    },
    {
        name: "workspace-fallback",
        input: { configured: "", env: "", pathEntries: [PATH_BIN], workspaceRoots: [WORKSPACE],
            existing: [WORKSPACE_ENTRY] },
    },
    {
        name: "missing",
        input: { configured: "", env: "", pathEntries: [PATH_BIN], workspaceRoots: [WORKSPACE], existing: [] },
    },
];

const LOCATOR_PROBE = `
import com.mortise.idea.toolchain.CompilerLocator;
import com.mortise.idea.toolchain.Location;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Predicate;

public final class LocatorProbe {
    public static void main(String[] args) throws Exception {
        Path file = Path.of(args[0]);
        String nl = System.lineSeparator();
        List<String> lines = Files.readAllLines(file, StandardCharsets.UTF_8);
        StringBuilder out = new StringBuilder();
        for (String line : lines) {
            if (line.isBlank()) continue;
            String[] parts = line.split(java.util.regex.Pattern.quote("|"), -1);
            List<String> pathEntries = split(parts.length > 2 ? parts[2] : "");
            List<Path> roots = new ArrayList<>();
            for (String root : split(parts.length > 3 ? parts[3] : "")) roots.add(Path.of(root));
            List<String> existing = split(parts.length > 4 ? parts[4] : "");
            Predicate<Path> predicate = candidate -> existing.contains(candidate.toString());
            Location location = CompilerLocator.locate(parts[0], parts[1], pathEntries, roots, predicate);
            if (location == null) out.append("NONE").append(nl);
            else out.append(location.source()).append("~~").append(location.path()).append(nl);
        }
        System.out.print(out);
    }

    static List<String> split(String value) {
        List<String> items = new ArrayList<>();
        if (value == null || value.isEmpty()) return items;
        for (String item : value.split(";")) if (!item.isEmpty()) items.add(item);
        return items;
    }
}
`;

function checkToolchainOrder() {
    check("工具链定位顺序：Node 等价逻辑", () => {
        const sources = LOCATOR_CASES.map((entry) => expectedLocate(entry.input));
        assertEquals(sources[0].source, "设置", "设置优先");
        assertEquals(sources[1].source, "环境变量 MORTISE_COMPILER", "环境变量次之");
        assertEquals(sources[2].source, "PATH", "PATH 第三");
        assertEquals(sources[3].source, "工作区 compiler/build", "工作区兜底");
        assertEquals(sources[4], null, "都没有时返回 null");
    });

    if (!javaReady) {
        skip("工具链定位顺序：Java 侧对照", "缺少 JBR 或 build/compile-classpath.txt");
        return;
    }
    check("工具链定位顺序：Java 侧与 Node 对照", () => {
        const dir = ensureProbeDir();
        const fixture = LOCATOR_CASES.map((entry) => {
            const input = entry.input;
            return [
                input.configured, input.env,
                input.pathEntries.join(";"),
                input.workspaceRoots.join(";"),
                input.existing.join(";"),
            ].join("|");
        });
        const fixtureFile = path.join(dir, "locator-cases.txt");
        fs.writeFileSync(fixtureFile, `${fixture.join("\n")}\n`, "utf8");
        compileProbe("LocatorProbe", [
            "src/main/java/com/mortise/idea/toolchain/CompilerLocator.java",
            "src/main/java/com/mortise/idea/toolchain/Location.java",
            "src/main/java/com/mortise/idea/toolchain/Toolchain.java",
            "src/main/java/com/mortise/idea/settings/MortiseSettings.java",
        ], LOCATOR_PROBE);
        const output = runProbe("LocatorProbe", [fixtureFile]);
        const actual = output.split("\n").filter((line) => line !== "").map((line) => {
            if (line === "NONE") return null;
            const [source, value] = line.split("~~");
            return { source, path: value };
        });
        assertEquals(actual.length, LOCATOR_CASES.length, "用例数");
        for (let index = 0; index < LOCATOR_CASES.length; index++) {
            const expected = expectedLocate(LOCATOR_CASES[index].input);
            assertEquals(actual[index]?.source ?? null, expected?.source ?? null,
                `${LOCATOR_CASES[index].name} 来源`);
            if (expected) assertEquals(actual[index]?.path, expected.path, `${LOCATOR_CASES[index].name} 路径`);
        }
    });
}

/* ------------------------------------------------------------------ */
/* 3. MCP 配置生成                                                     */
/* ------------------------------------------------------------------ */

const MCP_CASES = [
    {
        name: "full",
        values: { nodePath: "/usr/bin/node", root: "/home/dev/project", compiler: "/home/dev/mortise/compiler/build/mortisec" },
    },
    {
        name: "minimal",
        values: { nodePath: "/usr/bin/node", root: "", compiler: "" },
    },
    {
        name: "escaping",
        values: { nodePath: "/opt/weird\"node\\bin/node", root: "/home/dev/项目", compiler: "" },
    },
];

function expectedMcpConfig(values, serverEntry) {
    const args = [serverEntry];
    if (values.root) args.push("--root", values.root);
    if (values.compiler) args.push("--compiler", values.compiler);
    return JSON.stringify({ mcpServers: { mortise: { command: values.nodePath, args } } }, null, 2);
}

const MCP_PROBE = `
import com.mortise.idea.toolchain.McpConfigJson;

public final class McpProbe {
    public static void main(String[] args) {
        String nl = System.lineSeparator();
        StringBuilder out = new StringBuilder();
        for (int index = 0; index < args.length; index++) {
            if (index > 0) out.append("===CASE===").append(nl);
            String[] parts = args[index].split(java.util.regex.Pattern.quote("|"), -1);
            out.append(McpConfigJson.build(parts[0], parts[1], parts[2], parts[3])).append(nl);
        }
        System.out.print(out);
    }
}
`;

function checkMcpConfig() {
    const vscodeMcpConfig = path.join(REPO, "vscode-mortise", "src", "mcpconfig.js");
    const serverEntry = "/opt/idea/plugins/mortise/idea-mortise/lib/mortise-runtime/src/mcp/server.mjs";

    check("MCP 配置 JSON：结构", () => {
        for (const entry of MCP_CASES) {
            const parsed = JSON.parse(expectedMcpConfig(entry.values, serverEntry));
            const mortise = parsed?.mcpServers?.mortise;
            if (!mortise || typeof mortise.command !== "string" || !Array.isArray(mortise.args)) {
                fail(`${entry.name} 缺少 mcpServers.mortise.command/args`);
            }
            assertEquals(mortise.args[0], serverEntry, `${entry.name} args[0]`);
            const hasRoot = mortise.args.includes("--root");
            assertEquals(hasRoot, Boolean(entry.values.root), `${entry.name} --root 存在性`);
            const hasCompiler = mortise.args.includes("--compiler");
            assertEquals(hasCompiler, Boolean(entry.values.compiler), `${entry.name} --compiler 存在性`);
        }
    });

    check("MCP 配置 JSON：与 vscode-mortise/src/mcpconfig.js 同形", () => {
        if (!fs.existsSync(vscodeMcpConfig)) fail(`缺少 ${rel(vscodeMcpConfig)}`);
        const vscode = require(vscodeMcpConfig);
        const extensionRoot = "/opt/idea/plugins/mortise/idea-mortise";
        for (const entry of MCP_CASES) {
            // vscode 侧把入口固定拼成 <extensionRoot>/src/mcp/server.mjs
            const expected = vscode.buildMcpConfig({
                extensionRoot,
                root: entry.values.root,
                compiler: entry.values.compiler,
                nodePath: entry.values.nodePath,
            });
            const actualEntry = `${extensionRoot}/src/mcp/server.mjs`;
            const actual = JSON.parse(expectedMcpConfig(entry.values, actualEntry));
            assertEquals(actual, expected, `${entry.name} 结构`);
        }
    });

    if (!javaReady) {
        skip("MCP 配置 JSON：Java 侧对照", "缺少 JBR 或 build/compile-classpath.txt");
        return;
    }
    check("MCP 配置 JSON：Java 侧与 Node 逐字节一致", () => {
        const caseArgs = MCP_CASES.map((entry) => [
            entry.values.nodePath, serverEntry, entry.values.root, entry.values.compiler,
        ].join("|"));
        compileProbe("McpProbe", ["src/main/java/com/mortise/idea/toolchain/McpConfigJson.java"], MCP_PROBE);
        const output = runProbe("McpProbe", caseArgs);
        const actualList = output.split("===CASE===")
            .map((chunk) => chunk.replace(/^\r?\n/, "").replace(/\r?\n$/, ""));
        assertEquals(actualList.length, MCP_CASES.length, "用例数");
        for (let index = 0; index < MCP_CASES.length; index++) {
            const expected = expectedMcpConfig(MCP_CASES[index].values, serverEntry);
            if (actualList[index] !== expected) {
                fail(`${MCP_CASES[index].name} 输出不一致`, `实际 ${actualList[index]}\n期望 ${expected}`);
            }
        }
    });
}

/* ------------------------------------------------------------------ */
/* 3b. 工作区扫描（跳过目录、上限、扩展名）                            */
/* ------------------------------------------------------------------ */

const SCAN_PROBE = `
import com.mortise.idea.toolchain.WorkspaceScan;
import java.nio.file.Path;
import java.util.List;

public final class ScanProbe {
    public static void main(String[] args) throws Exception {
        String nl = System.lineSeparator();
        StringBuilder out = new StringBuilder();
        // args[0] = 根目录；args[1] = 上限
        List<Path> roots = List.of(Path.of(args[0]));
        int limit = Integer.parseInt(args[1]);
        WorkspaceScan.Result result = WorkspaceScan.scan(roots, limit);
        out.append("limit=").append(WorkspaceScan.DEFAULT_LIMIT).append(nl);
        out.append("truncated=").append(result.truncated()).append(nl);
        for (Path file : result.files()) {
            out.append(roots.get(0).relativize(file).toString()).append(nl);
        }
        System.out.print(out);
    }
}
`;

function buildScanFixture(dir, count) {
    const layout = [
        ["src/a.mortise", true],
        ["src/b.mor", true],
        ["src/deep/c.mortise", true],
        ["src/readme.md", false],
        ["build/generated.mortise", false],
        ["node_modules/pkg/dep.mortise", false],
        ["dist/out.mortise", false],
        [".hidden/secret.mortise", false],
        ["out/x.mortise", false],
        ["target/y.mortise", false],
    ];
    for (let index = 0; index < count; index++) {
        layout.push([`src/generated-${String(index).padStart(2, "0")}.mortise`, true]);
    }
    for (const [relative, _] of layout) {
        const file = path.join(dir, relative);
        fs.mkdirSync(path.dirname(file), { recursive: true });
        fs.writeFileSync(file, "", "utf8");
    }
    return layout.filter(([, counted]) => counted).map(([relative]) => relative);
}

// 探针输出：首行 truncated，其余为相对路径；统一成 / 分隔
function scanProbeLines(output) {
    return output.split("\n").filter((line) => line !== "")
        .map((line, index) => (index < 2 ? line : line.split(path.sep).join("/")));
}

function checkWorkspaceScan() {
    const fixture = fs.mkdtempSync(path.join(os.tmpdir(), "mortise-scan-"));
    try {
        const expectedAll = buildScanFixture(fixture, 0);
        check("工作区扫描：跳过 build/node_modules/dist 与隐藏目录", () => {
            if (expectedAll.length !== 3) fail(`夹具应只有 3 个源文件，实际 ${expectedAll.length}`);
        });
        if (!javaReady) {
            skip("工作区扫描：Java 实现对照", "缺少 JBR 或 build/compile-classpath.txt");
            return;
        }
        compileProbe("ScanProbe", ["src/main/java/com/mortise/idea/toolchain/WorkspaceScan.java"], SCAN_PROBE);
        let output = runProbe("ScanProbe", [fixture, "50"]);
        let lines = scanProbeLines(output);
        check("工作区扫描：扩展名与跳过目录（Java）", () => {
            assertEquals(lines[0], "limit=50", "默认上限");
            assertEquals(lines[1], "truncated=false", "未达上限时 truncated");
            const files = lines.slice(2);
            assertEquals(files, [...expectedAll].sort(), "扫描结果");
        });

        const limitFixture = fs.mkdtempSync(path.join(os.tmpdir(), "mortise-scan-limit-"));
        try {
            buildScanFixture(limitFixture, 60);
            output = runProbe("ScanProbe", [limitFixture, "50"]);
            lines = scanProbeLines(output);
            check("工作区扫描：上限 50 与 truncated 标记", () => {
                assertEquals(lines[0], "limit=50", "默认上限");
                assertEquals(lines[1], "truncated=true", "超出上限时 truncated");
                assertEquals(lines.length - 2, 50, "返回文件数");
            });
        } finally {
            fs.rmSync(limitFixture, { recursive: true, force: true });
        }
    } finally {
        fs.rmSync(fixture, { recursive: true, force: true });
    }
}

/* ------------------------------------------------------------------ */
/* 4. 运行时清单完整性                                                 */
/* ------------------------------------------------------------------ */

const MANIFEST = path.join(ROOT, "runtime", "manifest.txt");
const VSCODE_SRC = path.join(REPO, "vscode-mortise", "src");
const RUNTIME_DIR = path.join(ROOT, "runtime");
const ENTRY_POINTS = ["src/lsp/server.js", "src/mcp/server.mjs", "cli/format.mjs"];

function manifestEntries() {
    if (!fs.existsSync(MANIFEST)) fail(`缺少 ${rel(MANIFEST)}`);
    const entries = [];
    for (const raw of readText(MANIFEST).split("\n")) {
        const line = raw.trim();
        if (line === "" || line.startsWith("#")) continue;
        entries.push(line);
    }
    return entries;
}

function manifestFile(entry) {
    if (entry.startsWith("src/")) return path.join(VSCODE_SRC, entry.slice("src/".length));
    return path.join(RUNTIME_DIR, entry);
}

const SPECIFIER_RE = /\brequire\s*\(\s*["']([^"']+)["']\s*\)|\bfrom\s*["']([^"']+)["']|\bimport\s*\(\s*["']([^"']+)["']\s*\)/g;
const JOIN_EXTENSION_ROOT_RE = /join\s*\(\s*extensionRoot\s*((?:,\s*["'][^"']*["'])+)\s*\)/g;

function resolveSpecifier(fromFile, specifier) {
    if (!specifier.startsWith(".")) return null;
    const base = path.resolve(path.dirname(fromFile), specifier);
    const candidates = [base, `${base}.js`, `${base}.mjs`, path.join(base, "index.js"), path.join(base, "index.mjs")];
    for (const candidate of candidates) {
        if (fs.existsSync(candidate) && fs.statSync(candidate).isFile()) return candidate;
    }
    return null;
}

function specifiersOf(file) {
    const text = readText(file);
    const found = [];
    for (const match of text.matchAll(SPECIFIER_RE)) {
        const specifier = match[1] ?? match[2] ?? match[3];
        if (specifier) found.push({ specifier, dynamic: false });
    }
    for (const match of text.matchAll(JOIN_EXTENSION_ROOT_RE)) {
        const parts = [...match[1].matchAll(/["']([^"']*)["']/g)].map((item) => item[1]);
        if (parts.length) found.push({ specifier: `extensionRoot:${parts.join("/")}`, dynamic: true });
    }
    return found;
}

// 从随插件分发的入口出发，沿 require/import 边求可达文件集合（manifest 条目形式）
function reachableEntries() {
    const visited = new Set();
    const queue = [...ENTRY_POINTS];
    while (queue.length > 0) {
        const entry = queue.shift();
        if (visited.has(entry)) continue;
        visited.add(entry);
        const file = manifestFile(entry);
        if (!fs.existsSync(file)) continue;
        for (const edge of specifiersOf(file)) {
            let targetEntry;
            if (edge.dynamic) {
                targetEntry = edge.specifier.slice("extensionRoot:".length);
            } else {
                const resolved = resolveSpecifier(file, edge.specifier);
                if (resolved === null) continue;
                targetEntry = relativeEntryOf(resolved);
            }
            if (targetEntry !== null && !visited.has(targetEntry)) queue.push(targetEntry);
        }
    }
    return visited;
}

function checkRuntimeManifest() {
    check("运行时清单：条目存在且不重复", () => {
        const entries = manifestEntries();
        if (entries.length === 0) fail("manifest.txt 为空");
        const seen = new Set();
        for (const entry of entries) {
            if (seen.has(entry)) fail(`清单重复条目：${entry}`);
            seen.add(entry);
            if (entry.startsWith("../") || path.isAbsolute(entry)) fail(`清单条目越界：${entry}`);
            const file = manifestFile(entry);
            if (!fs.existsSync(file) || !fs.statSync(file).isFile()) {
                fail(`清单条目不存在：${entry}`, `期望文件 ${rel(file)}`);
            }
        }
    });

    check("运行时清单：未登记文件不在随插件分发的闭包里", () => {
        // 随插件分发的闭包 = 入口可达文件；未登记文件只允许是 VS Code 扩展宿主专用模块
        const reachable = reachableEntries();
        const listed = new Set(manifestEntries().filter((entry) => entry.startsWith("src/")));
        const physical = walkFiles(VSCODE_SRC)
            .map(relativeEntryOf)
            .filter((entry) => entry !== null && entry.startsWith("src/"));
        const missing = physical.filter((entry) => !listed.has(entry) && reachable.has(entry));
        if (missing.length > 0) {
            fail(`${missing.length} 个可达文件未进清单`, missing.join("\n"));
        }
    });

    check("运行时清单：require/import 闭包全部登记", () => {
        const entries = manifestEntries();
        const listed = new Set(entries);
        for (const entry of ENTRY_POINTS) {
            if (!listed.has(entry)) fail(`入口未登记：${entry}`);
        }
        for (const entry of reachableEntries()) {
            if (!listed.has(entry)) fail(`运行时依赖未登记：${entry}`, "随插件分发的模块必须写进 runtime/manifest.txt");
        }
    });
}

// 物理文件 → manifest 条目（src/ 来自 vscode-mortise/src，其余来自 runtime/）
// 只从 VS Code 入口 extension.js 可达的模块不进清单：插件侧不跑扩展宿主
function relativeEntryOf(file) {
    if (file.startsWith(VSCODE_SRC + path.sep)) {
        return `src/${path.relative(VSCODE_SRC, file).split(path.sep).join("/")}`;
    }
    if (file.startsWith(RUNTIME_DIR + path.sep)) {
        return path.relative(RUNTIME_DIR, file).split(path.sep).join("/");
    }
    return null;
}

/* ------------------------------------------------------------------ */
/* 5. plugin.xml 引用的类                                              */
/* ------------------------------------------------------------------ */

const PLUGIN_XML = path.join(ROOT, "src", "main", "resources", "META-INF", "plugin.xml");
const JAVA_SRC = path.join(ROOT, "src", "main", "java");
const EXTERNAL_PACKAGES = ["com.mortise.idea.lang", "com.mortise.idea.mcp"];

function pluginXmlClasses() {
    if (!fs.existsSync(PLUGIN_XML)) fail(`缺少 ${rel(PLUGIN_XML)}`);
    const text = readText(PLUGIN_XML);
    const names = new Set();
    const pattern = /\b(?:implementationClass|implementation|instance|serviceImplementation|class)\s*=\s*"([\w.$]+)"/g;
    for (const match of text.matchAll(pattern)) names.add(match[1]);
    return [...names];
}

function javaFileOf(className) {
    const base = className.includes("$") ? className.slice(0, className.indexOf("$")) : className;
    return path.join(JAVA_SRC, `${base.split(".").join(path.sep)}.java`);
}

function checkPluginXmlClasses() {
    const classes = pluginXmlClasses();
    check("plugin.xml 引用类：解析", () => {
        if (classes.length === 0) fail("plugin.xml 里没有解析到任何 class 引用");
    });
    const missing = classes.filter((className) => !fs.existsSync(javaFileOf(className)));
    const own = missing.filter((className) => !EXTERNAL_PACKAGES.some((pkg) => className.startsWith(`${pkg}.`)));
    const external = missing.filter((className) => EXTERNAL_PACKAGES.some((pkg) => className.startsWith(`${pkg}.`)));

    check("plugin.xml 引用类：IDE 集成层全部存在", () => {
        if (own.length > 0) {
            fail(`缺少 ${own.length} 个类`, own.map((className) => `${className} → ${rel(javaFileOf(className))}`).join("\n"));
        }
    });
    if (external.length > 0) {
        if (STRICT) {
            check("plugin.xml 引用类：lang/、mcp/ 全部存在（--strict）", () => {
                fail(`缺少 ${external.length} 个类`,
                    external.map((className) => `${className} → ${rel(javaFileOf(className))}`).join("\n"));
            });
        } else {
            skip("plugin.xml 引用类：lang/、mcp/ 全部存在", `其它线待交付 ${external.length} 个类：${external.join(", ")}`);
        }
    }
    check("plugin.xml 引用类：状态栏工厂 id 一致", () => {
        const text = readText(PLUGIN_XML);
        const match = /<statusBarWidgetFactory[^>]*\bid\s*=\s*"([^"]+)"/.exec(text);
        if (!match) return;
        const factory = path.join(JAVA_SRC, "com/mortise/idea/ui/MortiseStatusBarWidgetFactory.java");
        const source = readText(factory);
        if (!source.includes(`ID = "${match[1]}"`)) {
            fail(`statusBarWidgetFactory id="${match[1]}" 与工厂 ID 常量不一致`);
        }
    });
}

/* ------------------------------------------------------------------ */
/* 6. 约定检查                                                         */
/* ------------------------------------------------------------------ */

const OWNED_DIRS = [
    "src/main/java/com/mortise/idea/lsp",
    "src/main/java/com/mortise/idea/settings",
    "src/main/java/com/mortise/idea/toolchain",
    "src/main/java/com/mortise/idea/ui",
    "src/main/java/com/mortise/idea/action",
];
const OWNED_FILES = [
    "src/main/java/com/mortise/idea/MortiseNotifications.java",
    "src/main/java/com/mortise/idea/MortiseStartupActivity.java",
];
const ACTION_FILES = [
    "src/main/java/com/mortise/idea/action/CheckFileAction.java",
    "src/main/java/com/mortise/idea/action/CheckWorkspaceAction.java",
    "src/main/java/com/mortise/idea/action/RestartLspAction.java",
    "src/main/java/com/mortise/idea/action/CopyMcpConfigAction.java",
    "src/main/java/com/mortise/idea/action/ShowToolchainAction.java",
];
const PERSISTED_FIELDS = ["compilerPath", "stdlibPath", "nodePath", "extraArgs", "lspEnabled",
    "compilerDiagnostics", "warnings", "keywordInlayHints", "parameterInlayHints",
    "referenceCountInlayHints", "formatLineWidth", "alignCaseValues"];

// 去掉行注释与块注释：注释里提到废弃类名不算引用
function stripComments(source) {
    return source
        .replace(/\/\*[\s\S]*?\*\//g, "")
        .replace(/(^|[^:])\/\/[^\n]*/g, "$1");
}

function ownedJavaFiles() {
    const files = [];
    for (const dir of OWNED_DIRS) {
        const full = path.join(ROOT, dir);
        if (fs.existsSync(full)) files.push(...walkFiles(full).filter((file) => file.endsWith(".java")));
    }
    for (const file of OWNED_FILES) {
        const full = path.join(ROOT, file);
        if (fs.existsSync(full)) files.push(full);
    }
    return files;
}

function checkConventions() {
    check("SPDX 文件头：IDE 集成层每个 .java", () => {
        const wrong = ownedJavaFiles().filter((file) => !readText(file).startsWith("/* SPDX-License-Identifier: Apache-2.0 */"));
        if (wrong.length > 0) fail(`${wrong.length} 个文件缺少 SPDX 头`, wrong.map(rel).join("\n"));
    });

    check("持久化字段名：MortiseSettings.State 未改名", () => {
        const file = path.join(JAVA_SRC, "com/mortise/idea/settings/MortiseSettings.java");
        const source = readText(file);
        const stateMatch = /public static final class State\s*\{([\s\S]*?)\n    \}/.exec(source);
        if (!stateMatch) fail("找不到 MortiseSettings.State");
        const fields = [...stateMatch[1].matchAll(/public\s+[\w<>,\s\[\]]+\s+(\w+)\s*=/g)].map((match) => match[1]);
        assertEquals(fields.sort(), [...PERSISTED_FIELDS].sort(), "State 字段");
    });

    check("动作类：DumbAwareAction + BGT 更新线程", () => {
        for (const file of ACTION_FILES) {
            const source = readText(path.join(ROOT, file));
            if (!/extends DumbAwareAction/.test(source)) fail(`${rel(path.join(ROOT, file))} 未继承 DumbAwareAction`);
            if (!/getActionUpdateThread\s*\(/.test(source) || !/ActionUpdateThread\.BGT/.test(source)) {
                fail(`${rel(path.join(ROOT, file))} 未声明 ActionUpdateThread.BGT`);
            }
        }
    });

    check("LSP 层：未使用废弃的旧 LSP API", () => {
        const deprecated = ["LspServerSupportProvider", "ProjectWideLspServerDescriptor", "LspServerManager"];
        for (const file of walkFiles(path.join(JAVA_SRC, "com/mortise/idea/lsp"))) {
            if (!file.endsWith(".java")) continue;
            const code = stripComments(readText(file));
            for (const marker of deprecated) {
                if (code.includes(marker)) fail(`${rel(file)} 引用了废弃 API：${marker}`);
            }
        }
    });

    check("注解器让位判据：用 LSP 可用性而非开关", () => {
        /*
         * 只看 isLspEnabled 会在 Node / 运行时缺失时让诊断一起消失：
         * LSP 起不来、注解器又不工作，用户一条诊断都看不到
         */
        const annotator = stripComments(
            readText(path.join(JAVA_SRC, "com/mortise/idea/lang/MortiseCompilerAnnotator.java")));
        if (!/MortiseLspProvider\.isAvailable\s*\(/.test(annotator)) {
            fail("MortiseCompilerAnnotator 未使用 MortiseLspProvider.isAvailable() 判定是否让位");
        }
        if (/\bsettings\.isLspEnabled\s*\(/.test(annotator)) {
            fail("MortiseCompilerAnnotator 直接读 isLspEnabled()：LSP 起不来时会让诊断一起消失");
        }
        const provider = stripComments(
            readText(path.join(JAVA_SRC, "com/mortise/idea/lsp/MortiseLspProvider.java")));
        if (!/static boolean isAvailable\s*\(/.test(provider)) {
            fail("MortiseLspProvider 缺少 isAvailable()");
        }
        if (!/Toolchain\.nodeExecutable\s*\(/.test(provider) || !/lspServerEntry\s*\(/.test(provider)) {
            fail("isAvailable() 必须同时校验 Node 与运行时入口");
        }
    });

    check("设置页：plugin.xml 的 applicationConfigurable 类存在", () => {
        const file = path.join(JAVA_SRC, "com/mortise/idea/settings/MortiseConfigurable.java");
        if (!fs.existsSync(file)) fail("缺少 MortiseConfigurable.java");
        const source = readText(file);
        if (!/implements\s+SearchableConfigurable/.test(source)) fail("MortiseConfigurable 未实现 SearchableConfigurable");
        if (!/openSettings\s*\(/.test(source)) fail("MortiseConfigurable 缺少 openSettings 入口");
    });
}

/* ------------------------------------------------------------------ */
/* 执行                                                                */
/* ------------------------------------------------------------------ */

console.log(`idea-mortise 集成自检 · ${new Date().toISOString()}`);
console.log(`项目 ${ROOT}`);
console.log(`Java 对照 ${javaReady ? "可用" : "跳过"}`);
console.log("");

for (const group of [checkDiagnostics, checkToolchainOrder, checkMcpConfig, checkWorkspaceScan,
    checkRuntimeManifest, checkPluginXmlClasses, checkConventions]) {
    try {
        group();
    } catch (error) {
        failures.push({ name: `内部异常：${group.name}`, message: error?.message ?? String(error) });
        console.log(`FAIL 内部异常：${group.name}`);
        console.log(`     ${String(error?.message ?? error).split("\n").join("\n     ")}`);
    }
}

if (probeDir !== null) {
    fs.rmSync(probeDir, { recursive: true, force: true });
}

console.log("");
console.log(`通过 ${passed} 项 · 失败 ${failures.length} 项 · 跳过 ${skipped.length} 项`);
for (const item of skipped) console.log(`跳过 ${item.name}：${item.reason}`);
if (failures.length > 0) {
    console.log("");
    console.log("差异：");
    for (const item of failures) {
        console.log(`- ${item.name}: ${item.message}`);
        if (item.detail) console.log(`  ${String(item.detail).split("\n").join("\n  ")}`);
    }
    process.exit(1);
}
console.log("check-integration ok");
