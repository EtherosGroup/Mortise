"use strict";
/* 缩进 + 行内空白的规范化（textDocument/formatting）：
 * - 每行前导空白按花括号深度重排（字符串/字符/注释里的花括号不参与）；
 * - 行内：连续空白压成一个；去掉 `(`/`[` 后与 `)`/`]` 前、`,`/`;` 前、`.`/`::` 两侧的空白；
 *   `,` 后保留一个空格；`{` 前保留一个空格；控制关键字（if/while/for/switch/catch/foreach）
 *   与 `(` 之间保留一个空格；标识符与 `(` 之间不留空格；
 * - 字符串、字符、行注释与块注释的内容原样保留；空行数量保留；
 * - **不重排换行**（不合并长表达式、不调整 `case` 对齐） */

function indentUnit(options = {}) {
    const tabSize = Number.isInteger(options.tabSize) && options.tabSize > 0 ? options.tabSize : 4;
    return options.insertSpaces === false ? "\t" : " ".repeat(tabSize);
}

const CONTROL_KEYWORDS = new Set(["if", "while", "for", "switch", "catch", "foreach"]);
const IDENT_RE = /[A-Za-z0-9_$]/;

function isIdentChar(ch) { return ch !== undefined && IDENT_RE.test(ch); }

/* 处理一行：返回 { text: 规范化后的行（不含行首缩进）, opens, closes }；state 跨行保存块注释状态 */
function formatLine(line, state) {
    let out = "";
    let pendingSpace = false;
    let lastCh = "";
    let word = "";
    let opens = 0, closes = 0;
    let i = 0;

    const push = (s) => { out += s; lastCh = s.length ? s[s.length - 1] : lastCh; };
    const trimSpace = () => { while (out.endsWith(" ")) out = out.slice(0, -1); };
    const flushSpace = () => {
        if (pendingSpace) {
            if (out && !out.endsWith(" ")) out += " ";
            pendingSpace = false;
        }
    };
    const emitLiteral = (text) => {
        flushSpace();
        out += text;
        lastCh = text.length ? text[text.length - 1] : lastCh;
        word = "";
    };

    while (i < line.length) {
        const ch = line[i], nx = line[i + 1];
        if (state.blockComment) {
            if (ch === "*" && nx === "/") {
                out += "*/";
                state.blockComment = false;
                lastCh = "/";
                i += 2;
            } else {
                out += ch;
                lastCh = ch;
                i++;
            }
            continue;
        }
        if (ch === "/" && nx === "*") {
            emitLiteral("/*");
            state.blockComment = true;
            i += 2;
            continue;
        }
        if (ch === "/" && nx === "/") {
            emitLiteral(line.slice(i).replace(/\s+$/, ""));
            i = line.length;
            continue;
        }
        if (ch === '"' || ch === "'") {
            const quote = ch;
            let j = i + 1;
            while (j < line.length) {
                if (line[j] === "\\") { j += 2; continue; }
                if (line[j] === quote) { j++; break; }
                j++;
            }
            emitLiteral(line.slice(i, j));
            i = j;
            continue;
        }
        if (/\s/.test(ch)) { pendingSpace = true; i++; continue; }

        if (ch === "(") {
            trimSpace();
            if (CONTROL_KEYWORDS.has(word)) {
                if (out && !out.endsWith(" ")) out += " ";
            } else {
                trimSpace();
            }
            out += "(";
            lastCh = "(";
            word = "";
            pendingSpace = false;
            i++;
            continue;
        }
        if (ch === "[" || ch === ".") {
            trimSpace();
            push(ch);
            word = "";
            pendingSpace = false;
            i++;
            continue;
        }
        if (ch === ":") {           /* `::` 与类型注解：两侧不留空白 */
            trimSpace();
            push(ch);
            word = "";
            pendingSpace = false;
            i++;
            continue;
        }
        if (ch === ")" || ch === "]" || ch === "}") {
            trimSpace();
            push(ch);
            if (ch === "}") closes++;
            word = "";
            pendingSpace = false;
            i++;
            continue;
        }
        if (ch === ",") {
            trimSpace();
            push(",");
            pendingSpace = true;
            word = "";
            i++;
            continue;
        }
        if (ch === ";") {
            trimSpace();
            push(";");
            pendingSpace = true;      /* `for (;;)` 里保留一个空格 */
            word = "";
            i++;
            continue;
        }
        if (ch === "{") {
            flushSpace();
            if (out && !out.endsWith(" ") && !out.endsWith("(")) out += " ";
            push("{");
            opens++;
            word = "";
            pendingSpace = false;
            i++;
            continue;
        }

        if (pendingSpace) {
            if (out && !out.endsWith(" ") && !out.endsWith("(") && !out.endsWith("[")) out += " ";
            pendingSpace = false;
        }
        if (lastCh === "}" && isIdentChar(ch)) out += " ";   /* `} else` */
        out += ch;
        lastCh = ch;
        if (isIdentChar(ch)) word += ch;
        else word = "";
        i++;
    }
    out = out.replace(/\s+$/, "");
    return { text: out, opens, closes };
}

function formatIndentation(text, options = {}) {
    const unit = indentUnit(options);
    const lines = String(text ?? "").replace(/\r\n?/g, "\n").split("\n");
    if (lines.length && lines[lines.length - 1] === "") lines.pop();
    const state = { blockComment: false };
    const out = [];
    let depth = 0;
    for (const raw of lines) {
        const trimmed = raw.replace(/^[ \t]+/, "");
        if (trimmed === "") { out.push(""); continue; }
        let leadingClosers = 0;
        while (leadingClosers < trimmed.length && trimmed[leadingClosers] === "}") leadingClosers++;
        const indentDepth = Math.max(0, depth - leadingClosers);
        const { text: body, opens, closes } = formatLine(trimmed, state);
        out.push(body === "" ? "" : unit.repeat(indentDepth) + body);
        depth = Math.max(0, depth + opens - closes);
    }
    return out.join("\n") + "\n";
}

module.exports = { formatIndentation };
