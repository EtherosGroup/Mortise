/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 简单语法规则诊断（纯函数，便于 tools/check-extension.mjs 直接单测）
 *
 * 规则一：跳转语句（return / break / continue / throw）之后**同一块内**还有语句 → 不可达
 *   保守判定：跳转是该行第一个标记、同行有 `;`、下一非空行与它同层且不以 `}` 开头，
 *   且上一非空行不是「没有花括号的控制头」（`if (c)` 换行接 `return` 是合法写法）
 * 规则二：花括号 / 圆括号计数不平衡
 */

const JUMP = /^\s*(return|break|continue|throw)\b/;
const CONTROL_HEADER = /\b(if|else|while|for|foreach|switch)\b[^;{}]*$/;

/* 注释与字符串/字符内容替换为空格，长度与原文一致（位置对齐） */
function blankOutLiterals(text) {
    const out = text.split("");
    let i = 0;
    const n = text.length;
    const blank = (from, to) => { for (let k = from; k < to; k++) if (out[k] !== "\n") out[k] = " "; };
    while (i < n) {
        const c = text[i];
        if (c === "/" && text[i + 1] === "/") {
            let j = i; while (j < n && text[j] !== "\n") j++;
            blank(i, j); i = j; continue;
        }
        if (c === "/" && text[i + 1] === "*") {
            let j = i + 2; while (j < n && !(text[j] === "*" && text[j + 1] === "/")) j++;
            j = Math.min(j + 2, n); blank(i, j); i = j; continue;
        }
        if (c === "\"" || c === "'") {
            let j = i + 1;
            while (j < n && text[j] !== c) { if (text[j] === "\\") j++; j++; }
            j = Math.min(j + 1, n); blank(i + 1, j - 1); i = j; continue;
        }
        i++;
    }
    return out.join("");
}

function lineColOf(text, index) {
    let line = 1, last = -1;
    for (let i = 0; i < index; i++) if (text[i] === "\n") { line++; last = i; }
    return { line, col: index - last };
}

function lintText(text) {
    const code = blankOutLiterals(text);
    const lines = code.split("\n");
    const rawLines = text.split("\n");
    const diags = [];

    /* 行首花括号深度 */
    const entryDepth = [];
    let depth = 0;
    for (const line of lines) {
        entryDepth.push(depth);
        for (const ch of line) {
            if (ch === "{") depth++;
            else if (ch === "}") depth--;
        }
    }

    const isBlank = (i) => lines[i].trim() === "";
    for (let i = 0; i < lines.length; i++) {
        const m = JUMP.exec(lines[i]);
        if (!m) continue;
        if (!lines[i].includes(";")) continue;                 /* 值换行的写法不判 */
        let prev = i - 1;
        while (prev >= 0 && isBlank(prev)) prev--;
        if (prev >= 0 && CONTROL_HEADER.test(lines[prev])) continue;   /* 无花括号控制头 */
        let next = i + 1;
        while (next < lines.length && isBlank(next)) next++;
        if (next >= lines.length) continue;
        if (entryDepth[next] !== entryDepth[i]) continue;      /* 不在一层，另有归属 */
        if (lines[next].trimStart().startsWith("}")) continue; /* 块结束，跳转是最后一句 */
        if (/^(case|default)\b/.test(lines[next].trimStart())) continue;
        const at = { line: next + 1, col: rawLines[next].length - rawLines[next].trimStart().length + 1 };
        diags.push({
            code: "unreachable-after-jump",
            severity: "warning",
            message: `\`${m[1]}\` 之后的语句不会执行`,
            ...at,
        });
    }

    /* 括号平衡 */
    for (const [open, close, name] of [["{", "}", "花括号"], ["(", ")", "圆括号"]]) {
        let n = 0, firstClose = -1;
        for (let i = 0; i < code.length; i++) {
            if (code[i] === open) n++;
            else if (code[i] === close) { n--; if (n < 0 && firstClose < 0) firstClose = i; }
        }
        if (firstClose >= 0) {
            diags.push({ code: "unbalanced-brackets", severity: "error", message: `${name} 提前闭合`, ...lineColOf(code, firstClose) });
        } else if (n > 0) {
            diags.push({ code: "unbalanced-brackets", severity: "error", message: `${name} 未闭合（缺 ${n} 个 \`${close}\`）`, line: lines.length, col: rawLines[lines.length - 1].length + 1 });
        }
    }
    return diags;
}

module.exports = { lintText, blankOutLiterals };
