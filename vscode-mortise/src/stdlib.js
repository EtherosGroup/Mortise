/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 标准库定位（零依赖，不 require vscode）
 *
 * import mortise.io.stdio::*; 需要把 stdlib/mortise 作为 --stdlib 传给编译器
 * LSP 侧也读 stdlib 源码做跨库解析
 *
 * 发现顺序（先命中先用）：
 *   1 configured（mortise.stdlib.path 设置 / --stdlib 显式值）
 *   2 $MORTISE_STDLIB
 *   3 每个工作区根下的 stdlib/mortise
 *   4 编译器上两级：<dir of mortisec>/../../stdlib/mortise（仓库布局 compiler/build/mortisec）
 *   5 从编译器目录逐级向上（最多 6 级）找 stdlib/mortise，覆盖 /opt/mortise/bin、~/mortise/build 这类布局
 *   6 PATH 里其它 mortisec 的同级与上级 stdlib
 *   7 扩展目录的上两级：<extensionPath>/../stdlib/mortise
 *   8 扩展目录内的 stdlib/mortise
 *
 * 标准库分层（lang/ util/ util/concurrent/ io/ text/ time/ security/ data/ net/）
 * 根目录下只有子目录，探测需递归（见 isStdlibDir）
 *
 * 返回 { dir, source, tried }；dir 为 null 时 tried 记录已试过的位置
 */

const path = require("node:path");
const fs = require("node:fs");

const STDLIB_SUFFIX = ["stdlib", "mortise"];
const SETTING_KEY = "mortise.stdlib.path";
// 递归探测深度：标准库根下最深为 util/concurrent/（两层子目录）
// 上限 3：stdlib 下的旧 mortise/lang/ 落在第三层
const STDLIB_MAX_DEPTH = 3;

// 目录（含限深子目录）里有无 .mortise
function hasMortiseSource(dir, depth) {
    let entries;
    try {
        entries = fs.readdirSync(dir, { withFileTypes: true });
    } catch {
        return false;
    }
    for (const ent of entries) {
        // 跳过点文件：编辑器快照不算库源码
        if (ent.name.startsWith(".")) continue;
        if (ent.isFile()) {
            if (ent.name.endsWith(".mortise")) return true;
            continue;
        }
        if (ent.isDirectory() && depth + 1 < STDLIB_MAX_DEPTH && hasMortiseSource(path.join(dir, ent.name), depth + 1)) {
            return true;
        }
    }
    return false;
}

function isStdlibDir(dir) {
    if (!dir || typeof dir !== "string") return false;
    try {
        if (!fs.statSync(dir).isDirectory()) return false;
    } catch {
        return false;
    }
    return hasMortiseSource(dir, 0);
}

function joinSuffix(base) {
    return path.resolve(base, ...STDLIB_SUFFIX);
}

// 归一到 stdlib/mortise：仓库根、stdlib、标准库根都接受
// 旧根 …/mortise/lang 向上归一
function normalizeConfigured(dir) {
    if (!dir || typeof dir !== "string") return null;
    const base = path.resolve(dir);
    // 旧布局 .../mortise/lang → 新根 .../mortise
    if (path.basename(base) === "lang" && path.basename(path.dirname(base)) === "mortise") {
        const parent = path.dirname(base);
        if (isStdlibDir(parent)) return parent;
    }
    // 仓库根：<dir>/stdlib/mortise
    const nested = joinSuffix(base);
    if (isStdlibDir(nested)) return nested;
    // stdlib 层：<dir>/mortise
    const asMortise = path.resolve(base, "mortise");
    if (isStdlibDir(asMortise)) return asMortise;
    // 已是标准库根
    if (isStdlibDir(base)) return base;
    return null;
}

// 标准库探测
// opts：configured（设置项 / --stdlib）、env（MORTISE_STDLIB，默认读 process.env）、
//       workspaceRoots、compilerPath、extensionPath
// 返回 { dir, source, tried }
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
        // 覆盖非标准布局：/opt/mortise/bin、~/x/build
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
        // PATH 里其它 mortisec：同级与上两级 stdlib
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

// 一行提示文案（输出通道 / tooltip 用）
function describeStdlib(result) {
    if (result?.dir) return `标准库：${result.dir}（来自 ${result.source}）`;
    const tried = (result?.tried ?? []).join("、");
    return `未找到标准库：设置 ${SETTING_KEY}、环境变量 MORTISE_STDLIB，或把 mortisec 放在 mortise 仓库的 compiler/build 下` +
        (tried ? `（已尝试：${tried}）` : "");
}

// 参数里已有 --stdlib
function hasStdlibArg(args) {
    return (Array.isArray(args) ? args : []).some((a) => a === "--stdlib" || String(a).startsWith("--stdlib="));
}

module.exports = { detectStdlib, describeStdlib, hasStdlibArg, isStdlibDir, SETTING_KEY, STDLIB_SUFFIX };
