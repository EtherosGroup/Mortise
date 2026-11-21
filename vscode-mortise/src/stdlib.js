/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 标准库定位（零依赖纯函数，不 require vscode）
 *
 * 问题：`import mortise.lang.io::*;` 需要把 `stdlib/mortise/lang` 作为 `--stdlib` 传给编译器；
 * LSP 侧也要读 stdlib 源码做跨库解析。此前三处各写一套猜测逻辑（扩展完全不传 `--stdlib`、
 * LSP 只从编译器路径往上两级猜、MCP 只看工作区根），于是「编译器不在 mortise 仓库里」的机器上
 * 全部失效
 *
 * 本模块统一发现顺序（先命中先用）：
 *   1 `configured`（`mortise.stdlib.path` 设置 / `--stdlib` 显式值）
 *   2 `$MORTISE_STDLIB`
 *   3 每个工作区根下的 `stdlib/mortise/lang`
 *   4 编译器上两级：`<dir of mortisec>/../../stdlib/mortise/lang`（仓库布局 `compiler/build/mortisec`）
 *   5 **从编译器目录逐级向上**（最多 6 级）找 `stdlib/mortise/lang`——覆盖
 *     `/opt/mortise/bin/mortisec`、`~/mortise/build/mortisec` 这类非标准布局
 *   6 **PATH 里其它 mortisec** 的同级/上级 `stdlib`（用户装了多份或符号链接时）
 *   7 扩展目录的上两级：`<extensionPath>/../stdlib/mortise/lang`（扩展在仓库内时即仓库根）
 *   8 扩展目录内的 `stdlib/mortise/lang`（将来若把标准库打进 VSIX）
 *
 * 返回 `{ dir, source }`；`dir` 为 null 时 `source` 说明已经试过哪些位置，便于在输出通道提示
 */

const path = require("node:path");
const fs = require("node:fs");

const STDLIB_SUFFIX = ["stdlib", "mortise", "lang"];
const SETTING_KEY = "mortise.stdlib.path";

function isStdlibDir(dir) {
    if (!dir || typeof dir !== "string") return false;
    try {
        if (!fs.statSync(dir).isDirectory()) return false;
    } catch {
        return false;
    }
    /* 至少要有一个 .mortise 文件，避免把空目录当成标准库 */
    try {
        return fs.readdirSync(dir).some((f) => f.endsWith(".mortise"));
    } catch {
        return false;
    }
}

function joinSuffix(base) {
    return path.resolve(base, ...STDLIB_SUFFIX);
}

/* 也接受用户直接给到 `stdlib` 或 `mortise` 层级的路径（容错） */
function normalizeConfigured(dir) {
    if (!dir || typeof dir !== "string") return null;
    if (isStdlibDir(dir)) return path.resolve(dir);
    const asLang = joinSuffix(dir);
    if (isStdlibDir(asLang)) return asLang;
    const asMortise = path.resolve(dir, "mortise", "lang");
    if (isStdlibDir(asMortise)) return asMortise;
    /* 给到 `stdlib/mortise` 这一层 */
    const asLangUnderMortise = path.resolve(dir, "lang");
    if (isStdlibDir(asLangUnderMortise)) return asLangUnderMortise;
    return null;
}

/**
 * @param {object} opts
 * @param {string} [opts.configured]      显式配置（设置项 / --stdlib）
 * @param {string} [opts.env]             环境变量 MORTISE_STDLIB（默认读 process.env）
 * @param {string[]} [opts.workspaceRoots] 工作区根（可多个）
 * @param {string} [opts.compilerPath]    mortisec 路径
 * @param {string} [opts.extensionPath]   VS Code 扩展目录
 * @returns {{dir: string|null, source: string, tried: string[]}}
 */
function detectStdlib(opts = {}) {
    const tried = [];
    const { configured = "", workspaceRoots = [], compilerPath = "", extensionPath = "" } = opts;
    const env = opts.env === undefined ? process.env.MORTISE_STDLIB : opts.env;

    const attempts = [];
    if (configured) attempts.push(["设置 " + SETTING_KEY, () => normalizeConfigured(configured)]);
    if (env) attempts.push(["环境变量 MORTISE_STDLIB", () => normalizeConfigured(env)]);
    for (const root of Array.isArray(workspaceRoots) ? workspaceRoots : []) {
        if (!root) continue;
        attempts.push([`工作区根 ${root}`, () => {
            const dir = joinSuffix(root);
            return isStdlibDir(dir) ? dir : null;
        }]);
    }
    if (compilerPath) {
        attempts.push(["编译器路径上两级", () => {
            const dir = joinSuffix(path.resolve(path.dirname(compilerPath), "..", ".."));
            return isStdlibDir(dir) ? dir : null;
        }]);
    }
    if (compilerPath) {
        /* 从编译器目录逐级向上（覆盖非标准布局，如 /opt/mortise/bin、~/x/build） */
        attempts.push(["编译器目录向上查找", () => {
            let dir = path.resolve(path.dirname(compilerPath));
            for (let i = 0; i < 6; i++) {
                const candidate = joinSuffix(dir);
                if (isStdlibDir(candidate)) return candidate;
                const parent = path.dirname(dir);
                if (parent === dir) break;
                dir = parent;
            }
            return null;
        }]);
        /* PATH 里其它 mortisec：同级与上两级的 stdlib（多份安装 / 符号链接场景） */
        attempts.push(["PATH 中 mortisec 旁", () => {
            const dirs = String(process.env.PATH ?? "").split(path.delimiter).filter(Boolean);
            for (const d of dirs) {
                for (const bin of ["mortisec", "mortise"]) {
                    const candidateBin = path.join(d, bin);
                    let realBin = candidateBin;
                    try { realBin = fs.realpathSync(candidateBin); } catch { continue; }
                    for (const base of [path.dirname(realBin), path.dirname(path.dirname(realBin))]) {
                        const candidate = joinSuffix(base);
                        if (isStdlibDir(candidate)) return candidate;
                    }
                }
            }
            return null;
        }]);
    }
    if (extensionPath) {
        attempts.push(["扩展目录上两级", () => {
            const dir = joinSuffix(path.resolve(extensionPath, ".."));
            return isStdlibDir(dir) ? dir : null;
        }]);
        attempts.push(["扩展目录内", () => {
            const dir = joinSuffix(extensionPath);
            return isStdlibDir(dir) ? dir : null;
        }]);
    }

    for (const [label, run] of attempts) {
        let dir = null;
        try { dir = run(); } catch { dir = null; }
        if (dir) return { dir, source: label, tried };
        tried.push(label);
    }
    return { dir: null, source: "", tried };
}

/* 一行提示文案（输出通道 / tooltip 用） */
function describeStdlib(result) {
    if (result?.dir) return `标准库：${result.dir}（来自 ${result.source}）`;
    const tried = (result?.tried ?? []).join("、");
    return `未找到标准库：请设置 ${SETTING_KEY}（或设环境变量 MORTISE_STDLIB，或把 mortisec 放在 mortise 仓库的 compiler/build 下）` +
        (tried ? `。已尝试：${tried}` : "");
}

/* 用户是否已在参数里显式给了 --stdlib（避免重复追加） */
function hasStdlibArg(args) {
    return (Array.isArray(args) ? args : []).some((a) => a === "--stdlib" || String(a).startsWith("--stdlib="));
}

module.exports = { detectStdlib, describeStdlib, hasStdlibArg, isStdlibDir, SETTING_KEY, STDLIB_SUFFIX };
