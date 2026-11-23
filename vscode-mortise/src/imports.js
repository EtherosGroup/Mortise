/* SPDX-License-Identifier: Apache-2.0 */
/*
 * import 路径补全数据与纯函数（供 extension.js 与 tools/check-extension.mjs 共用）
 *
 * 标准库命名空间表**硬编码**（扩展发布时仓库不一定在旁边）：`mortise.lang.<name>`
 * tools/check-extension.mjs 会在仓库内核对这张表与 `stdlib/mortise/lang/*.mortise` 的
 * `library namespace` 声明一致（新增库忘记登记会失败）
 */

"use strict";

/* 与 `stdlib/mortise/lang` 下的全部 `.mortise` 的 `package` + `library namespace` 一一对应
 * 标准库可以分层（如 `lang/util/iterable.mortise` → `mortise.lang.util.iterable`），
 * 因此条目允许**多个点分段** */
const STDLIB_NAMESPACES = [
    "mortise.lang.bits",
    "mortise.lang.buffer",
    "mortise.lang.codec",
    "mortise.lang.csv",
    "mortise.lang.deque",
    "mortise.lang.fmt",
    "mortise.lang.fs",
    "mortise.lang.hash",
    "mortise.lang.hashmap",
    "mortise.lang.hashset",
    "mortise.lang.io",
    "mortise.lang.json",
    "mortise.lang.util.list",
    "mortise.lang.log",
    "mortise.lang.map",
    "mortise.lang.math",
    "mortise.lang.os",
    "mortise.lang.queue",
    "mortise.lang.path",
    "mortise.lang.random",
    "mortise.lang.set",
    "mortise.lang.sort",
    "mortise.lang.stack",
    "mortise.lang.std",
    "mortise.lang.strings",
    "mortise.lang.time",
    "mortise.lang.util.collection",
    "mortise.lang.util.iterable",
    "mortise.lang.util.executor",
    "mortise.lang.utf8",
];

/* 光标前的行文本若是 `import <部分路径>`（还没到 `::`），返回该部分路径； null */
function importPathPrefix(lineText) {
    const text = String(lineText ?? "");
    const m = /^\s*import\s+([A-Za-z0-9_.]*)$/.exec(text);
    return m ? m[1] : null;
}

/* 按前缀过滤候选命名空间路径，返回去重排序后的列表 */
function filterNamespaces(candidates, prefix) {
    const p = String(prefix ?? "");
    const seen = new Set();
    const out = [];
    for (const ns of candidates ?? []) {
        if (typeof ns !== "string" || !ns) continue;
        if (p && !ns.startsWith(p)) continue;
        /* 已写完整路径后不再重复提示同一项（继续写 `::` 属于成员补全） */
        if (seen.has(ns)) continue;
        seen.add(ns);
        out.push(ns);
    }
    out.sort();
    return out;
}

module.exports = { STDLIB_NAMESPACES, importPathPrefix, filterNamespaces };
