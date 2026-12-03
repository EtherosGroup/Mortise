/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP 服务器的编译器桥（纯 Node，无依赖）
 *
 * 职责：
 *  - 定位 mortisec：--compiler / MORTISE_COMPILER > PATH > <root>/compiler/build/mortisec；
 *  - 探测标准库目录：<root>/stdlib/mortise（分层布局，根下只有子目录）；
 *  - 路径安全：工具收到的相对路径一律解析到 root 内，越界即报错；
 *  - execFile 包装：超时、输出上限、stdin 管道（供 mortise_run 用），**从不经过 shell**
 */
import { execFile } from "node:child_process";
import { existsSync, mkdtempSync, rmSync, statSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { dirname, extname, isAbsolute, join, relative, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const here = dirname(fileURLToPath(import.meta.url));
export const extensionRoot = resolve(here, "..", "..");
export const repoRootGuess = resolve(extensionRoot, "..");
const { BINARY_NAME, locateCompiler } = require(join(extensionRoot, "src", "compiler.js"));

export const MAX_TIMEOUT_MS = 30000;
export const DEFAULT_TIMEOUT_MS = 15000;
export const MAX_OUTPUT = 4 * 1024 * 1024;

/* 解析多个 root（`--root` 可重复）：去重保序；任一不存在则报错 */
export function resolveRoots(argRoots) {
    const list = (Array.isArray(argRoots) ? argRoots : [argRoots]).filter((r) => typeof r === "string" && r.trim() !== "");
    if (!list.length) return [resolveRoot("")];
    const out = [];
    for (const raw of list) {
        const root = resolveRoot(raw);
        if (!out.includes(root)) out.push(root);
    }
    return out;
}

/* 解析 root：--root / MORTISE_ROOT / cwd，必须是目录 */
export function resolveRoot(argRoot) {
    const root = resolve(argRoot || process.env.MORTISE_ROOT || process.cwd());
    let st = null;
    try { st = statSync(root); } catch { /* ignore */ }
    if (!st || !st.isDirectory()) throw new Error(`工作区根目录不存在或不是目录：${root}`);
    return root;
}

/* 解析 mortisec：显式路径优先；复用扩展的 locateCompiler（PATH + <root>/compiler/build） */
export function resolveCompiler(root, argCompiler) {
    const configuredPath = String(argCompiler || process.env.MORTISE_COMPILER || "").trim();
    const found = locateCompiler({ configuredPath, workspaceFolders: [root] });
    if (!found) {
        throw new Error(
            "未找到 mortisec：请用 --compiler 指定，或设置 MORTISE_COMPILER，" +
            "或把 mortisec 放进 PATH / <root>/compiler/build/",
        );
    }
    return found.path;
}

/* 探测标准库目录：优先 root 下，其次与编译器同仓库布局（compiler/build/mortisec → ../../stdlib/mortise） */
export function detectStdlibDir(root, compilerPath) {
    /* 起与扩展共用同一套发现顺序（src/stdlib.js）：设置/环境变量 → 工作区根 →
     * 编译器上两级 → 扩展目录；这里多一个「仓库根猜测」兜底（服务器常从仓库里启动）
     * 标准库根是分层的 `stdlib/mortise`，判定用 isStdlibDir 的递归探测（根下没有直接的 .mortise） */
    const { detectStdlib, isStdlibDir } = require(join(extensionRoot, "src", "stdlib.js"));
    const result = detectStdlib({ workspaceRoots: [root], compilerPath });
    if (result.dir) return result.dir;
    const guess = join(repoRootGuess, "stdlib", "mortise");
    return isStdlibDir(guess) ? guess : null;
}


/* root 内路径断言：相对路径按 root 解析；越界抛错；可选要求文件存在 */
export function pathInside(root, p, { mustExist = false, ext = null, what = "路径" } = {}) {
    if (typeof p !== "string" || p.trim() === "") throw new Error(`${what}不能为空`);
    const abs = isAbsolute(p) ? resolve(p) : resolve(root, p);
    const rel = relative(root, abs);
    if (rel === "" || rel.startsWith(".." + sep) || rel === ".." || (rel.startsWith("..") && !rel.startsWith(".." + sep)))
        throw new Error(`${what}必须是工作区根目录内的路径：${p}`);
    if (ext && !ext.includes(extname(abs))) throw new Error(`${what}扩展名必须是 ${ext.join(" / ")}：${p}`);
    if (mustExist) {
        let st = null;
        try { st = statSync(abs); } catch { /* ignore */ }
        if (!st || !st.isFile()) throw new Error(`${what}不存在或不是文件：${p}`);
    }
    return abs;
}

/* 多根版 pathInside：路径落在**任一** root 内即合法（返回绝对路径）；都不在则报错 */
export function pathInsideAny(roots, p, opts = {}) {
    const list = Array.isArray(roots) && roots.length ? roots : [resolveRoot("")];
    const errors = [];
    for (const root of list) {
        try {
            return pathInside(root, p, opts);
        } catch (err) {
            errors.push(err?.message ?? String(err));
        }
    }
    const what = opts.what ?? "路径";
    throw new Error(`${what}必须是工作区根目录内的路径：${p}（根：${list.join("、")}）`);
}

/* 运行 mortisec（execFile，不经过 shell）；返回 {code,stdout,stderr,signal,timedOut,durationMs} */
export function runCompiler(compilerPath, args, { cwd, timeoutMs = DEFAULT_TIMEOUT_MS, input = null, signal = null } = {}) {
    const started = Date.now();
    const tmo = Math.min(MAX_TIMEOUT_MS, Math.max(100, Number(timeoutMs) || DEFAULT_TIMEOUT_MS));
    return new Promise((resolvePromise) => {
        const child = execFile(
            compilerPath,
            args.map(String),
            { cwd, timeout: tmo, killSignal: "SIGKILL", maxBuffer: MAX_OUTPUT, encoding: "utf8" },
            (err, stdout, stderr) => {
                const timedOut = Boolean(err && err.killed);
                const signal = err && err.signal ? err.signal : null;
                const code = err && typeof err.code === "number" ? err.code : (err ? 1 : 0);
                resolvePromise({
                    code,
                    stdout: String(stdout ?? ""),
                    stderr: String(stderr ?? ""),
                    signal,
                    timedOut,
                    durationMs: Date.now() - started,
                });
            },
        );
        if (input !== null && child.stdin) {
            child.stdin.on("error", () => { /* 程序可能不读 stdin 就退出：EPIPE 不影响结果 */ });
            child.stdin.end(String(input));
        }
        attachAbort(child, signal);
    });
}

/* 把 AbortSignal 接到子进程：触发时 SIGKILL（清理回调里会补齐 cancelled 标记） */
function attachAbort(child, signal, onAbort) {
    if (!signal) return;
    if (signal.aborted) { try { child.kill("SIGKILL"); } catch { /* ignore */ } ; if (onAbort) onAbort(); return; }
    const abort = () => {
        try { child.kill("SIGKILL"); } catch { /* ignore */ }
        if (onAbort) onAbort();
    };
    signal.addEventListener("abort", abort, { once: true });
}

/* 运行编译出来的 ELF（run 工具用）：stdin 由调用方给内容，超时 SIGKILL */
export function runProgram(elfPath, args, { cwd, timeoutMs = 5000, input = "", signal = null } = {}) {
    const started = Date.now();
    const tmo = Math.min(MAX_TIMEOUT_MS, Math.max(100, Number(timeoutMs) || 5000));
    return new Promise((resolvePromise) => {
        const child = execFile(
            elfPath,
            (args ?? []).map(String),
            { cwd, timeout: tmo, killSignal: "SIGKILL", maxBuffer: MAX_OUTPUT, encoding: "utf8" },
            (err, stdout, stderr) => {
                const timedOut = Boolean(err && err.killed);
                const signal = err && err.signal ? err.signal : null;
                let code = 0;
                if (err) code = typeof err.code === "number" ? err.code : 1;
                resolvePromise({
                    code,
                    stdout: String(stdout ?? ""),
                    stderr: String(stderr ?? ""),
                    signal,
                    timedOut,
                    durationMs: Date.now() - started,
                });
            },
        );
        if (child.stdin) {
            /* 程序可能不读 stdin 就退出（EPIPE）——忽略，运行结果以退出码为准 */
            child.stdin.on("error", () => { /* ignore */ });
            child.stdin.end(String(input ?? ""));
        }
        attachAbort(child, signal);
    });
}

export function makeTempDir(prefix = "mortise-mcp-") {
    return mkdtempSync(join(tmpdir(), prefix));
}

export function removeDir(dir) {
    try { rmSync(dir, { recursive: true, force: true }); } catch { /* ignore */ }
}

/* 截断过长输出，返回 {text, truncated, bytes} */
export function clip(text, limit = 64 * 1024) {
    const s = String(text ?? "");
    if (s.length <= limit) return { text: s, truncated: false, bytes: s.length };
    return { text: s.slice(0, limit), truncated: true, bytes: s.length };
}

export { BINARY_NAME };
