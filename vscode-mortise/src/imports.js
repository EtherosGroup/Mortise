/* SPDX-License-Identifier: Apache-2.0 */
/*
 * import 路径补全数据与纯函数
 *
 * 标准库命名空间表硬编码（扩展发布时仓库不在旁边）
 * tools/check-extension.mjs 核对这张表与 stdlib/mortise 下全部 .mortise 的
 * package + library namespace 声明
 */

"use strict";

// 与 stdlib/mortise 下全部 .mortise 的 package + library namespace 对应
// 标准库按 Java 风格分层（util/concurrent/executor.mortise → mortise.util.concurrent.executor）
const STDLIB_NAMESPACES = [
    "mortise.data.csv",
    "mortise.data.ini",
    "mortise.data.json",
    "mortise.data.jsonpath",
    "mortise.data.jsontree",
    "mortise.data.jsonwriter",
    "mortise.io.fs",
    "mortise.io.path",
    "mortise.io.stdio",
    "mortise.lang.arrays",
    "mortise.lang.bits",
    "mortise.lang.buffer",
    "mortise.lang.math",
    "mortise.lang.std",
    "mortise.lang.system",
    "mortise.math.complex",
    "mortise.math.fraction",
    "mortise.math.matrix",
    "mortise.math.statistics",
    "mortise.math.vector",
    "mortise.net.socket",
    "mortise.security.hash",
    "mortise.security.hmac",
    "mortise.text.casing",
    "mortise.text.codec",
    "mortise.text.fmt",
    "mortise.text.html",
    "mortise.text.regex",
    "mortise.text.strings",
    "mortise.text.template",
    "mortise.text.utf8",
    "mortise.time.calendar",
    "mortise.time.duration",
    "mortise.time.format",
    "mortise.time.instant",
    "mortise.util.bitbuffer",
    "mortise.util.bitset",
    "mortise.util.bytering",
    "mortise.util.collection",
    "mortise.util.concurrent.executor",
    "mortise.util.concurrent.thread",
    "mortise.util.deque",
    "mortise.util.hashmap",
    "mortise.util.hashset",
    "mortise.util.heap",
    "mortise.util.iterable",
    "mortise.util.list",
    "mortise.util.logging",
    "mortise.util.map",
    "mortise.util.queue",
    "mortise.util.random",
    "mortise.util.set",
    "mortise.util.sort",
    "mortise.util.stack",
    "mortise.util.strmap",
    "mortise.util.uuid",
];

// import 前缀（未到 ::）；非 import 语境返回 null
function importPathPrefix(lineText) {
    const text = String(lineText ?? "");
    const m = /^\s*import\s+([A-Za-z0-9_.]*)$/.exec(text);
    return m ? m[1] : null;
}

// 按前缀过滤命名空间路径，去重排序
function filterNamespaces(candidates, prefix) {
    const p = String(prefix ?? "");
    const seen = new Set();
    const out = [];
    for (const ns of candidates ?? []) {
        if (typeof ns !== "string" || !ns) continue;
        if (p && !ns.startsWith(p)) continue;
        // 已写完整路径后不重复提示
        if (seen.has(ns)) continue;
        seen.add(ns);
        out.push(ns);
    }
    out.sort();
    return out;
}

module.exports = { STDLIB_NAMESPACES, importPathPrefix, filterNamespaces };
