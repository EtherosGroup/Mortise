/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 行内提示的纯逻辑（供 LSP 服务端与 VS Code 扩展共用；可直接单测）
 *
 * `parameterHints(text, functions)`：在**调用点**每个实参前插入「形参名:」提示
 *  - functions: [{ name, params: ["x", "y"] }]（顶层函数 / 方法都行，按名字匹配）
 *  - 字符串与注释先由 lint.blankOutLiterals 抹掉，避免把字面量里的 `f(` 当调用
 *  - 实参文本与形参名相同（`f(x)` 的 `x`）或实参个数不匹配时不提示（减少噪声）
 *  - 只处理单行调用（跨行调用不提示），保证位置计算简单可靠
 */

"use strict";

const { blankOutLiterals } = require("./lint");

const isIdentChar = (c) => /[A-Za-z0-9_]/.test(c);

/* 偏移 → 0-based 行/列 */
function offsetToPosition(text, offset) {
    let line = 0;
    let last = 0;
    for (let i = 0; i < offset && i < text.length; i++) {
        if (text[i] === "\n") { line++; last = i + 1; }
    }
    return { line, character: offset - last };
}

/* 从 open（指向 '('）找匹配的 ')' 下标；不跨行，找不到返回 -1 */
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

/* 拆分实参的起始偏移（顶层逗号分隔）；空实参列表返回 [] */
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
            /* 完整标识符 + 后面紧跟可空白的 '(' */
            if (at > 0 && isIdentChar(blanked[at - 1])) continue;
            if (at + name.length < blanked.length && isIdentChar(blanked[at + name.length])) continue;
            let k = at + name.length;
            while (k < blanked.length && (blanked[k] === " " || blanked[k] === "\t")) k++;
            if (blanked[k] !== "(") continue;
            /* 排除方法定义（`s32 name(`）与关键字位置：名字前一个非空白字符是类型/字母时仍可能是
             * 方法调用（`recv.name(`）—— 定义处前面是类型名，同样会被扫到；用「调用 vs 定义」
             * 的简单判据：定义处 `(` 后到 `)` 之间是形参（含类型），无法与实参区分 ⇒ 依赖
             * 「实参个数与形参个数相同」过滤，定义处参数个数相同也会误提示
             * 这里再排除一种高噪声情况：`(` 前一个非空白字符是 `;`/`{`/`}`/换行（语句开头）= 定义 */
            let b = at - 1;
            while (b >= 0 && /\s/.test(blanked[b])) b--;
            if (b < 0 || ";{}".includes(blanked[b]) || blanked[b] === "\n") continue;
            const close = matchingParen(blanked, k);
            if (close < 0) continue;
            const starts = argStarts(blanked, k, close);
            if (starts.length !== params.length) continue;
            /* 定义处（`s32 twice(s32 x)`）的括号里是「类型 名字」：与调用区分开；给形参自己加提示 */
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
                /* 实参文本（去首尾空白） */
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
