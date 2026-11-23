/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 编译器接口：定位 mortisec、拼参数、解析诊断、运行 check（纯 Node，不依赖 vscode）
 *
 * 诊断输出统一为 VS Code 友好的对象：
 *   { line, col, length, severity, message, code }
 * line 与 col 都是 0-based（编译器输出是「1-based 行号 + 0-based 列号」，这里行号统一减 1）
 * code 取值：lex / parse / sema / cli（cli 为命令行级错误，没有行列，落在 0:0）
 *
 * 被忽略的行：空行、warning: 前缀、semantic check passed / semantic check failed 汇总行
 * 其余无法归类的非空行按 cli 文件级诊断处理，message 保留原文
 *
 * 未保存内容用 runBufferCompiler：写同目录临时快照再编译，结束后删除
 */

const { execFile } = require("node:child_process");
const { appendFileSync, statSync, unlinkSync, writeFileSync } = require("node:fs");
const { basename, delimiter, dirname, extname, join } = require("node:path");
const { homedir } = require("node:os");

const BINARY_NAME = process.platform === "win32" ? "mortisec.exe" : "mortisec";
const DEFAULT_TIMEOUT = 10000;
/* refs-json 会带上「当前文档 + 工作区 + 随附 stdlib」全部引用的位置；随 stdlib 增长，
 * 1 MiB 已不够（实测 `stdout maxBuffer length exceeded` 会让 hover/调用层级
 * 静默失效）—— 放宽到 8 MiB */
const DEFAULT_MAX_BUFFER = 8 * 1024 * 1024;

const RE_LEX = /^lex error: line (\d+) col (\d+): (.*)$/;
const RE_PARSE = /^(.+?): parse error: (.*?) \(line (\d+) col (\d+)\)\s*$/;
const RE_SEMA = /^sema error: line (\d+) col (\d+): (.*)$/;
const RE_WARN = /^warning: line (\d+) col (\d+): (.*)$/;
/* 汇总行不是诊断；**带行列**的 warning 解析为 severity=warning 诊断，
 * 命令行级（无行列）的 warning 仍忽略 */
const RE_IGNORE = /^\s*$|^\s*semantic check (?:passed|failed)\b|^\s*warning:(?! line \d+ col \d+:)/;

function defaultExists(file) {
    try {
        return statSync(file).isFile();
    } catch {
        return false;
    }
}

/* 查找顺序：mortise.compiler.path > PATH > 每个工作区的 compiler/build/mortisec
 * workspaceFolders 传字符串路径数组；existsFn 可注入，便于单测 */
function locateCompiler(options = {}) {
    const {
        configuredPath = "",
        workspaceFolders = [],
        pathEntries = (process.env.PATH ?? "").split(delimiter),
        existsFn = defaultExists,
    } = options;

    const configured = String(configuredPath ?? "").trim();
    if (configured && existsFn(configured)) return { path: configured, source: "setting" };

    for (const dir of pathEntries) {
        if (!dir) continue;
        const candidate = join(dir, BINARY_NAME);
        if (existsFn(candidate)) return { path: candidate, source: "path" };
    }

    for (const folder of workspaceFolders) {
        if (!folder) continue;
        const candidate = join(folder, "compiler", "build", BINARY_NAME);
        if (existsFn(candidate)) return { path: candidate, source: "workspace" };
    }

    return null;
}

/* 子命令必须在第一个参数：mortisec check <file> [额外参数] */
function buildArgs(file, extraArgs = []) {
    if (!file) throw new Error("buildArgs: 缺少文件路径");
    if (!Array.isArray(extraArgs)) throw new Error("buildArgs: extraArgs 必须是数组");
    return ["check", String(file), ...extraArgs.map(String)];
}

