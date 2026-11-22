/* SPDX-License-Identifier: Apache-2.0 */
"use strict";
/* 缩进 + 行内空白的规范化（textDocument/formatting）：
 * - 每行前导空白按花括号深度重排（字符串/字符/注释里的花括号不参与）；
 * - 行内：连续空白压成一个；去掉 `(`/`[` 后与 `)`/`]` 前、`,`/`;` 前、`.`/`::` 两侧的空白；
 *   `,` 后保留一个空格；`{` 前保留一个空格；控制关键字（if/while/for/switch/catch/foreach）
 *   与 `(` 之间保留一个空格；标识符与 `(` 之间不留空格；
 * - 字符串、字符、行注释与块注释的内容原样保留；空行数量保留；
 * - **不重排换行**（不合并长表达式）；
 * - 可选 `alignCaseValues`（默认关）：同一 `switch` 内的 `case` 值列右对齐，
 *   如 `case   1:` / `case  10:`（列宽按该 `switch` 内最长的值计算；`default:` 不参与） */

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
            /* `new T[]{...}`：数组字面量的 `{` 紧跟 `[]`，不加空格 */
            const isArrayLit = out.endsWith("[]");
            if (!isArrayLit && out && !out.endsWith(" ") && !out.endsWith("(")) out += " ";
            push("{");
            opens++;
            word = "";
            pendingSpace = false;
            i++;
            continue;
        }

        if (pendingSpace) {
            /* `,,`（升序填充糖）之后不加空格：保持 `{1,,9}` 原样 */
            const afterFill = out.endsWith(",,");
            if (!afterFill && out && !out.endsWith(" ") && !out.endsWith("(") && !out.endsWith("[")) out += " ";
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

/* 把字符串/字符/注释替换成空格（保留长度），用于在“规范空格后”的行上找语句边界 */
function maskLine(line) {
    const out = line.split("");
    let i = 0;
    while (i < line.length) {
        const ch = line[i], nx = line[i + 1];
        if (ch === "/" && nx === "/") {
            for (let k = i; k < line.length; k++) out[k] = " ";
            break;
        }
        if (ch === "/" && nx === "*") {
            let j = i + 2;
            while (j < line.length && !(line[j] === "*" && line[j + 1] === "/")) j++;
            const end = Math.min(line.length, j + 2);
            for (let k = i; k < end; k++) out[k] = " ";
            i = end;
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
            for (let k = i; k < j; k++) out[k] = " ";
            i = j;
            continue;
        }
        i++;
    }
    return out.join("");
}

/* 找出**数组字面量**的花括号位置：`new T[]{...}` 里的 `{}`
 *
 * 词法上 `{` 有两种含义——代码块 与 数组字面量。格式化器此前一律按代码块处理，于是
 * `s32[] a = new s32[]{1, 2, 3};` 会被拆成多行并在 `}` 后插分号，产出**语法错误**的代码
 * 判据：`{` 前面（跳过空白）紧邻一个**空方括号对** `[]`，即 `new T[]{` 形态
 * 返回 masked 里属于数组字面量的 `{`/`}` 下标集合（按配对栈匹配） */
function arrayLitBraces(masked) {
    const marks = new Set();
    const stack = [];
    for (let i = 0; i < masked.length; i++) {
        if (masked[i] === "{") {
            let p = i - 1;
            while (p >= 0 && masked[p] === " ") p--;
            if (p >= 1 && masked[p] === "]" && masked[p - 1] === "[") stack.push(i);
        } else if (masked[i] === "}") {
            if (stack.length) { marks.add(stack.pop()); marks.add(i); }
        }
    }
    return marks;
}

/* 把一行按语句边界拆开（仅当一行里有多个语句/块时）：
 * - `;`（不在括号内）后仍有内容 → 断行
 * - `{` 后仍有内容（且不是空块 `{}`）→ 断行
 * - `}` 前有内容 / `}` 后接非 else/catch/finally 的内容 → 断行 */
function splitStatements(normalized) {
    const masked = maskLine(normalized);
    const litBraces = arrayLitBraces(masked);
    const cuts = new Set();
    const hasContentAfter = (from) => {
        for (let i = from; i < masked.length; i++) if (masked[i] !== " ") return true;
        return false;
    };
    const nextNonSpace = (from) => {
        for (let i = from; i < masked.length; i++) if (masked[i] !== " ") return i;
        return -1;
    };
    let paren = 0, bracket = 0;
    /* `case X:` / `default:` 后还有内容 → 断行（case 体一行一条语句更易读） */
    if (/^(case\b|default\s*:)/.test(normalized.trim())) {
        for (let i = 0; i < masked.length; i++) {
            if (masked[i] === ":" && hasContentAfter(i + 1)) {
                const n = nextNonSpace(i + 1);
                if (n >= 0) cuts.add(n);
                break;
            }
        }
    }
    for (let i = 0; i < masked.length; i++) {
        const ch = masked[i];
        if (ch === "(") paren++;
        else if (ch === ")") paren--;
        else if (ch === "[") bracket++;
        else if (ch === "]") bracket--;
        else if (ch === "{") {
            if (litBraces.has(i)) continue;          /* 数组字面量：不是块，不在此断行 */
            const n = nextNonSpace(i + 1);
            if (n >= 0 && masked[n] !== "}") cuts.add(n);
        } else if (ch === ";") {
            if (paren <= 0 && bracket <= 0 && hasContentAfter(i + 1)) {
                const n = nextNonSpace(i + 1);
                if (n >= 0) cuts.add(n);
            }
        } else if (ch === "}") {
            if (litBraces.has(i)) continue;          /* 数组字面量的收尾花括号：不拆行 */
            /* 前面同一行已有内容 → 断在 `}` 之前 */
            let prev = -1;
            for (let k = i - 1; k >= 0; k--) if (masked[k] !== " ") { prev = k; break; }
            if (prev >= 0) {
                let segStart = 0;
                for (const c of [...cuts].sort((a, b) => a - b)) { if (c <= i) segStart = c; }
                if (prev >= segStart) cuts.add(i);
            }
            const n = nextNonSpace(i + 1);
            if (n >= 0) {
                const rest = masked.slice(n, n + 8).trimStart();
                if (!/^(else|catch|finally)\b/.test(rest)) cuts.add(n);
            }
        }
    }
    if (!cuts.size) return [normalized];
    const segments = [];
    let start = 0;
    for (const c of [...cuts].sort((a, b) => a - b)) {
        if (c > start) segments.push(normalized.slice(start, c).trim());
        start = c;
    }
    segments.push(normalized.slice(start).trim());
    return segments.filter((seg) => seg !== "");
}

/* 反复拆行：一行里可能先拆出 `case X:`，其后的语句还需要继续拆 */
function splitStatementsDeep(normalized, depth = 0) {
    if (depth > 4) return [normalized];
    const parts = splitStatements(normalized);
    if (parts.length <= 1) return parts;
    const out = [];
    for (const part of parts) out.push(...splitStatementsDeep(part, depth + 1));
    return out;
}

/* 二元运算符两侧空格：`= == != <= >= && || + - / % < >`
 * 一元 `+/-` 通过前一个有效字符判断；`*`/`&` 可能是类型后缀/解引用 ⇒ 不处理；
 * `<`/`>` 用「上一个词首字母大写 ⇒ 视为泛型实参」的启发式避免拆坏 `I<s32>` */
function spaceOperators(line) {
    const masked = maskLine(line);
    const chars = line.split("");
    const isOperandEnd = (ch) => ch !== undefined && /[A-Za-z0-9_$\])]/.test(ch);
    const isOperandStart = (ch) => ch !== undefined && /[A-Za-z0-9_$("'\[]/.test(ch);
    const before = new Set(), after = new Set();
    const prevSig = (i) => {
        for (let k = i - 1; k >= 0; k--) if (masked[k] !== " ") return { ch: masked[k], at: k };
        return { ch: undefined, at: -1 };
    };
    const nextSig = (i) => {
        for (let k = i + 1; k < masked.length; k++) if (masked[k] !== " ") return { ch: masked[k], at: k };
        return { ch: undefined, at: -1 };
    };
    const prevWord = (i) => {
        let k = i - 1;
        while (k >= 0 && masked[k] === " ") k--;
        const end = k + 1;
        while (k >= 0 && /[A-Za-z0-9_$]/.test(masked[k])) k--;
        return masked.slice(k + 1, end);
    };
    const mark = (start, len, binary) => {
        if (!binary) return;
        if (start > 0 && chars[start - 1] !== " ") before.add(start);
        if (start + len < chars.length && chars[start + len] !== " ") after.add(start + len - 1);
    };
    const TWO = ["==", "!=", "<=", ">=", "&&", "||"];
    let angle = 0;
    let i = 0;
    while (i < masked.length) {
        const ch = masked[i];
        const two = masked.slice(i, i + 2);
        if (TWO.includes(two)) {
            const p = prevSig(i);
            mark(i, 2, isOperandEnd(p.ch));
            i += 2;
            continue;
        }
        if (ch === "=") {
            mark(i, 1, true);
            i++;
            continue;
        }
        if (ch === "+" || ch === "-" || ch === "/" || ch === "%") {
            const p = prevSig(i), n = nextSig(i);
            const word = prevWord(i);
            const afterKeyword = /^(return|throw|case|if|while|for|switch|catch|new|else|default)$/.test(word);
            mark(i, 1, isOperandEnd(p.ch) && isOperandStart(n.ch) && !afterKeyword);
            i++;
            continue;
        }
        if (ch === "<") {
            const word = prevWord(i);
            const isGeneric = word && /^[A-Z]/.test(word);
            if (isGeneric) { angle++; i++; continue; }
            const p = prevSig(i), n = nextSig(i);
            mark(i, 1, isOperandEnd(p.ch) && isOperandStart(n.ch));
            i++;
            continue;
        }
        if (ch === ">") {
            if (angle > 0) { angle--; i++; continue; }
            const p = prevSig(i), n = nextSig(i);
            mark(i, 1, isOperandEnd(p.ch) && isOperandStart(n.ch));
            i++;
            continue;
        }
        i++;
    }
    if (!before.size && !after.size) return line;
    let out = "";
    for (let k = 0; k < chars.length; k++) {
        if (before.has(k) && out && !out.endsWith(" ") && !out.endsWith("\n")) out += " ";
        out += chars[k];
        if (after.has(k) && k + 1 < chars.length && chars[k + 1] !== " ") out += " ";
    }
    return out;
}

/* 行是否以二元运算符结尾（续行缩进用） */
function endsWithBinaryOperator(maskedText) {
    const t = String(maskedText ?? "").trimEnd();
    if (!t) return false;
    /* 块注释结束标记与行注释标记不算除法运算符（曾把多行块注释的结束行误判为续行，
     * 其下一条语句被多缩进一级） */
    if (t.endsWith("*/") || t.endsWith("//")) return false;
    if (t.endsWith("&&") || t.endsWith("||") || t.endsWith("==") || t.endsWith("!=") ||
        t.endsWith("<=") || t.endsWith(">=")) return true;
    const last = t[t.length - 1];
    return "+-/%<>=&|".includes(last) && !t.endsWith("++") && !t.endsWith("--");
}

/* 长二元表达式折行：在括号外找二元运算符，按宽度贪心断行（续行以运算符开头、缩进 +1）
 * `*`/`&` 不参与（类型后缀/解引用）；`<`/`>` 的大写前缀启发式同 spaceOperators */
function wrapBinaryExpr(line, width, unit) {
    if (!width || line.length <= width) return [line];
    const masked = maskLine(line);
    if (masked.includes("//")) return [line];
    const ops = [];
    let depth = 0, angle = 0;
    for (let i = 0; i < masked.length; i++) {
        const ch = masked[i];
        if (ch === "(" || ch === "[") { depth++; continue; }
        if (ch === ")" || ch === "]") { depth--; continue; }
        if (depth !== 0) continue;
        const two = masked.slice(i, i + 2);
        if (["==", "!=", "<=", ">=", "&&", "||"].includes(two)) { ops.push(i); i++; continue; }
        if (ch === "=") { ops.push(i); continue; }
        if (ch === "+" || ch === "-" || ch === "/" || ch === "%") {
            let p = i - 1; while (p >= 0 && masked[p] === " ") p--;
            let n = i + 1; while (n < masked.length && masked[n] === " ") n++;
            const prevOperand = p >= 0 && /[A-Za-z0-9_$\])]/.test(masked[p]);
            const nextOperand = n < masked.length && /[A-Za-z0-9_$("'\[]/.test(line[n]);
            let w = i - 1; while (w >= 0 && masked[w] === " ") w--;
            let we = w + 1; while (w >= 0 && /[A-Za-z0-9_$]/.test(masked[w])) w--;
            const word = masked.slice(w + 1, we);
            const afterKeyword = /^(return|throw|case|if|while|for|switch|catch|new|else|default)$/.test(word);
            if (prevOperand && nextOperand && !afterKeyword) ops.push(i);
            continue;
        }
        if (ch === "<") {
            let w = i - 1; while (w >= 0 && masked[w] === " ") w--;
            const we = w + 1; while (w >= 0 && /[A-Za-z0-9_$]/.test(masked[w])) w--;
            const word = masked.slice(w + 1, we);
            if (word && /^[A-Z]/.test(word)) { angle++; continue; }
            if (angle === 0) ops.push(i);
            continue;
        }
        if (ch === ">" && angle > 0) { angle--; continue; }
        if (ch === ">") ops.push(i);
    }
    if (!ops.length) return [line];
    const indent = (line.match(/^[ \t]*/) ?? [""])[0];
    const contIndent = indent + unit;
    const out = [];
    let start = 0;
    while (start < line.length) {
        const prefix = out.length ? contIndent : indent;
        const segLen = line.length - start;
        if (prefix.length + segLen <= width) { out.push(prefix + line.slice(start).trim()); break; }
        const fit = width - prefix.length;
        let cut = -1;
        for (const op of ops) {
            if (op <= start) continue;
            if (op - start > fit) break;
            cut = op;
        }
        if (cut < 0) { out.push(prefix + line.slice(start).trim()); break; }
        out.push(prefix + line.slice(start, cut).trim());
        start = cut;
    }
    return out.filter((x) => x.trim() !== "");
}

/* 长行折行：只对**含顶层逗号实参列表**的行做（函数调用/声明），把每个实参放到新行；
 * 含行注释、无括号或无顶层逗号的行不拆。返回多行（含原缩进） */
function wrapLongLine(line, width, unit) {
    if (!width || line.length <= width) return [line];
    const masked = maskLine(line);
    if (masked.includes("//")) return [line];   /* 行注释不拆（注释会被拆散） */
    const open = masked.indexOf("(");
    if (open < 0) return [line];
    let depth = 0, close = -1;
    for (let i = open; i < masked.length; i++) {
        if (masked[i] === "(") depth++;
        else if (masked[i] === ")") {
            depth--;
            if (depth === 0) { close = i; break; }
        }
    }
    if (close < 0) return [line];
    const commas = [];
    depth = 0;
    for (let i = open + 1; i < close; i++) {
        const ch = masked[i];
        if (ch === "(" || ch === "[") depth++;
        else if (ch === ")" || ch === "]") depth--;
        else if (ch === "," && depth === 0) commas.push(i);
    }
    if (!commas.length) return [line];
    const indent = (line.match(/^[ \t]*/) ?? [""])[0];
    const contIndent = indent + unit;
    const prefix = line.slice(0, open + 1);
    const suffix = line.slice(close);
    const segs = [];
    let start = open + 1;
    for (const c of commas) { segs.push(line.slice(start, c)); start = c + 1; }
    segs.push(line.slice(start, close));
    const out = [prefix];
    for (let i = 0; i < segs.length; i++) {
        const seg = segs[i].trim();
        if (seg) out.push(contIndent + seg + (i < segs.length - 1 ? "," : ""));
    }
    out.push(indent + suffix);
    return out;
}

/* 控制条件折行（完整换行重排）：`if` / `while` / `switch` / `catch` / `foreach` 的括号内条件
 * （以及 `for (a; b; c)` 的分号子句）超过宽度时，在**括号内顶层**断行：
 *  - 条件：在顶层二元运算符**前**断（续行以运算符开头，与既有 wrapBinaryExpr 风格一致）；
 *  - `for`：在顶层 `;` **后**断（续行以子句开头）
 * 续行缩进遵循本格式化器二次格式化时的既有规则（括号未闭合 +1 级；行首是二元运算符再 +1 级），
 * 因此结果幂等。含行注释、无顶层可断点、或行首是 `}`（`} else if` 形式）的行不处理 */
function wrapControlCondition(line, width, unit) {
    if (!width || line.length <= width) return [line];
    const masked = maskLine(line);
    if (masked.includes("//")) return [line];
    const m = /^([ \t]*)((?:else\s+)?(?:if|while|for|switch|catch|foreach))\s*\(/.exec(masked);
    if (!m) return [line];
    const keyword = m[2].replace(/^else\s+/, "");
    const indent = m[1];
    const open = m.index + m[0].length - 1;
    let depth = 0, close = -1;
    for (let i = open; i < masked.length; i++) {
        if (masked[i] === "(") depth++;
        else if (masked[i] === ")") {
            depth--;
            if (depth === 0) { close = i; break; }
        }
    }
    if (close < 0) return [line];
    const cuts = [];
    if (keyword === "for") {
        depth = 0;
        for (let i = open + 1; i < close; i++) {
            const ch = masked[i];
            if (ch === "(" || ch === "[") depth++;
            else if (ch === ")" || ch === "]") depth--;
            else if (ch === ";" && depth === 0) cuts.push({ at: i + 1, after: true });
        }
    } else {
        depth = 0;
        let angle = 0;
        for (let i = open + 1; i < close; i++) {
            const ch = masked[i];
            if (ch === "(" || ch === "[") { depth++; continue; }
            if (ch === ")" || ch === "]") { depth--; continue; }
            if (depth !== 0) continue;
            const two = masked.slice(i, i + 2);
            if (["==", "!=", "<=", ">=", "&&", "||"].includes(two)) { cuts.push({ at: i, after: false }); i++; continue; }
            if (ch === "=") { cuts.push({ at: i, after: false }); continue; }
            if (ch === "+" || ch === "-" || ch === "/" || ch === "%") {
                let p = i - 1; while (p > open && masked[p] === " ") p--;
                let n = i + 1; while (n < close && masked[n] === " ") n++;
                const prevOperand = p > open && /[A-Za-z0-9_$\])]/.test(masked[p]);
                const nextOperand = n < close && /[A-Za-z0-9_$("'\[]/.test(line[n]);
                if (prevOperand && nextOperand) cuts.push({ at: i, after: false });
                continue;
            }
            if (ch === "<") {
                let w = i - 1; while (w > open && masked[w] === " ") w--;
                const we = w + 1; while (w > open && /[A-Za-z0-9_$]/.test(masked[w])) w--;
                const word = masked.slice(w + 1, we);
                if (word && /^[A-Z]/.test(word)) { angle++; continue; }
                if (angle === 0) cuts.push({ at: i, after: false });
                continue;
            }
            if (ch === ">" && angle > 0) { angle--; continue; }
            if (ch === ">") cuts.push({ at: i, after: false });
        }
    }
    if (!cuts.length) return [line];
    const segs = [];
    let start = open + 1;
    for (const cut of cuts) {
        segs.push(line.slice(start, cut.at).trim());
        start = cut.at;
    }
    segs.push(line.slice(start, close).trim());
    if (!segs.length || (segs.length === 1 && !segs[0])) return [line];
    const prefix = line.slice(indent.length, open + 1).replace(/\s+$/, "");
    const suffix = line.slice(close);
    const startsWithOp = (t) => /^(\+|-|\/|%|&&|\|\||==|!=|<=|>=|<|>|=)/.test(t);
    const out = [];
    /* 贪心装行：首行以 `<keyword> (` 起头，续行按「行首是否二元运算符」决定 +1 / +2 级缩进
     * （与二次格式化的 parenExtra / contExtra 规则一致 ⇒ 幂等） */
    let cur = { indent, text: prefix + segs[0] };
    for (let i = 1; i < segs.length; i++) {
        const last = i === segs.length - 1;
        const segText = last ? segs[i] + suffix : segs[i];
        const trial = cur.text + " " + segText;
        if ((cur.indent + trial).length <= width) { cur.text = trial; continue; }
        out.push((cur.indent + cur.text).replace(/\s+$/, ""));
        cur = { indent: indent + unit.repeat(startsWithOp(segs[i]) ? 2 : 1), text: segText };
    }
    out.push((cur.indent + cur.text).replace(/\s+$/, ""));
    return out;
}

/* `case` 值列右对齐（alignCaseValues）：把同一 switch 内已规范化的 `case 值:` 行改成
 * `case` + 空格 + 值右对齐到等宽 + `:`，列宽取该组最长的值（`1 + 1` 这类表达式按字符数计）
 * 只在 switch 闭括号处对已收集的行索引整体重写，不改变其它行 */
function alignCaseValues(lines, indices) {
    const items = [];
    for (const index of indices) {
        const m = /^([ \t]*case[ \t]+)(.*):$/.exec(String(lines[index] ?? "").trimEnd());
        if (!m) continue;
        items.push({ index, indent: m[1], value: m[2] });
    }
    if (items.length < 2) return;
    const width = Math.max(...items.map((it) => it.value.length));
    for (const it of items) {
        lines[it.index] = it.indent + " ".repeat(width - it.value.length) + it.value + ":";
    }
}

function formatIndentation(text, options = {}) {
    const unit = indentUnit(options);
    const alignCase = options.alignCaseValues === true;
    const lines = String(text ?? "").replace(/\r\n?/g, "\n").split("\n");
    if (lines.length && lines[lines.length - 1] === "") lines.pop();
    const state = { blockComment: false };
    const out = [];
    let depth = 0;
    let parenDepth = 0;      /* 跨行未闭合的圆括号（长实参列表的续行缩进用） */
    let exprCont = 0;        /* 上一行以二元运算符结尾 ⇒ 本行是表达式续行（+1 缩进） */
    const blockStack = [];   /* 花括号框架：{kind:"switch"|"block", inCase, caseLines} */
    for (const raw of lines) {
        const trimmed = raw.replace(/^[ \t]+/, "");
        if (trimmed === "") { out.push(""); continue; }
        const startedInBlockComment = state.blockComment;
        let { text: body, opens, closes } = formatLine(trimmed, state);
        if (!startedInBlockComment && body) body = spaceOperators(body);
        if (body === "") { out.push(""); depth = Math.max(0, depth + opens - closes); continue; }
        const segments = startedInBlockComment ? [body] : splitStatementsDeep(body);
        let cur = depth;
        for (const seg of segments) {
            const masked = maskLine(seg);
            const litBraces = arrayLitBraces(masked);
            let first = 0;
            while (first < masked.length && masked[first] === " ") first++;
            const leadingClosers = masked[first] === "}" && !litBraces.has(first) ? 1 : 0;
            const startsParenClose = masked[first] === ")";
            const trimmedSeg = seg.trim();
            const isCaseLabel = /^(case\b|default\s*:)/.test(trimmedSeg);
            const top = blockStack.length ? blockStack[blockStack.length - 1] : null;
            if (isCaseLabel && top && top.kind === "switch") {
                top.inCase = true;
                /* 值列对齐在 switch 闭括号处统一做：先记下该 case 标签行（即将 push 的下标） */
                if (alignCase) top.caseLines.push(out.length);
            }
            const closesSwitch = leadingClosers > 0 && top && top.kind === "switch";
            const caseExtra = top && top.kind === "switch" && top.inCase && !isCaseLabel && !closesSwitch ? 1 : 0;
            const parenExtra = parenDepth > 0 && !startsParenClose ? 1 : 0;
            const restMasked = masked.slice(first);
            const startsBinaryOp = /^(\+|-|\/|%|&&|\|\||==|!=|<=|>=|<|>|=)/.test(restMasked);
            const contExtra = exprCont || startsBinaryOp ? 1 : 0;
            const indentDepth = Math.max(0, cur - leadingClosers) + caseExtra + parenExtra + contExtra;
            out.push(unit.repeat(indentDepth) + seg);
            /* 更新花括号框架：`switch (...) {` 记为 switch，其余为普通块 */
            let opens = 0, closes = 0;
            for (let q = 0; q < masked.length; q++) {
                if (litBraces.has(q)) continue;      /* 数组字面量花括号：不参与块框架 */
                if (masked[q] === "{") {
                    opens++;
                    const prefix = masked.slice(0, q);
                    const isSwitch = /\bswitch\b/.test(prefix) && /\bswitch\s*\([^)]*\)\s*$/.test(prefix.trim());
                    blockStack.push({ kind: isSwitch ? "switch" : "block", inCase: false, caseLines: [] });
                } else if (masked[q] === "}") {
                    closes++;
                    const closed = blockStack.length ? blockStack.pop() : null;
                    /* switch 结束：对该 switch 里的 case 标签行做值列右对齐 */
                    if (alignCase && closed && closed.kind === "switch") alignCaseValues(out, closed.caseLines);
                }
            }
            cur = Math.max(0, cur + opens - closes);
        }
        depth = cur;
        /* 该输入行的圆括号净变化（块注释/字符串里的括号已被 maskLine 屏蔽） */
        const lineMasked = maskLine(body);
        exprCont = endsWithBinaryOperator(lineMasked) ? 1 : 0;
        for (let q = 0; q < lineMasked.length; q++) {
            if (lineMasked[q] === "(") parenDepth++;
            else if (lineMasked[q] === ")") parenDepth = Math.max(0, parenDepth - 1);
        }
    }
    const width = Number.parseInt(options.lineWidth ?? 0, 10) || 0;
    const wrapped = [];
    for (const line of out) {
        const parts = wrapLongLine(line, width, unit);
        if (parts.length > 1) { wrapped.push(...parts); continue; }
        const cond = wrapControlCondition(line, width, unit);
        if (cond.length > 1) { wrapped.push(...cond); continue; }
        wrapped.push(...wrapBinaryExpr(line, width, unit));
    }
    return wrapped.join("\n") + "\n";
}

module.exports = { formatIndentation };
