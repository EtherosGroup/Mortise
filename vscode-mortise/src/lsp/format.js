"use strict";
/* 缩进格式化（textDocument/formatting）：只规范化每行前导空白与行尾空白，
 * 保留空行数量、行内空格与所有 token 文本；字符串/字符/行注释/块注释里的花括号不参与缩进 */

function indentUnit(options = {}) {
    const tabSize = Number.isInteger(options.tabSize) && options.tabSize > 0 ? options.tabSize : 4;
    return options.insertSpaces === false ? "\t" : " ".repeat(tabSize);
}

/* 逐字符扫描，返回该行在块注释/字符串之外贡献的 { opens, closes } 与行尾状态 */
function scanLine(line, state) {
    let opens = 0, closes = 0;
    let i = 0;
    while (i < line.length) {
        const ch = line[i], nx = line[i + 1];
        if (state.blockComment) {
            if (ch === "*" && nx === "/") { state.blockComment = false; i += 2; continue; }
            i++;
            continue;
        }
        if (state.lineComment) break;
        if (ch === "/" && nx === "*") { state.blockComment = true; i += 2; continue; }
        if (ch === "/" && nx === "/") { state.lineComment = true; break; }
        if (ch === '"' || ch === "'") {
            const quote = ch;
            i++;
            while (i < line.length) {
                if (line[i] === "\\") { i += 2; continue; }
                if (line[i] === quote) { i++; break; }
                i++;
            }
            continue;
        }
        if (ch === "{") opens++;
        else if (ch === "}") closes++;
        i++;
    }
    state.lineComment = false;   // 行注释在换行处结束
    return { opens, closes };
}

function formatIndentation(text, options = {}) {
    const unit = indentUnit(options);
    const lines = String(text ?? "").replace(/\r\n?/g, "\n").split("\n");
    if (lines.length && lines[lines.length - 1] === "") lines.pop();   // 末尾换行由输出统一补
    const state = { blockComment: false, lineComment: false };
    const out = [];
    let depth = 0;
    for (const raw of lines) {
        const trimmed = raw.replace(/^[ \t]+/, "").replace(/[ \t]+$/, "");
        if (trimmed === "") {
            out.push("");
            continue;
        }
        let leadingClosers = 0;
        while (leadingClosers < trimmed.length && trimmed[leadingClosers] === "}") leadingClosers++;
        const indentDepth = Math.max(0, depth - leadingClosers);
        out.push(unit.repeat(indentDepth) + trimmed);
        const { opens, closes } = scanLine(raw, state);
        depth = Math.max(0, depth + opens - closes);
    }
    return out.join("\n") + "\n";
}

module.exports = { formatIndentation };
