/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 行内提示的纯逻辑（LSP 服务端与 VS Code 扩展共用）
 *
 * parameterHints(text, functions)：调用点每个实参前插入「形参名:」
 *  - functions: [{ name, params: ["x", "y"] }]，按名字匹配
 *  - 字符串与注释先由 lint.blankOutLiterals 抹掉
 *  - 实参文本与形参名相同或实参个数不匹配时不提示
 *  - 只处理单行调用
 */

"use strict";

const { blankOutLiterals } = require("./lint");

const isIdentChar = (c) => /[A-Za-z0-9_]/.test(c);

// 偏移 → 0-based 行/列
function offsetToPosition(text, offset) {
    let line = 0;
    let last = 0;
    for (let i = 0; i < offset && i < text.length; i++) {
        if (text[i] === "\n") { line++; last = i + 1; }
    }
    return { line, character: offset - last };
}

// 匹配的 ')' 下标；不跨行，找不到返回 -1
function matchingParen(blanked, open) {
    let depth = 0;
    for (let i = open; i < blanked.length; i++) {
        const c = blanked[i];
        if (c === "\n") return -1;
        if (c === "(") depth++;
        else if (c === ")") {
            depth--;
            if (depth === 0) return i;
        }
    }
    return -1;
}

// 实参起始偏移（顶层逗号分隔）
function argStarts(blanked, open, close) {
    const starts = [];
    let depth = 0;
    let start = -1;
    for (let i = open + 1; i < close; i++) {
        const c = blanked[i];
        if (c === "," || c === ")" || c === "]") {
            if (depth === 0 && c === ",") {
                starts.push(start);
                start = -1;
                continue;
            }
        }
        if (c === "(" || c === "[" || c === "{") depth++;
        else if (c === ")" || c === "]" || c === "}") depth--;
        if (start < 0 && !/\s/.test(c)) start = i;
    }
    if (start >= 0) starts.push(start);
    return starts;
}

function parameterHints(text, functions) {
    const src = String(text ?? "");
    if (!src) return [];
    const byName = new Map();
    for (const fn of functions ?? []) {
        if (!fn || !fn.name || !Array.isArray(fn.params) || fn.params.length === 0) continue;
        if (!byName.has(fn.name)) byName.set(fn.name, fn.params);
    }
    if (byName.size === 0) return [];
    const blanked = blankOutLiterals(src);
    const hints = [];
    for (const [name, params] of byName) {
        let from = 0;
        for (;;) {
            const at = blanked.indexOf(name, from);
            if (at < 0) break;
            from = at + name.length;
            // 完整标识符 + 紧跟 '('
            if (at > 0 && isIdentChar(blanked[at - 1])) continue;
            if (at + name.length < blanked.length && isIdentChar(blanked[at + name.length])) continue;
            let k = at + name.length;
            while (k < blanked.length && (blanked[k] === " " || blanked[k] === "\t")) k++;
            if (blanked[k] !== "(") continue;
            // 定义处形参带类型，与调用靠「实参个数 = 形参个数」区分
            // 语句开头（(前为 ; { } 或换行）按定义排除
            let b = at - 1;
            while (b >= 0 && /\s/.test(blanked[b])) b--;
            if (b < 0 || ";{}".includes(blanked[b]) || blanked[b] === "\n") continue;
            const close = matchingParen(blanked, k);
            if (close < 0) continue;
            const starts = argStarts(blanked, k, close);
            if (starts.length !== params.length) continue;
            // 括号里是「类型 名字」时按定义处理
            let looksLikeParams = false;
            for (let i = 0; i < starts.length && !looksLikeParams; i++) {
                let end = starts[i];
                while (end < close && blanked[end] !== ",") end++;
                const seg = blanked.slice(starts[i], end).trim();
                if (/^[A-Za-z_][A-Za-z0-9_]*(?:<[^>]*>)?(?:\[\])?[*&]?\s+[A-Za-z_][A-Za-z0-9_]*$/.test(seg))
                    looksLikeParams = true;
            }
            if (looksLikeParams) continue;
            for (let i = 0; i < starts.length; i++) {
                const start = starts[i];
                // 实参文本
                let end = start;
                while (end < close && blanked[end] !== ",") end++;
                const argText = blanked.slice(start, end).trim();
                if (!argText || argText === params[i]) continue;
                hints.push({
                    ...offsetToPosition(src, start),
                    label: `${params[i]}:`,
                    kind: 2,
                    paddingLeft: false,
                    paddingRight: true,
                });
            }
        }
    }
    return hints;
}

module.exports = { parameterHints };