/* 消息里第一个引号内的符号长度；拿不到就用 1 */
function symbolLength(message) {
    const m = /[`'"]([^`'"]+)[`'"]/.exec(message);
    return m ? Math.max(1, m[1].length) : 1;
}

function makeDiagnostic(line1Based, col0Based, message, code, severity = "error") {
    const line = Math.max(0, Number(line1Based) - 1);
    const col = Math.max(0, Number(col0Based));
    return {
        line,
        col,
        length: symbolLength(message),
        severity,
        message,
        code,
    };
}

/* 纯函数：编译器 stdout + stderr 文本 → 诊断数组（保持输出顺序，去重） */
function parseDiagnostics(output) {
    const text = String(output ?? "");
    const diagnostics = [];
    const seen = new Set();

    for (const rawLine of text.split(/\r?\n/)) {
        const line = rawLine.trimEnd();
        if (RE_IGNORE.test(line)) continue;

        let diag = null;
        let m;
        if ((m = RE_LEX.exec(line))) {
            diag = makeDiagnostic(m[1], m[2], m[3], "lex");
        } else if ((m = RE_PARSE.exec(line))) {
            diag = makeDiagnostic(m[3], m[4], m[2], "parse");
        } else if ((m = RE_SEMA.exec(line))) {
            diag = makeDiagnostic(m[1], m[2], m[3], "sema");
        } else if ((m = RE_WARN.exec(line))) {
            diag = makeDiagnostic(m[1], m[2], m[3], "warning", "warning");
        } else {
            /* 命令行级错误：无行列，原文落到 0:0 */
            const message = line.trim();
            diag = { line: 0, col: 0, length: symbolLength(message), severity: "error", message, code: "cli" };
        }

        const key = `${diag.line}:${diag.col}:${diag.code}:${diag.message}`;
        if (seen.has(key)) continue;
        seen.add(key);
        diagnostics.push(diag);
    }
    return diagnostics;
}

function firstNonEmptyLine(text) {
    for (const line of String(text ?? "").split(/\r?\n/)) {
        if (line.trim() !== "") return line.trim();
    }
    return "";
}

/* 运行 mortisec check <file>；返回 { ok, status, diagnostics, raw, stdout, stderr, error }
 * options: extraArgs / timeout / maxBuffer / cwd / signal（AbortSignal，deactivate 时中止子进程） */
/* 诊断开关：`MORTISE_DEBUG_ARGS=1` 时把完整命令行追加到 `~/.mortise-idea-args.log`
 * （与 IDEA 的 CompilerRunner 同一份），用于排查「编辑器里报了但手工复现不出来」的诊断
 * 默认关闭、零开销 */
function logArgsIfRequested(compilerPath, args) {
    if (!process.env.MORTISE_DEBUG_ARGS) return;
    try {
        appendFileSync(join(homedir(), ".mortise-idea-args.log"),
            `${new Date().toISOString()} ${compilerPath} ${args.join(" ")}\n`);
    } catch {
        /* 日志写失败不影响编译 */
    }
}

function runCompiler(compilerPath, file, options = {}) {
    const {
        extraArgs = [],
        timeout = DEFAULT_TIMEOUT,
        maxBuffer = DEFAULT_MAX_BUFFER,
        cwd,
        signal,
    } = options;

    let args;
    try {
        args = buildArgs(file, extraArgs);
    } catch (err) {
        return Promise.resolve({
            ok: false,
            status: null,
            diagnostics: [{ line: 0, col: 0, length: 1, severity: "error", message: String(err.message), code: "cli" }],
            raw: "",
            stdout: "",
            stderr: "",
            error: String(err.message),
        });
    }

    logArgsIfRequested(compilerPath, args);
    return new Promise((resolve) => {
        execFile(compilerPath, args, { timeout, maxBuffer, cwd, signal, windowsHide: true },
            (error, stdout, stderr) => {
                const out = String(stdout ?? "");
                const errOut = String(stderr ?? "");
                const raw = [out, errOut].filter((s) => s !== "").join("\n");
                const diagnostics = parseDiagnostics(raw);
                const ok = !error;
                const status = error?.code ?? (ok ? 0 : null);

                if (!ok && diagnostics.length === 0) {
                    /* 没有可解析诊断时不能吞掉错误：带上 stderr 摘要或进程错误 */
                    const summary = firstNonEmptyLine(errOut) || firstNonEmptyLine(out) ||
                        (error?.killed ? `mortisec 超时（${timeout} ms）` : "") ||
                        error?.message || "mortisec 运行失败";
                    diagnostics.push({
                        line: 0, col: 0, length: 1, severity: "error",
                        message: summary, code: "cli",
                    });
                }

                resolve({
                    ok,
                    status,
                    diagnostics,
                    raw,
                    stdout: out,
                    stderr: errOut,
                    error: error ? String(error.message) : null,
                });
            });
    });
}

/* 同目录临时快照路径：.mortise-check-<主文件名>-<序号>.mortise
 * 同目录是为了让编译器按输入文件所在目录并入同目录的库源码，语义与磁盘文件一致 */
let tempSeq = 0;
function tempCheckPath(file, seq = ++tempSeq) {
    const target = String(file);
    return join(dirname(target), `.mortise-check-${basename(target, extname(target))}-${seq}.mortise`);
}

/* 诊断消息里的临时路径换回真实文件名（纯函数） */
function replaceTempPath(message, tempPath, displayPath) {
    const text = String(message ?? "");
    if (!tempPath) return text;
    return text.split(String(tempPath)).join(String(displayPath));
}

/* 用内存文本跑一次 check：写同目录临时文件 → runCompiler → 删临时文件
 * 返回与 runCompiler 同形状，另加 { tempPath, cleanupError, writeError }
 * 写临时文件失败不抛，返回 writeError=true（由调用方写输出通道并跳过） */
async function runBufferCompiler(compilerPath, file, text, options = {}) {
    const {
        seq = ++tempSeq,
        extraArgs = [],
        timeout = DEFAULT_TIMEOUT,
        maxBuffer = DEFAULT_MAX_BUFFER,
        cwd,
        signal,
    } = options;

    let tempPath = null;
    try {
        tempPath = tempCheckPath(file, seq);
        writeFileSync(tempPath, String(text ?? ""), "utf8");
    } catch (err) {
        try { if (tempPath) unlinkSync(tempPath); } catch { /* 忽略清理失败 */ }
        return {
            ok: false, status: null, diagnostics: [], raw: "", stdout: "", stderr: "",
            error: `写临时检查文件失败：${err?.message ?? err}`,
            tempPath: null, cleanupError: null, writeError: true,
        };
    }

    /* 快照替代的是**原文件**：若原文件本身在 `--stdlib` 目录里（编辑标准库源码时就是这样），
     * `--stdlib` 会把原文件也收录进来 ⇒ 同一批声明进单元两次，报
     * 「duplicate declaration of function 'println' in namespace 'io'」
     * 这里显式告诉编译器把原文件排除掉。原文件不存在（新建未保存）时无需排除 */
    const args = [...extraArgs];
    const hasStdlib = args.some((arg) => arg === "--stdlib");
    const alreadyExcluded = args.some((arg, i, all) => arg === "--stdlib-exclude");
    if (hasStdlib && !alreadyExcluded && defaultExists(file)) {
        args.push("--stdlib-exclude", String(file));
    }

    let result = null;
    let cleanupError = null;
    try {
        result = await runCompiler(compilerPath, tempPath, { extraArgs: args, timeout, maxBuffer, cwd, signal });
    } finally {
        try { unlinkSync(tempPath); } catch (err) { cleanupError = String(err?.message ?? err); }
    }

    return {
        ...result,
        diagnostics: result.diagnostics.map((item) => ({
            ...item,
            message: replaceTempPath(item.message, tempPath, String(file)),
        })),
        raw: replaceTempPath(result.raw, tempPath, String(file)),
        tempPath,
        cleanupError,
        writeError: false,
    };
}

/* 用内存文本跑一次 `--symbols-json`（LSP documentSymbol / definition / references / rename 用）
 * 返回 { ok, status, symbols, files, error, writeError }；JSON 里的临时快照路径会换回真实路径
 * 语法错误时编译器退出码非 0，symbols 为空、error 带 stderr 首行 */
async function runSymbolsJson(compilerPath, file, text, options = {}) {
    const {
        seq = ++tempSeq,
        timeout = DEFAULT_TIMEOUT,
        maxBuffer = DEFAULT_MAX_BUFFER,
        cwd,
        signal,
    } = options;
    let tempPath = null;
    try {
        tempPath = tempCheckPath(file, seq);
        writeFileSync(tempPath, String(text ?? ""), "utf8");
    } catch (err) {
        try { if (tempPath) unlinkSync(tempPath); } catch { /* ignore */ }
        return { ok: false, status: null, symbols: [], files: [], error: `写临时文件失败：${err?.message ?? err}`, writeError: true };
    }
    const execArgs = ["--symbols-json", tempPath];
    const run = new Promise((resolve) => {
        execFile(compilerPath, execArgs, { timeout, maxBuffer, cwd, signal, windowsHide: true },
            (error, stdout, stderr) => {
                resolve({
                    error,
                    stdout: String(stdout ?? ""),
                    stderr: String(stderr ?? ""),
                });
            });
    });
    let result;
    try {
        result = await run;
    } finally {
        try { unlinkSync(tempPath); } catch { /* ignore */ }
    }
    let parsed = null;
    if (result.stdout) {
        try {
            const raw = replaceTempPath(result.stdout, tempPath, String(file));
            parsed = JSON.parse(raw);
        } catch {
            parsed = null;
        }
    }
    const symbols = Array.isArray(parsed?.symbols) ? parsed.symbols : [];
    const files = Array.isArray(parsed?.files) ? parsed.files : [];
    const namespaces = Array.isArray(parsed?.namespaces) ? parsed.namespaces : [];
    const ok = !result.error && parsed !== null;
    const errText = result.stderr.trim().split(/\r?\n/)[0] || result.error?.message || "";
    return { ok, status: result.error?.code ?? (ok ? 0 : null), symbols, files, namespaces, error: ok ? null : errText, writeError: false };
}

/* 把源文件编译成 ET_REL 对象（LSP 用于给工作区库单元/随附 stdlib 预先建 `.lib`，检查时用 --lib 传入） */
function runObjBuild(compilerPath, file, outPath, extraArgs = [], options = {}) {
    const { timeout = DEFAULT_TIMEOUT, maxBuffer = DEFAULT_MAX_BUFFER, cwd, signal } = options;
    const args = ["--obj", String(file), "-o", String(outPath), ...extraArgs.map(String)];
    logArgsIfRequested(compilerPath, args);
    return new Promise((resolve) => {
        execFile(compilerPath, args, { timeout, maxBuffer, cwd, signal, windowsHide: true },
            (error, stdout, stderr) => {
                resolve({
                    ok: !error,
                    status: error?.code ?? null,
                    stdout: String(stdout ?? ""),
                    stderr: String(stderr ?? ""),
                    error: error ? String(error.message) : null,
                });
            });
    });
}

/* 用内存文本跑一次 `--refs-json`（LSP 精确定义/引用/重命名用；允许语义错误、返回已解析引用） */
async function runRefsJson(compilerPath, file, text, options = {}) {
    const {
        seq = ++tempSeq,
        extraArgs = [],
        extraInputs = [],          /* 额外源文件（工作区库单元/随附 stdlib）：让引用解析到**源码**声明位置 */
        fromDisk = false,          /* true：直接对磁盘文件跑（不写临时快照；跨文件扫描闭文件用） */
        timeout = DEFAULT_TIMEOUT,
        maxBuffer = DEFAULT_MAX_BUFFER,
        cwd,
        signal,
    } = options;
    let tempPath = null;
    let target = String(file);
    if (!fromDisk) {
        try {
            tempPath = tempCheckPath(file, seq);
            writeFileSync(tempPath, String(text ?? ""), "utf8");
            target = tempPath;
        } catch (err) {
            try { if (tempPath) unlinkSync(tempPath); } catch { /* ignore */ }
            return { ok: false, refs: [], files: [], error: `写临时文件失败：${err?.message ?? err}`, writeError: true };
        }
    }
    const inputs = extraInputs.map(String).filter((p) => p && p !== target);
    const args = ["--refs-json", target, ...inputs, ...extraArgs.map(String)];
    let result;
    try {
        result = await new Promise((resolve) => {
            execFile(compilerPath, args, { timeout, maxBuffer, cwd, signal, windowsHide: true },
                (error, stdout, stderr) => resolve({
                    error,
                    stdout: String(stdout ?? ""),
                    stderr: String(stderr ?? ""),
                }));
        });
    } finally {
        if (tempPath) {
            try { unlinkSync(tempPath); } catch { /* ignore */ }
        }
    }
    let parsed = null;
    if (result.stdout) {
        try {
            const raw = tempPath ? replaceTempPath(result.stdout, tempPath, String(file)) : result.stdout;
            parsed = JSON.parse(raw);
        } catch {
            parsed = null;
        }
    }
    const refs = Array.isArray(parsed?.refs) ? parsed.refs : [];
    const calls = Array.isArray(parsed?.calls) ? parsed.calls : [];
    const files = Array.isArray(parsed?.files) ? parsed.files : [];
    const errText = result.stderr.trim().split(/\r?\n/)[0] || result.error?.message || "";
    return { ok: parsed !== null, refs, calls, files, error: parsed !== null ? null : errText };
}

/* 用内存文本跑一次 `--tokens-json`（LSP semanticTokens 用；只做词法） */
async function runTokensJson(compilerPath, file, text, options = {}) {
    const { seq = ++tempSeq, timeout = DEFAULT_TIMEOUT, maxBuffer = DEFAULT_MAX_BUFFER, cwd, signal } = options;
    let tempPath = null;
    try {
        tempPath = tempCheckPath(file, seq);
        writeFileSync(tempPath, String(text ?? ""), "utf8");
    } catch (err) {
        try { if (tempPath) unlinkSync(tempPath); } catch { /* ignore */ }
        return { ok: false, tokens: [], error: `写临时文件失败：${err?.message ?? err}`, writeError: true };
    }
    let result;
    try {
        result = await new Promise((resolve) => {
            execFile(compilerPath, ["--tokens-json", tempPath], { timeout, maxBuffer, cwd, signal, windowsHide: true },
                (error, stdout, stderr) => resolve({ error, stdout: String(stdout ?? ""), stderr: String(stderr ?? "") }));
        });
    } finally {
        try { unlinkSync(tempPath); } catch { /* ignore */ }
    }
    let parsed = null;
    if (result.stdout) {
        try { parsed = JSON.parse(replaceTempPath(result.stdout, tempPath, String(file))); } catch { parsed = null; }
    }
    const tokens = Array.isArray(parsed?.tokens) ? parsed.tokens : [];
    return { ok: parsed !== null, tokens, error: parsed !== null ? null : (result.stderr.trim().split(/\r?\n/)[0] || result.error?.message || "") };
}

module.exports = {
    runObjBuild,
    runRefsJson,
    runTokensJson,
    runSymbolsJson,
    BINARY_NAME,
    DEFAULT_TIMEOUT,
    locateCompiler,
    buildArgs,
    parseDiagnostics,
    runCompiler,
    tempCheckPath,
    replaceTempPath,
    runBufferCompiler,
};
