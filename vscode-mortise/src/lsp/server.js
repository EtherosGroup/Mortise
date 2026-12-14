#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Mortise 语言服务器（LSP）
 *
 * 复用扩展里的纯 Node 逻辑（不依赖 vscode 模块）：
 * - compiler.js：定位 mortisec、写未保存快照、跑 mortisec check、解析诊断
 * - lint.js：本地轻量规则（跳转后不可达、括号不平衡）
 * - keywords.js：关键字 / 上下文关键字 / 基础类型的悬停与补全内容
 *
 * 能力：
 * - textDocumentSync = Full：didOpen / didChange / didSave / didClose
 * - publishDiagnostics：lint + 编译器诊断合并（防抖，过期版本丢弃）
 * - hover：光标所在单词若是关键字/类型，返回 Markdown 说明（含规范出处与文档位置）
 * - completion：关键字 + 上下文关键字 + 基础类型
 *
 * 用法：node src/lsp/server.js（stdio；日志在 MORTISE_LSP_DEBUG=1 时写到 stderr）
 */

"use strict";

const { readdirSync, readFileSync, statSync } = require("node:fs");
const { dirname, extname, join, resolve } = require("node:path");
const { fileURLToPath, pathToFileURL } = require("node:url");

const { encodeMessage, createMessageReader } = require("./protocol");
const { KEYWORDS, CONTEXTUAL_KEYWORDS, TYPES, keywordOf, contextualOf, typeOf } = require("../keywords");
const { parameterHints } = require("../inlay");
const { formatIndentation } = require("./format");
const { lintText, blankOutLiterals } = require("../lint");
const compilerApi = require("../compiler");
const { isStdlibDir } = require("../stdlib");

const SERVER_NAME = "mortise-lsp";
const SERVER_VERSION = "0.1.0";
const DEBOUNCE_MS = 300;

const DEBUG = process.env.MORTISE_LSP_DEBUG === "1";
function log(...args) {
    if (DEBUG) process.stderr.write(`[${SERVER_NAME}] ${args.join(" ")}\n`);
}

/* LSP / JSON-RPC 常量 */
const SEVERITY = { error: 1, warning: 2, info: 3, hint: 4 };
const LINT_CODES = new Set(["unreachable-after-jump", "unbalanced-brackets"]);
/* semanticTokens 图例（顺序即 type 下标，客户端按 initialize 结果解析） */
const SEMANTIC_TYPES = [
    "keyword", "type", "class", "interface", "enum", "function",
    "method", "property", "variable", "enumMember", "number", "string", "operator",
];
const SEM_TYPE_INDEX = Object.fromEntries(SEMANTIC_TYPES.map((t, i) => [t, i]));
const SYMBOL_TO_SEMANTIC = {
    class: "class", abstractClass: "class", annotation: "class", interface: "interface", enum: "enum",
    function: "function", method: "method", constructor: "method", destructor: "method",
    transform: "method", from: "method", override: "method", field: "property",
    enumConstant: "enumMember", annotationParam: "variable",
};
const OPERATOR_TEXTS = new Set([
    "+", "-", "*", "/", "%", "=", "==", "!=", "<", ">", "<=", ">=", "&&", "||", "!",
    "~", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=",
    "&", "|", "^", "?", ":", "::", ".", "->", "=>",
]);
/* 语义分类用：关键词/类型/上下文关键词文本 */
const TYPE_NAME_SET = new Set(TYPES.map((t) => t.id));
const COMPLETION_KIND = {
    module: 9, class: 7, interface: 8, enum: 13, method: 2, modifier: 14,
    keyword: 14, constructor: 4, operator: 11, type: 6,
};

/* 文档状态：uri → { text, version, filePath } */
const documents = new Map();
const pendingTimers = new Map();
/* 每文档的 symbols-json 缓存：text 相同则复用（LSP 的 documentSymbol / definition / references / rename） */
const symbolCache = new Map();
/* 语义引用缓存（`--refs-json`）：精确定义/引用/重命名用；text 相同则复用 */
const refsCache = new Map();
/* 最近一次发布的诊断（codeAction 的 context.diagnostics 为空时回退用） */
const diagnosticsCache = new Map();
/* 磁盘文件的语义引用：按 mtime 缓存，LRU 上限见 REFS_DISK_CACHE_MAX */
const refsDiskCache = new Map();
/* 在途的磁盘 refs 构建：同一文件并发请求共用一个编译器进程 */
const refsDiskBuilding = new Map();
/* 在途的当前文档 refs 构建：代码镜头会并发调 documentRefsFor */
const refsDocBuilding = new Map();
/* 词法 token 缓存（semanticTokens）：text 相同则复用 */
const tokensCache = new Map();
let refsInputsCache = null;
/* import 路径补全用的命名空间集合（stdlib + 工作区）；随工作区缓存一起失效 */
let nsPathsCache = null;
/* 工作区未使用 import 扫描缓存（跨文件批量清理用）：打开/编辑/关闭/配置/监视变更时置空 */
let unusedImportScanCache = null;

let compilerPath = null;
let compilerArgs = [];
let workspaceFolders = [];
let initOptions = {};
let inlayKeywordNames = false;   /* initializationOptions.inlayHints.keywordNames */
let inlayParamNames = false;     /* initializationOptions.inlayHints.parameterNames */
let inlayReferenceCounts = true;  /* initializationOptions.inlayHints.referenceCounts：
                                     声明签名右侧显示「N 处引用」（原为代码镜头） */
let baseArgs = [];               /* initializationOptions.args 的原始值（配置变更时重建） */
let initLibdirs = [];
let initSyslibdirs = [];
let formatLineWidth = 0;   /* formatting.lineWidth：>0 时长实参列表折行；0 = 不折行 */
let formatAlignCaseValues = false;   /* formatting.alignCaseValues：同一 switch 内 case 值列右对齐 */
/* 工作区符号索引：定义跳转跨文件用，惰性构建，改动后置为过期 */
const WS_MAX_FILES = 200;
const WS_MAX_DEPTH = 4;
const WS_MAX_BYTES = 200000;
const WS_MAX_REF_FILES = 80;   /* 跨文件 references/rename 时最多扫描的文件数 */
const WS_MAX_IMPORT_SCAN_FILES = 40;
/* 标准库符号索引的独立文件预算：不占 WS_MAX_FILES
 * 仓库作为工作区时工作区预算先被 compiler/tests 耗尽，标准库文件排不进去，新工程里 Ma 补不到 Map
 * 当前 stdlib 56 个文件，上限只防目录失控 */
const STDLIB_MAX_FILES = 400;
/* workspace/diagnostic（工作区拉取式诊断）：一次最多计算的文件数（每个文件跑一次编译器） */
const WS_MAX_DIAG_FILES = 50;   /* 工作区「未使用 import 批量清理」一次最多检查的文件数 */
const WORKSPACE_SKIP_DIRS = new Set(["build", "node_modules", "dist", "out", "target"]);
/* 磁盘 refs 缓存条数与编译器并发数
 * 一次 --refs-json 带整棵标准库时输出约 4 MB，缓存无上限会在跨文件引用扫描里堆到 GB 级
 * 代码镜头的 resolve 并发触发同一批文件的 refs，需限并发并合并在途请求 */
const REFS_DISK_CACHE_MAX = 256;
const REFS_BUILD_CONCURRENCY = 2;
let refsBuildActive = 0;
const refsBuildQueue = [];
/* 引用构建计数：mortise/stats 与端到端门禁用 */
let refsBuildCount = 0;
let refsDocBuildCount = 0;
let refsDiskBuildCount = 0;
let workspaceIndex = { built: false, building: null, byName: new Map(), files: new Map(), namespacesByFile: new Map() };
/* 标准库符号索引（补全用）：只收顶层声明；惰性构建 + 内存缓存
 * 与 workspaceIndex 分开维护：后者有 WS_MAX_FILES 上限且只扫 workspaceFolders */
let stdlibIndex = { built: false, building: null, byName: new Map(), files: new Set() };
let implIndexCache = null;   /* 基类/接口名 → 实现类符号列表 */
let shuttingDown = false;
let initialized = false;

/* ---------- 通用工具 ---------- */

function send(message) {
    process.stdout.write(encodeMessage(message));
}

function respond(id, result) {
    send({ jsonrpc: "2.0", id, result });
}

function respondError(id, code, message) {
    send({ jsonrpc: "2.0", id, error: { code, message } });
}

function notify(method, params) {
    send({ jsonrpc: "2.0", method, params });
}

function clamp(n, lo, hi) {
    if (!Number.isFinite(n)) return lo;
    return Math.min(Math.max(n, lo), hi);
}

/* file: URI → 文件路径；非 file:（如 untitled:）返回 null（这类文档只跑 lint） */
function uriToPath(uri) {
    if (typeof uri !== "string" || !uri.startsWith("file:")) return null;
    try {
        return fileURLToPath(uri);
    } catch {
        return null;
    }
}

function documentLines(text) {
    return String(text ?? "").split("\n");
}

/* LSP 位置（UTF-16 行/列）→ 字符偏移；列越界时夹到行尾 */
function positionToOffset(text, position) {
    if (!position) return 0;
    const lines = documentLines(text);
    const line = clamp(Number(position.line) || 0, 0, Math.max(0, lines.length - 1));
    let offset = 0;
    for (let i = 0; i < line; i++) offset += lines[i].length + 1;
    return offset + clamp(Number(position.character) || 0, 0, lines[line].length);
}

/* 字符偏移所在单词（标识符字符集；找不到返回空串） */
function wordAtOffset(text, offset) {
    const isWord = (ch) => /[A-Za-z0-9_]/.test(ch ?? "");
    let start = offset;
    while (start > 0 && isWord(text[start - 1])) start--;
    let end = offset;
    while (end < text.length && isWord(text[end])) end++;
    return text.slice(start, end);
}

function entryOfWord(word) {
    if (!word) return null;
    return keywordOf(word) || contextualOf(word) || typeOf(word);
}

function lspHoverText(entry) {
    const docs = entry.docs ? ` · 文档：\`${entry.docs.file}\`「${entry.docs.heading}」` : "";
    return [
        `**\`${entry.id}\`** —— ${entry.name}`,
        "",
        entry.doc,
        "",
        `规范 ${entry.spec}${docs}`,
    ].join("\n");
}

function completionKind(entry) {
    return COMPLETION_KIND[entry.kind] ?? COMPLETION_KIND.keyword;
}

/* 前缀匹配：大小写不敏感字面前缀，或从驼峰起点开始的缩写匹配
 * 与 IDEA 侧 MortiseSymbolCompletion.matches 同一套规则：Ma → Map、IM → IntHashMap */
function isUpper(ch) {
    return ch === ch.toUpperCase() && ch !== ch.toLowerCase();
}

function nextHump(name, from, wanted) {
    const lowered = wanted.toLowerCase();
    for (let i = from; i < name.length; i++) {
        if (i > 0 && !isUpper(name[i])) continue;
        if (name[i].toLowerCase() === lowered) return i;
    }
    return -1;
}

function humpMatch(pattern, name, start) {
    let cursor = start + 1;
    for (let i = 1; i < pattern.length; i++) {
        const wanted = pattern[i];
        if (isUpper(wanted)) {
            const next = nextHump(name, cursor, wanted);
            if (next < 0) return false;
            cursor = next + 1;
        } else {
            if (cursor >= name.length || name[cursor].toLowerCase() !== wanted.toLowerCase()) return false;
            cursor++;
        }
    }
    return true;
}

function matchesPrefix(pattern, name) {
    if (!pattern) return true;
    const p = String(pattern), n = String(name);
    if (n.toLowerCase().startsWith(p.toLowerCase())) return true;
    const first = p[0].toLowerCase();
    for (let start = 0; start < n.length; start++) {
        if (start > 0 && !isUpper(n[start])) continue;
        if (n[start].toLowerCase() !== first) continue;
        if (humpMatch(p, n, start)) return true;
    }
    return false;
}

function completionItems(prefix) {
    const lower = String(prefix ?? "").toLowerCase();
    const all = [...KEYWORDS, ...CONTEXTUAL_KEYWORDS, ...TYPES];
    const items = [];
    for (const entry of all) {
        const label = entry.id;
        if (!matchesPrefix(prefix, label)) continue;
        items.push({
            label,
            kind: completionKind(entry),
            detail: `${entry.name} · 规范 ${entry.spec}`,
            documentation: { kind: "markdown", value: lspHoverText(entry) },
            sortText: `${lower ? "0" : "1"}_${label}`,
        });
    }
    return items;
}

/* 诊断对象（compiler.js / lint.js 的 0-based-line 形状）→ LSP Diagnostic */
function toLspDiagnostic(text, diag) {
    const lines = documentLines(text);
    const line = clamp(Number(diag.line) || 0, 0, Math.max(0, lines.length - 1));
    const lineLength = lines[line].length;
    const start = clamp(Number(diag.col) || 0, 0, lineLength);
    const length = Math.max(1, Number(diag.length) || 1);
    const end = clamp(start + length, start, lineLength);
    const codeStr = diag.code ? String(diag.code) : undefined;
    return {
        range: {
            start: { line, character: start },
            end: { line, character: end },
        },
        severity: SEVERITY[diag.severity] ?? SEVERITY.error,
        source: LINT_CODES.has(codeStr) ? "mortise" : "mortisec",
        message: String(diag.message ?? ""),
        ...(codeStr ? { code: codeStr } : {}),
    };
}

/* 合并 lint 与编译器诊断；lint 的 line/col 是 1-based 行 + 1-based 列，这里统一成 0-based */
function collectLintDiagnostics(text) {
    return lintText(text).map((d) => ({
        line: Math.max(0, Number(d.line) - 1),
        col: Math.max(0, Number(d.col) - 1),
        length: 1,
        severity: d.severity,
        message: d.message,
        code: d.code,
    }));
}

function publishDiagnostics(uri, diagnostics) {
    diagnosticsCache.set(uri, diagnostics);
    notify("textDocument/publishDiagnostics", { uri, diagnostics });
}

/* 防抖后计算并发布诊断；版本/文本来不及变化的结果丢弃 */
function scheduleDiagnostics(uri) {
    if (pendingTimers.has(uri)) clearTimeout(pendingTimers.get(uri));
    const timer = setTimeout(async () => {
        pendingTimers.delete(uri);
        await refreshDiagnostics(uri);
    }, DEBOUNCE_MS);
    pendingTimers.set(uri, timer);
}

/* 计算一份文档的诊断（lint + 编译器）；push（publishDiagnostics）与 pull（textDocument/diagnostic）共用 */
async function computeDiagnostics(uri) {
    const doc = documents.get(uri);
    if (!doc) return null;
    const version = doc.version;
    const text = doc.text;
    const diagnostics = collectLintDiagnostics(text).map((d) => toLspDiagnostic(text, d));

    if (compilerPath && doc.filePath) {
        try {
            const result = await compilerApi.runBufferCompiler(compilerPath, doc.filePath, text, {
                extraArgs: checkArgsFor(doc.filePath, text),
            });
            for (const d of result.diagnostics) diagnostics.push(toLspDiagnostic(text, d));
        } catch (err) {
            log("compiler failed:", err?.message ?? err);
        }
    }
    return { version, text, diagnostics };
}

async function refreshDiagnostics(uri) {
    const computed = await computeDiagnostics(uri);
    if (!computed) return;
    const current = documents.get(uri);
    if (!current || current.version !== computed.version || current.text !== computed.text) return;
    publishDiagnostics(uri, computed.diagnostics);
}

/* 拉模式诊断（LSP 3.17 `textDocument/diagnostic`）：返回 full 报告；同时刷新缓存 */
async function handlePullDiagnostics(id, params) {
    const uri = params?.textDocument?.uri;
    const computed = await computeDiagnostics(uri);
    if (!computed) return respond(id, { kind: "full", items: [] });
    diagnosticsCache.set(uri, computed.diagnostics);
    respond(id, { kind: "full", items: computed.diagnostics });
}

/* 工作区拉取式诊断（LSP 3.17 `workspace/diagnostic`）：对工作区源文件逐个计算诊断，
 * 返回 full 报告集合（已打开文档用内存文本，其余读盘）；数量上限 WS_MAX_DIAG_FILES
 * 支持 `previousResultIds`：文本未变的文件按 resultId 回复 unchanged（减少重复传输） */
async function handleWorkspaceDiagnostic(id, params) {
    const previous = new Map();
    for (const item of Array.isArray(params?.previousResultIds) ? params.previousResultIds : []) {
        if (item?.uri) previous.set(String(item.uri), String(item.value ?? ""));
    }
    const files = collectWorkspaceFiles();
    const items = [];
    let computed = 0;
    for (const file of files) {
        const uri = pathToFileURL(file).href;
        if (computed >= WS_MAX_DIAG_FILES) break;
/* 优先用已打开文档（内存文本 + 版本），缺省读盘构造临时“文档”算一次 */
        const open = documents.get(uri);
        let text = null;
        let version = null;
        if (open) {
            text = open.text;
            version = open.version;
        } else {
            try {
                text = readFileSync(file, "utf8");
            } catch {
                continue;
            }
        }
        const textNow = text;
        const resultId = workspaceDiagResultId(textNow);
        const prev = previous.get(uri);
        if (prev && prev === resultId) {
            items.push({ kind: "unchanged", uri, version, resultId });
            continue;
        }
        /* 已打开文档走缓存计算（含 lint）；磁盘文件直接跑编译器检查 */
        let diagnostics = [];
        if (open) {
            const cached = await computeDiagnostics(uri);
            diagnostics = cached ? cached.diagnostics : [];
        } else if (compilerPath) {
            try {
                const res = await compilerApi.runCompiler(compilerPath, file, { extraArgs: checkArgsFor(file, textNow) });
                for (const d of res.diagnostics) diagnostics.push(toLspDiagnostic(textNow, d));
            } catch (err) {
                log("workspace diagnostic failed:", file, err?.message ?? err);
            }
        }
        computed += 1;
        if (version === null) {
            /* 磁盘文件没有版本号：只回 full（字段可选） */
            items.push({ kind: "full", uri, items: diagnostics, resultId });
        } else {
            items.push({ kind: "full", uri, version, items: diagnostics, resultId });
        }
    }
    log("workspace/diagnostic:", items.length, "files（计算", computed, "）");
    respond(id, { items });
}

/* 文本 → 稳定的 resultId（用于 previousResultIds 的 unchanged 判定；非加密用途） */
function workspaceDiagResultId(text) {
    let h1 = 0x811c9dc5;
    let h2 = 0x01000193;
    for (let i = 0; i < text.length; i++) {
        const c = text.charCodeAt(i);
        h1 = (h1 ^ c) >>> 0;
        h1 = Math.imul(h1, 16777619) >>> 0;
        h2 = (h2 + c * (i + 1)) >>> 0;
    }
    return `${h1.toString(16)}-${h2.toString(16)}`;
}

/* ---------- 请求 / 通知处理 ---------- */

function openDocument(params) {
    const td = params?.textDocument;
    if (!td?.uri) return;
    const uri = td.uri;
    documents.set(uri, { text: String(td.text ?? ""), version: Number(td.version) || 0, filePath: uriToPath(uri) });
    unusedImportScanCache = null;
    scheduleDiagnostics(uri);
}

function changeDocument(params) {
    const td = params?.textDocument;
    if (!td?.uri) return;
    const doc = documents.get(td.uri);
    if (!doc) return;
    const changes = Array.isArray(params.contentChanges) ? params.contentChanges : [];
    const full = changes.filter((c) => typeof c.text === "string").pop();
    if (full) doc.text = String(full.text);
    doc.version = Number(td.version) || doc.version + 1;
    workspaceIndex = { built: false, building: null, byName: new Map(), files: new Map(), namespacesByFile: new Map() };
    /* 正在编辑的是标准库源码：补全索引要按内存文本重建；普通文档的编辑不影响标准库索引 */
    if (doc.filePath && stdlibIndex.files.has(doc.filePath)) resetStdlibIndex();
    unusedImportScanCache = null;
    scheduleDiagnostics(td.uri);
}

function closeDocument(params) {
    const uri = params?.textDocument?.uri;
    if (!uri) return;
    if (pendingTimers.has(uri)) {
        clearTimeout(pendingTimers.get(uri));
        pendingTimers.delete(uri);
    }
    documents.delete(uri);
    symbolCache.delete(uri);
    refsCache.delete(uri);
    refsDocBuilding.delete(uri);
    tokensCache.delete(uri);
    unusedImportScanCache = null;
    publishDiagnostics(uri, []);
}

async function handleHover(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const offset = positionToOffset(doc.text, params.position);
    const word = wordAtOffset(doc.text, offset);
    const entry = entryOfWord(word);
    if (entry) return respond(id, { contents: { kind: "markdown", value: lspHoverText(entry) } });
    /* `memory::alloc(...)` / `sys::write(...)`：命名空间内建的 hover */
    if (word) {
        /* 光标可能落在词中间：按「该行中光标前的最后一个 word 出现位置」截前缀 */
        const hovLines = doc.text.split("\n");
        const hovLine = hovLines[params.position.line] ?? "";
        const widx = hovLine.lastIndexOf(word, Math.max(0, params.position.character));
        const beforeWord = widx >= 0 ? hovLine.slice(0, widx) : "";
        const qm = /(\bmemory|\bsys)\s*::\s*$/.exec(beforeWord);
        if (qm) {
            const hit = builtinOfQualified(qm[1], word);
            if (hit) {
                const lines = [`**\`${hit.ns}::${hit.name}\`** — 编译器内建（无需 import）`, "",
                               `\`${hit.entry.sig}\``, "", hit.entry.desc];
                return respond(id, { contents: { kind: "markdown", value: lines.join("\n") } });
            }
        }
    }
    const symHover = await symbolHoverFor(uri, word);
    if (symHover) return respond(id, { contents: { kind: "markdown", value: symHover } });
    /* 非声明级名字（局部变量/形参/字段用法）：用 refs-json 的静态类型做 hover */
    if (word) {
        const refs = await documentRefsFor(uri);
        const hit = refAtPosition(refs, params.position);
        if (hit) {
            const KIND_TEXT = { var: "变量", param: "形参", field: "字段", method: "方法",
                                function: "函数", class: "类", interface: "接口", enum: "枚举",
                                enumConstant: "枚举常量", typeParam: "类型参数" };
            const lines = [`**\`${hit.name}\`** — ${KIND_TEXT[hit.kind] ?? hit.kind}`];
            if (hit.type) lines.push("", `类型：\`${hit.type}\``);
            return respond(id, { contents: { kind: "markdown", value: lines.join("\n") } });
        }
    }
    respond(id, null);
}

/* 声明级符号 → LSP 补全种类（CompletionItemKind） */
const COMPLETION_SYMBOL_KIND = {
    class: 7, abstractClass: 7, annotation: 7, interface: 8, enum: 13,
    function: 3, method: 2, constructor: 4, destructor: 2, transform: 2, from: 2, override: 2,
    field: 5, enumConstant: 20, annotationParam: 6,
};

/* 标准库符号索引只收顶层声明（sym.container 为空）：成员留给成员补全
 * 不收 enumConstant：枚举常量必然带 container */
const STDLIB_DECL_KINDS = new Set([
    "class", "abstractClass", "annotation", "interface", "enum", "function",
]);

/* 用任意文本跑一次 symbols-json（不写缓存：成员补全的文本是打了补丁的） */
async function symbolsForText(uri, text) {
    const doc = documents.get(uri);
    if (!doc || !compilerPath || !doc.filePath) return null;
    try {
        const result = await compilerApi.runSymbolsJson(compilerPath, doc.filePath, text);
        return result.ok ? result.symbols : [];
    } catch (err) {
        log("symbols-json (patched) failed:", err?.message ?? err);
        return null;
    }
}

/* 光标所在的顶层类（语言只允许顶层类声明 ⇒ 取最后一个起始行 ≤ 光标的类） */
function enclosingClassSymbol(symbols, position) {
    const kinds = new Set(["class", "abstractClass", "interface", "enum", "annotation"]);
    let best = null;
    for (const sym of symbols ?? []) {
        if (sym.container || !kinds.has(sym.kind)) continue;
        if (Number(sym.line) > Number(position.line)) continue;
        if (!best || Number(sym.line) > Number(best.line)) best = sym;
    }
    return best;
}

/* 成员补全：`recv.` / `this.` / `recv.pre`
 * 接收者类型来自 `--refs-json`（先把光标处的空成员名补成占位标识符，让表达式可解析） */
async function memberCompletionItems(uri, doc, offset, position) {
    const before = doc.text.slice(0, offset);
    /* 接收者表达式：标识符链 + 可选下标（`a` / `this` / `a.b` / `arr[i]` / `a.b[0]`） */
    const m = /((?:[A-Za-z_][A-Za-z0-9_]*(?:\s*\[[^\]\n]*\])?)(?:\s*\.\s*[A-Za-z_][A-Za-z0-9_]*(?:\s*\[[^\]\n]*\])?)*)\s*\.\s*([A-Za-z0-9_]*)$/.exec(before);
    if (!m) return null;
    const recvExpr = m[1];
    const prefix = m[2];
    const recvStartOffset = offset - m[0].length;
    /* 取接收者表达式最后一个分量的位置与「是否带下标」 */
    const segs = [];
    {
        let i = 0;
        while (i < recvExpr.length) {
            while (i < recvExpr.length && /\s/.test(recvExpr[i])) i++;
            const start = i;
            while (i < recvExpr.length && /[A-Za-z0-9_]/.test(recvExpr[i])) i++;
            if (i === start) break;
            const name = recvExpr.slice(start, i);
            let subscript = false;
            while (i < recvExpr.length && /\s/.test(recvExpr[i])) i++;
            if (recvExpr[i] === "[") {
                let depth = 0;
                while (i < recvExpr.length) {
                    if (recvExpr[i] === "[") depth++;
                    else if (recvExpr[i] === "]") { depth--; i++; if (depth === 0) break; continue; }
                    i++;
                }
                subscript = true;
            }
            segs.push({ name, start, subscript });
            while (i < recvExpr.length && /\s/.test(recvExpr[i])) i++;
            if (recvExpr[i] === ".") i++;
        }
    }
    if (!segs.length) return null;
    const last = segs[segs.length - 1];
    const recv = last.name;
    const recvPos = offsetToPosition(doc.text, recvStartOffset + last.start);
    /* 光标处补占位成员名；若当前语句缺 `;`（行尾直接就是空成员）也补上，保证可解析 */
    let eol = doc.text.indexOf("\n", offset);
    if (eol < 0) eol = doc.text.length;
    const insert = doc.text.slice(offset, eol).trim() ? "x" : "x;";
    const patched = doc.text.slice(0, offset) + insert + doc.text.slice(offset);
    const symbols = await symbolsForText(uri, patched);
    let typeName = "";
    if (recv === "this") {
        typeName = enclosingClassSymbol(symbols, position)?.name ?? "";
    } else {
        /* 链尾是 `this` 的分量（如 `this.inner.`）：成员类型来自该字段的引用类型 */
        const rawTypeFor = (refsRes) => {
            if (!refsRes?.ok) return "";
            const hit = refsRes.refs.find((r) => Number(r.line) === recvPos.line &&
                Number(r.col) === recvPos.character && r.name === recv);
            return hit?.type ? String(hit.type) : "";
        };
        /* 两段式：先只编当前文件（常见情形：接收者类型就在本文件），
         * 找不到类型再带上随附 stdlib / 工作区库源码（慢，但只发生在跨库成员上） */
        const typeFromRaw = (raw) => {
            const t = String(raw ?? "").trim();
            if (!t) return "";
            if (last.subscript) return baseTypeName(t);            /* `arr[i].` / `a.b[0].`：元素类型 */
            if (/\[|\*/.test(t)) return "";                        /* 数组/指针接收者（无下标）不提供成员 */
            return baseTypeName(t);
        };
        try {
            let raw = rawTypeFor(await compilerApi.runRefsJson(compilerPath, doc.filePath, patched, {
                extraArgs: compilerArgs,
            }));
            if (!raw) {
                raw = rawTypeFor(await compilerApi.runRefsJson(compilerPath, doc.filePath, patched, {
                    extraArgs: compilerArgs,
                    extraInputs: refsExtraInputs().filter((p) => p !== doc.filePath),
                }));
            }
            typeName = typeFromRaw(raw);
        } catch (err) {
            log("member completion refs failed:", err?.message ?? err);
        }
    }
    if (!typeName) return null;
    const classSym = (symbols ?? []).find((sym) => sym.name === typeName &&
        ["class", "abstractClass", "interface", "enum"].includes(sym.kind));
    if (!classSym) return null;
    const memberKinds = new Set(["field", "method", "constructor", "enumConstant", "transform", "from"]);
    const items = [];
    const seen = new Set();
    const pushMembers = (containerName) => {
        for (const sym of symbols ?? []) {
            if (sym.container !== containerName) continue;
            if (!memberKinds.has(sym.kind)) continue;
            if (!sym.name || seen.has(sym.name)) continue;
            if (!matchesPrefix(prefix, sym.name)) continue;
            seen.add(sym.name);
            items.push({
                label: sym.name,
                kind: COMPLETION_SYMBOL_KIND[sym.kind] ?? 2,
                ...(sym.detail ? { detail: sym.detail } : {}),
                sortText: `0_${sym.name}`,
            });
        }
    };
    pushMembers(typeName);
    if (classSym.parent) pushMembers(classSym.parent);
    return items;
}

async function handleCompletion(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, { isIncomplete: false, items: [] });
    const offset = positionToOffset(doc.text, params.position);
    /* 只取当前行光标前的标识符前缀作为过滤词 */
    const before = doc.text.slice(0, offset);
    const m = /[A-Za-z0-9_]*$/.exec(before);
    const prefix = m ? m[0] : "";
    /* `import <部分路径>` 语境：只补命名空间路径（与 VS Code 扩展同款） */
    {
        const lineText = documentLines(doc.text)[params.position?.line ?? 0] ?? "";
        const col = clamp(Number(params.position?.character) || 0, 0, lineText.length);
        const im = /^\s*import\s+([A-Za-z0-9_.]*)$/.exec(lineText.slice(0, col));
        if (im) {
            const p = im[1];
            const items = [];
            for (const path of collectNamespacePaths()) {
                if (p && !path.startsWith(p)) continue;
                items.push({
                    label: path,
                    kind: 9,                     /* Module */
                    detail: "import 命名空间路径",
                    sortText: `0_${path}`,
                });
            }
            return respond(id, { isIncomplete: false, items });
        }
    }
    /* 命名空间内建补全（`memory::` / `sys::`）：只列该命名空间的函数 */
    {
        const qm = /(\bmemory|\bsys)\s*::\s*([A-Za-z0-9_]*)$/.exec(before);
        if (qm) {
            const table = BUILTIN_NS_FUNCS[qm[1]] ?? {};
            const lowerPrefix = qm[2].toLowerCase();
            const items = [];
            for (const [name, entry] of Object.entries(table)) {
                if (lowerPrefix && !name.toLowerCase().startsWith(lowerPrefix)) continue;
                items.push({
                    label: name,
                    kind: 3,                      /* Function */
                    detail: entry.sig,
                    documentation: { kind: "markdown", value: `\`${qm[1]}::${name}\` — ${entry.desc}` },
                    sortText: `0_${name}`,
                });
            }
            return respond(id, { isIncomplete: false, items });
        }
    }
    /* 成员上下文（`x.` / `this.`）：只补该类型的成员，不混入关键字/全局符号 */
    const memberItems = await memberCompletionItems(uri, doc, offset, params.position);
    if (memberItems) return respond(id, { isIncomplete: false, items: memberItems });
/* 接收者类型解析不到时 memberCompletionItems 返回 null（如 s32 w = 0; w.）
 * 此时光标仍在成员访问位置，照常回符号会返回 562 项（实测）
 * 行内是「接收者.」或「接收者.前缀」时返回空列表；非成员语境保持原行为 */
    if (/\.[A-Za-z0-9_]*$/.test(before)) return respond(id, { isIncomplete: false, items: [] });
    const items = completionItems(prefix);
    const seen = new Set(items.map((it) => it.label));
    /* 枚举常量只能 Type.Const 限定访问（规范 §7.4），不进裸名补全 */
    const kindAllowed = new Set(["class", "abstractClass", "annotation", "interface", "enum", "function",
                                 "method", "field"]);
/* 返回是否真的收录（调用方按已收条数限流
 * 标准库索引近 600 个名字，按遍历数限流会在没走到 util/ 之前就 break，Map 补不出来） */
    const add = (name, kind, detail, sortGroup) => {
        if (!name || seen.has(name)) return false;
        if (!matchesPrefix(prefix, name)) return false;
        if (!kindAllowed.has(kind)) return false;
        seen.add(name);
        items.push({
            label: name,
            kind: COMPLETION_SYMBOL_KIND[kind] ?? 6,
            ...(detail ? { detail } : {}),
            sortText: `${sortGroup}_${name}`,
        });
        return true;
    };
    /* 当前文档的声明级符号 */
    for (const sym of (await documentSymbolsFor(uri)) ?? []) add(sym.name, sym.kind, sym.detail, "2");
    /* 工作区符号索引（跨文件可见名字） */
    const index = await buildWorkspaceIndex();
    let count = 0;
    for (const [name, entries] of index.byName) {
        add(name, entries[0]?.kind, entries[0]?.detail, "3");
        if (++count >= 500) break;
    }
/* 标准库顶层符号：独立索引（不受 WS_MAX_FILES 预算影响），add() 已按 label 与前面去重，
 * sortText 组 4 排在当前文档（2）/工作区（3）之后；空前缀最多补 500 个（手动触发一次近千项），
 * 有前缀时只做前缀过滤，不设上限 */
    const stdlib = await buildStdlibSymbolIndex();
    let stdlibAdded = 0;
    for (const [name, entries] of stdlib.byName) {
        if (add(name, entries[0]?.kind, entries[0]?.detail, "4") && ++stdlibAdded >= 500) break;
    }
    respond(id, { isIncomplete: false, items });
}

/* ---------- 符号索引（documentSymbol / definition / references / rename） ---------- */

const LSP_SYMBOL_KIND = {
    class: 5, abstractClass: 5, annotation: 5, interface: 11, enum: 10,
    function: 12, method: 6, constructor: 9, destructor: 6, field: 8,
    enumConstant: 22, transform: 6, from: 6, override: 6, annotationParam: 13,
};

async function documentSymbolsFor(uri) {
    const doc = documents.get(uri);
    if (!doc || !compilerPath || !doc.filePath) return null;
    const cached = symbolCache.get(uri);
    if (cached && cached.text === doc.text) return cached.symbols;
    try {
        const result = await compilerApi.runSymbolsJson(compilerPath, doc.filePath, doc.text);
        const symbols = result.ok ? result.symbols : [];
        symbolCache.set(uri, { text: doc.text, symbols });
        return symbols;
    } catch (err) {
        log("symbols-json failed:", err?.message ?? err);
        return null;
    }
}

/* 语义引用解析的额外源文件：随附 stdlib + 工作区库单元（作为**输入源**让 decl 指向真实源码，
 * 比用 --lib 对象更能支撑跨文件精确定义/重命名） */
function refsExtraInputs() {
    if (refsInputsCache) return refsInputsCache;
    const out = [];
    const stdlib = inferStdlibDir();
    if (stdlib) out.push(...listSourceFiles(stdlib));
    out.push(...collectLibraryCandidateFiles());
    refsInputsCache = [...new Set(out)];
    return refsInputsCache;
}

function isUnderStdlib(file) {
    const stdlib = inferStdlibDir();
    if (!stdlib || !file) return false;
    return file === stdlib || file.startsWith(stdlib + require("node:path").sep);
}

/* 额外输入的取舍：refsExtraInputs() 含整棵标准库（56 个文件），
 * 每次 --refs-json 都要重新解析，单次约 1 s —— 跨文件扫描的主要成本
 * 没有 import 的文件用不到它们，跳过 */
function refsExtraInputsFor(file, text) {
    if (!/^[ \t]*import[ \t]+/m.test(String(text ?? ""))) return [];
    return refsExtraInputs().filter((p) => p !== file);
}

/* refs 编译进程并发槽 */
function acquireRefsBuildSlot() {
    if (refsBuildActive < REFS_BUILD_CONCURRENCY) {
        refsBuildActive++;
        return Promise.resolve();
    }
    return new Promise((resolve) => refsBuildQueue.push(resolve));
}

function releaseRefsBuildSlot() {
    const next = refsBuildQueue.shift();
    if (next) next();
    else refsBuildActive--;
}

/* 磁盘文件的语义引用（闭文件；缓存按 mtime，LRU 上限 REFS_DISK_CACHE_MAX） */
async function refsForDiskFile(file) {
    if (!compilerPath) return [];
    /* 同一路径若在编辑器中打开，用内存文本（未保存内容） */
    for (const [uri, doc] of documents) {
        if (doc.filePath === file) {
            const refs = await documentRefsFor(uri);
            return refs ?? [];
        }
    }
    let mtime = 0;
    try { mtime = statSync(file).mtimeMs; } catch { return []; }
    const cached = refsDiskCache.get(file);
    if (cached && cached.mtime === mtime) {
        /* 命中也刷新 LRU 顺序 */
        refsDiskCache.delete(file);
        refsDiskCache.set(file, cached);
        return cached.refs;
    }
    /* 同一文件的并发请求共用一个编译器进程 */
    const building = refsDiskBuilding.get(file);
    if (building) return building.promise;
    const promise = (async () => {
        await acquireRefsBuildSlot();
        try {
            /* 等槽期间别的请求可能已写入缓存 */
            const again = refsDiskCache.get(file);
            if (again && again.mtime === mtime) return again.refs;
            const text = readFileSync(file, "utf8");
            refsBuildCount++;
            refsDiskBuildCount++;
            const result = await compilerApi.runRefsJson(compilerPath, file, null, {
                fromDisk: true,
                /* 只导出本文件引用；stdin 额外输入只用于声明定位
                 * 不带该开关时一次调用会把整棵标准库的引用都带回来（约 4 MB） */
                extraArgs: [...compilerArgs, "--refs-doc-only"],
                extraInputs: refsExtraInputsFor(file, text),
            });
            const refs = result.ok ? result.refs : [];
            const calls = result.ok && Array.isArray(result.calls) ? result.calls : [];
            refsDiskCache.set(file, { mtime, refs, calls });
            while (refsDiskCache.size > REFS_DISK_CACHE_MAX) {
                refsDiskCache.delete(refsDiskCache.keys().next().value);
            }
            return refs;
        } catch (err) {
            log("disk refs failed:", file, err?.message ?? err);
            return [];
        } finally {
            releaseRefsBuildSlot();
        }
    })();
    refsDiskBuilding.set(file, { mtime, promise });
    promise.finally(() => {
        const current = refsDiskBuilding.get(file);
        if (current && current.promise === promise) refsDiskBuilding.delete(file);
    });
    return promise;
}

/* 收集同一「声明身份」的全部位置：当前文档 + 工作区文件（含声明位置） */
async function collectIdentityRefs(hitRef, currentRefs, doc, uri) {
    const identity = refIdentity(hitRef);
    const out = [];
    const seen = new Set();
    const push = (locUri, range) => {
        const key = `${locUri}|${range.start.line}:${range.start.character}`;
        if (seen.has(key)) return;
        seen.add(key);
        out.push({ uri: locUri, range });
    };
    const declUri = refDeclUri(hitRef, doc, uri);
    if (declUri) push(declUri, refDeclRange(hitRef));
    for (const r of currentRefs ?? []) if (refIdentity(r) === identity) push(uri, refRange(r));
/* 直接扫工作区目录（而非缓存索引）：重命名/引用是显式操作，需覆盖索引建立后新建的文件 */
    const files = collectWorkspaceFiles();
    let scanned = 0;
    for (const file of files) {
        if (scanned >= WS_MAX_REF_FILES) break;
        if (doc?.filePath && file === doc.filePath) continue;
        let text = null;
        for (const d of documents.values()) if (d.filePath === file) { text = d.text; break; }
        if (text === null) {
            try { text = readFileSync(file, "utf8"); } catch { continue; }
        }
        if (!String(text).includes(hitRef.name)) continue;
        scanned++;
        for (const r of await refsForDiskFile(file)) {
            if (refIdentity(r) === identity) push(pathToFileURL(file).href, refRange(r));
        }
    }
    return out;
}

/* 当前文档的语义引用（`--refs-json`；带工作区/标准库 --lib 以解析 import）
 * 同一文本的并发请求合并：代码镜头 resolve 会同时问同一文档 */
async function documentRefsFor(uri) {
    const doc = documents.get(uri);
    if (!doc || !compilerPath || !doc.filePath) return null;
    const cached = refsCache.get(uri);
    if (cached && cached.text === doc.text) return cached.refs;
    const building = refsDocBuilding.get(uri);
    if (building && building.text === doc.text) return building.promise;
    const promise = (async () => {
        await acquireRefsBuildSlot();
        try {
            const extraInputs = refsExtraInputsFor(doc.filePath, doc.text);
            refsBuildCount++;
            refsDocBuildCount++;
            const result = await compilerApi.runRefsJson(compilerPath, doc.filePath, doc.text, {
                /* `--refs-doc-only`：额外输入（工作区/随附 stdlib）只用于把声明位置解析到源码，
                 * 不把它们的引用也导出 —— payload 从 ~0.9 MB 降到几百字节 */
                extraArgs: [...compilerArgs, "--refs-doc-only"],
                extraInputs,
            });
            if (!result.ok)
                log("refs-json 未成功：", (result.stderr || result.error || "unknown").toString().trim().split("\n")[0]);
            const refs = result.ok ? result.refs : [];
            const calls = result.ok && Array.isArray(result.calls) ? result.calls : [];
            refsCache.set(uri, { text: doc.text, refs, calls });
            return refs;
        } catch (err) {
            log("refs-json failed:", err?.message ?? err);
            return null;
        } finally {
            releaseRefsBuildSlot();
        }
    })();
    refsDocBuilding.set(uri, { text: doc.text, promise });
    promise.finally(() => {
        const current = refsDocBuilding.get(uri);
        if (current && current.promise === promise) refsDocBuilding.delete(uri);
    });
    return promise;
}

/* 光标落在哪条引用的标识符范围内 */
function refAtPosition(refs, position) {
    if (!refs || !position) return null;
    for (const r of refs) {
        if (Number(r.line) !== Number(position.line)) continue;
        const col = Number(r.col) || 0;
        const len = String(r.name ?? "").length;
        if (position.character >= col && position.character < col + len) return r;
    }
    return null;
}

function refIdentity(r) {
    return `${r.declFile}|${r.declLine}|${r.declCol}|${r.name}`;
}

/* 声明位置的 URI：当前文档用自身 uri，其它源码文件转 file: URI；非源码（.o/.lib）返回 null */
function refDeclUri(r, doc, uri) {
    const file = r.declFile ? String(r.declFile) : "";
    if (!file) return null;
    if (doc?.filePath && file === doc.filePath) return uri;
    if (!/\.(mortise|mor)$/.test(file)) return null;
    return pathToFileURL(file).href;
}

function refRange(r) {
    const line = Number(r.line) || 0;
    const col = Number(r.col) || 0;
    return { start: { line, character: col }, end: { line, character: col + String(r.name ?? "").length } };
}

function refDeclRange(r) {
    const line = Number(r.declLine) || 0;
    const col = Number(r.declCol) || 0;
    return { start: { line, character: col }, end: { line, character: col + String(r.name ?? "").length } };
}

/* 字符偏移 → LSP 位置（行/UTF-16 列） */
function offsetToPosition(text, offset) {
    const before = text.slice(0, Math.max(0, offset));
    const line = before.split("\n").length - 1;
    const lastNl = before.lastIndexOf("\n");
    return { line, character: offset - (lastNl + 1) };
}

function escapeRegExp(s) {
    return String(s).replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

/* 当前文档里某个标识符的全部词法出现位置（注释/字符串内容先抹掉，位置不变） */
function identifierOccurrences(text, name) {
    if (!name) return [];
    const code = blankOutLiterals(text);
    const re = new RegExp(`\\b${escapeRegExp(name)}\\b`, "g");
    const out = [];
    let m;
    while ((m = re.exec(code)) !== null) {
        const start = offsetToPosition(text, m.index);
        const end = offsetToPosition(text, m.index + name.length);
        out.push({ start, end });
        if (m.index === re.lastIndex) re.lastIndex++;   /* 防零宽匹配死循环 */
    }
    return out;
}

function symbolRange(sym) {
    const start = { line: Number(sym.line) || 0, character: Number(sym.col) || 0 };
    const end = { line: start.line, character: start.character + String(sym.name ?? "").length };
    return { start, end };
}

function symbolLocation(sym, uri) {
    return { uri, range: symbolRange(sym) };
}

function wordRangeAt(doc, offset) {
    const text = doc.text;
    const isWord = (ch) => /[A-Za-z0-9_]/.test(ch ?? "");
    let start = offset;
    while (start > 0 && isWord(text[start - 1])) start--;
    let end = offset;
    while (end < text.length && isWord(text[end])) end++;
    if (start === end) return null;
    return { start: offsetToPosition(text, start), end: offsetToPosition(text, end), name: text.slice(start, end) };
}

/* 标准库根（--stdlib 要传的那一层）：initialize 的 stdlibDir → $MORTISE_STDLIB →
 * 编译器上两级 → 工作区根下的 stdlib → 本文件所在扩展目录的上两级（与 src/stdlib.js 同序）
 * 迁移后标准库根是 stdlib/mortise（分层，根下只有子目录），传 stdlib 会让 --stdlib
 * 把仓库里其它 .mortise 也当成标准库收录 */
function inferStdlibDir() {
    const candidates = [];
    const configured = initOptions.stdlibDir ? String(initOptions.stdlibDir) : "";
    if (configured) candidates.push(configured);
    if (process.env.MORTISE_STDLIB) candidates.push(String(process.env.MORTISE_STDLIB));
    if (compilerPath) candidates.push(resolve(dirname(compilerPath), "..", "..", "stdlib"));
    for (const folder of workspaceFolders ?? []) {
        const fsPath = folderUriToPath(folder?.uri);
        if (fsPath) candidates.push(resolve(fsPath, "stdlib"));
    }
    candidates.push(resolve(extensionRootGuess(), "..", "stdlib"));
    for (const c of candidates) {
        const dir = normalizeStdlibRoot(c);
        if (dir) return dir;
    }
    return null;
}

/* 归一到标准库根 stdlib/mortise：
 *   <仓库根>/stdlib/mortise · <仓库根>/stdlib · <仓库根> · 迁移前的 .../mortise/lang
 * 判定用 src/stdlib.js 的 isStdlibDir（递归探测） */
function normalizeStdlibRoot(candidate) {
    if (!candidate) return null;
    const base = resolve(String(candidate));
    try {
        if (pathBaseOf(base) === "lang" && pathBaseOf(dirname(base)) === "mortise" && isStdlibDir(dirname(base))) {
            return dirname(base);
        }
        const nested = join(base, "stdlib", "mortise");
        if (isStdlibDir(nested)) return nested;
        if (isStdlibDir(join(base, "mortise"))) return join(base, "mortise");
        if (isStdlibDir(base)) return base;
    } catch { /* ignore */ }
    return null;
}

function pathBaseOf(p) {
    return String(p).split(/[\\/]/).pop();
}

/* 本文件所在位置：<ext>/src/lsp/server.js → <ext>（本文件是 CJS，用 __dirname） */
function extensionRootGuess() {
    return resolve(__dirname, "..", "..");
}

/* 工作区 folder 的 uri → 本地路径（file:// 才处理） */
function folderUriToPath(uri) {
    const text = String(uri ?? "");
    if (!text.startsWith("file://")) return "";
    try { return decodeURIComponent(text.slice("file://".length)); } catch { return ""; }
}

/* 递归列出一个目录下的 .mortise / .mor（stdlib 用；规模很小，不做深度上限） */
function listSourceFiles(dir) {
    const out = [];
    let entries;
    try {
        entries = readdirSync(dir, { withFileTypes: true });
    } catch {
        return out;
    }
    for (const ent of entries) {
        /* 跳过点文件/点目录：编辑器把未保存缓冲区写成 `.mortise-check-<stem>-<seq>.mortise`
         * （内容 = 某个库源码的**副本**）；把它们当库源码收录时，同一批声明会以两个文件的形式
         * 进入单元 ⇒ `duplicate declaration of class 'Iterable' in namespace 'iterable'`
         * 正常源文件不会以点开头，隐藏项一律跳过 */
        if (ent.name.startsWith(".")) continue;
        const full = join(dir, ent.name);
        if (ent.isDirectory()) out.push(...listSourceFiles(full));
        else if (ent.isFile() && [".mortise", ".mor"].includes(extname(ent.name))) out.push(full);
    }
    return out;
}

/* import 路径补全的候选命名空间：随附 stdlib（递归）+ 工作区源码里的 `package X;` + `namespace Y;`
 * 只读文本、不做编译；缓存到工作区索引失效 */
function collectNamespacePaths() {
    if (nsPathsCache) return nsPathsCache;
    const out = new Set();
    const addFromFile = (file) => {
        let text;
        try {
            text = readFileSync(file, "utf8");
        } catch {
            return;
        }
        const pkg = /^[ \t]*package[ \t]+([A-Za-z0-9_.]+)[ \t]*;/m.exec(text);
        const ns = /^[ \t]*(?:library[ \t]+)?namespace[ \t]+([A-Za-z0-9_]+)[ \t]*;/m.exec(text);
        if (pkg && ns) out.add(`${pkg[1]}.${ns[1]}`);
    };
    const stdlib = inferStdlibDir();
    if (stdlib) for (const file of listSourceFiles(stdlib)) addFromFile(file);
    for (const file of collectWorkspaceFiles()) addFromFile(file);
    nsPathsCache = [...out].sort();
    return nsPathsCache;
}

/* 工作区里「库单元」候选：文本含 `library namespace`（避免把可执行单元也编成 .lib） */
function collectLibraryCandidateFiles() {
    const out = [];
    for (const file of collectWorkspaceFiles()) {
        try {
            const text = readFileSync(file, "utf8");
            if (/^[ \t]*library[ \t]+namespace\b/m.test(text)) out.push(file);
        } catch {
            /* 读不到就跳过 */
        }
    }
    return out;
}

/* ---------- 诊断/检查的编译输入：**源码**，不再预编译 .lib ---------- */

/*
 * 编译输入用源码，不预编译 .lib
 *
 * .lib 是编译产物元数据，与源码不等价，产生三类假报错：
 *   1 元数据不带泛型参数表：List<s64> 报 cannot instantiate generic class 'List'
 *     （examples/stats.mortise 实测 5 条）
 *   2 元数据的 dep 行会被传递加载：检查 util/iterable.mortise 时传入 collection.o（它 dep iterable），
 *     iterable 的声明同时来自源文件与元数据 → duplicate declaration of class 'Iterable'
 *   3 预编译失败被静默跳过 → cannot resolve import，同样为假报错
 *
 * 现状与命令行一致：标准库整棵用 --stdlib 收录源码；工作区跨目录库单元按当前文档的
 * import 闭包作为额外输入
 */

/* 源文件的库规范路径（package X; + library namespace Y; → X.Y）；非库单元返回 null */
function sourceLibraryPath(text) {
    const src = String(text ?? "");
    const pkg = /^[ \t]*package[ \t]+([A-Za-z0-9_.]+)[ \t]*;/m.exec(src);
    const ns = /^[ \t]*library[ \t]+namespace[ \t]+([A-Za-z0-9_]+)[ \t]*;/m.exec(src);
    return pkg && ns ? `${pkg[1]}.${ns[1]}` : null;
}

/* 库规范路径 → 源文件：随附 stdlib（递归）+ 工作区库单元，只读文本、不编译
 *
 * 每次重建，不做缓存：实测约 3 ms（32 个库单元 + 31 个 stdlib 文件），
 * 单次诊断本身约 80 ms；缓存需维护 didChange / didSave / didOpen / watched / rename 失效，
 * 且拆分库单元在客户端未打开分片时缓存少一个分片 → undefined function 假报错 */
function librarySourceIndex() {
    const byPath = new Map();
    const add = (file) => {
        let text;
        try { text = readFileSync(file, "utf8"); } catch { return; }
        const path = sourceLibraryPath(text);
        if (!path) return;
        /* 一个库单元可以拆在多个文件里（同一个 library namespace，编译器允许
         * `--obj a.mortise b.mortise -o lib.o`）⇒ 一个路径要能对应多个源文件 */
        const list = byPath.get(path);
        if (list) { if (!list.includes(file)) list.push(file); }
        else byPath.set(path, [file]);
    };
    const stdlib = inferStdlibDir();
    if (stdlib) for (const file of listSourceFiles(stdlib)) add(file);
    for (const file of collectLibraryCandidateFiles()) add(file);
    return byPath;
}

/* 源文件里 import 的库路径（`import a.b.c::x;` → `a.b.c`，`import a.b.*;` → `a.b`） */
function importedLibraryPaths(text) {
    const out = [];
    for (const m of String(text ?? "").matchAll(/^[ \t]*import[ \t]+([A-Za-z0-9_$.]+)/gm))
        out.push(m[1].split("::")[0].replace(/\.\*\*?$/, ""));
    return out;
}

/* 库路径 → 提供它的源文件：与编译器同款**最长前缀**匹配（`import a.b.c.d` 可能由 `a.b.c` 提供） */
function sourceFilesForLibraryPath(path, byPath) {
    const parts = String(path ?? "").split(".").filter(Boolean);
    for (let cut = parts.length; cut >= 1; cut--) {
        const hit = byPath.get(parts.slice(0, cut).join("."));
        if (hit && hit.length) return hit;
    }
    return [];
}

/* 额外源码输入的上限：编译器显式输入上限 64（--stdlib 已占 31 左右） */
const MAX_LIBRARY_SOURCE_INPUTS = 24;

/* 当前文档 import 闭包里需要作为**源码输入**的库单元：
 * 随附 stdlib 已由 `--stdlib` 整棵收录（stdlibCovered）时不再重复传；当前文档自身排除
 * （它由缓冲区快照代表） */
function librarySourceInputs(file, text, stdlibCovered) {
    const byPath = librarySourceIndex();
    const out = [];
    const seen = new Set();
    const queue = [{ text: String(text ?? ""), file }];
    while (queue.length && out.length < MAX_LIBRARY_SOURCE_INPUTS) {
        const current = queue.shift();
        for (const path of importedLibraryPaths(current.text)) {
            for (const hit of sourceFilesForLibraryPath(path, byPath)) {
                if (!hit || seen.has(hit) || hit === file) continue;
                seen.add(hit);
                if (stdlibCovered && isUnderStdlib(hit)) continue;   /* --stdlib 已收录 */
                out.push(hit);
                if (out.length >= MAX_LIBRARY_SOURCE_INPUTS) break;
                try { queue.push({ text: readFileSync(hit, "utf8"), file: hit }); } catch { /* 读不到就跳过 */ }
            }
            if (out.length >= MAX_LIBRARY_SOURCE_INPUTS) break;
        }
    }
    return out;
}

/* 一次检查要传给编译器的完整参数（不含输入文件本身）：
 * 用户参数 + `--stdlib <目录>`（用户没显式给 `--stdlib` / `--no-stdlib` 时）+ 文档需要的
 * **工作区库源码**；快照替代的原文件的 `--stdlib-exclude` 由 compiler.js 的
 * runBufferCompiler 自动追加（编辑标准库源码时不会重复声明） */
function checkArgsFor(file, text) {
    const args = [...compilerArgs];
    const hasStdlib = args.some((arg) => String(arg) === "--stdlib" || String(arg).startsWith("--stdlib="));
    const noStdlib = args.some((arg) => String(arg) === "--no-stdlib");
    const stdlib = hasStdlib || noStdlib ? null : inferStdlibDir();
    if (stdlib) args.push("--stdlib", stdlib);
    if (/^[ \t]*import[ \t]+/m.test(String(text ?? ""))) {
/* 显式 --stdlib / --no-stdlib 时标准库源码由用户决定；随附 stdlib 已整棵收录 ⇒ 都不再补 */
        args.push(...librarySourceInputs(file, text, hasStdlib || noStdlib || Boolean(stdlib)));
    }
    return args;
}

/* 工作区 .mortise / .mor 文件扫描（跳过构建产物目录；有数量/大小上限） */
function collectWorkspaceFiles() {
    const files = [];
    const walk = (dir, depth) => {
        if (files.length >= WS_MAX_FILES || depth > WS_MAX_DEPTH) return;
        let entries;
        try {
            entries = readdirSync(dir, { withFileTypes: true });
        } catch {
            return;
        }
        for (const ent of entries) {
            if (files.length >= WS_MAX_FILES) return;
            if (ent.name.startsWith(".")) continue;
            const full = join(dir, ent.name);
            if (ent.isDirectory()) {
                if (WORKSPACE_SKIP_DIRS.has(ent.name)) continue;
                walk(full, depth + 1);
            } else if (ent.isFile()) {
                const ext = extname(ent.name);
                if (ext !== ".mortise" && ext !== ".mor") continue;
                try {
                    if (statSync(full).size > WS_MAX_BYTES) continue;
                } catch {
                    continue;
                }
                files.push(full);
            }
        }
    };
    for (const root of workspaceFolders) walk(root, 0);
    return files;
}

/* 构建工作区符号索引：文件名 → symbols-json（只解析语法，不运行 sema） */
function buildWorkspaceIndex() {
    if (workspaceIndex.built) return Promise.resolve(workspaceIndex);
    if (workspaceIndex.building) return workspaceIndex.building;
    workspaceIndex.building = (async () => {
/* 先挂起一次再返回：空工作区或没有编译器时本函数没有其它 await，
 * 会同步跑完并把 workspaceIndex.building 置回 null，调用方拿到 null，随后的补全取不到索引
 * 挂起一次保证先返回 building 这个 promise */
        await Promise.resolve();
        const byName = new Map();
        const filesText = new Map();
        const namespacesByFile = new Map();
        if (compilerPath) {
            const files = collectWorkspaceFiles();
            for (const file of files) {
                const uri = pathToFileURL(file).href;
                const doc = documents.get(uri);
                let text;
                if (doc) text = doc.text;
                else {
                    try { text = readFileSync(file, "utf8"); } catch { continue; }
                }
                filesText.set(file, text);
                try {
                    const result = await compilerApi.runSymbolsJson(compilerPath, file, text);
                    if (!result.ok) { log("workspace symbols skip:", file, result.error ?? ""); continue; }
                    if (Array.isArray(result.namespaces) && result.namespaces.length)
                        namespacesByFile.set(file, result.namespaces);
                    for (const sym of result.symbols) {
                        if (!sym?.name) continue;
                        if (!byName.has(sym.name)) byName.set(sym.name, []);
                        byName.get(sym.name).push({ ...sym, file, uri });
                    }
                } catch (err) {
                    log("workspace symbols failed:", file, err?.message ?? err);
                }
            }
        }
        workspaceIndex = { built: true, building: null, byName, files: filesText, namespacesByFile };
        log("workspace index:", workspaceIndex.byName.size, "names");
        return workspaceIndex;
    })();
    return workspaceIndex.building;
}

/* 构建标准库符号索引（补全用）：从 inferStdlibDir() 递归列 .mortise/.mor，逐文件跑
 * --symbols-json，只收顶层声明；惰性构建、内存缓存；单文件失败记日志并跳过
 *
 * 单独一份索引：buildWorkspaceIndex() 只扫 workspaceFolders 且有 WS_MAX_FILES 上限，
 * 新工程里标准库不在扫描范围，仓库当工作区时预算又被 compiler/tests 耗尽
 * 实测 56 个文件、758 个顶层声明约 120 ms，首请求付一次 */
function buildStdlibSymbolIndex() {
    if (stdlibIndex.built) return Promise.resolve(stdlibIndex);
    if (stdlibIndex.building) return stdlibIndex.building;
    stdlibIndex.building = (async () => {
        /* 同 buildWorkspaceIndex：无编译器 / 标准库为空时没有 await，需先挂起一次再让外面取 promise */
        await Promise.resolve();
        const byName = new Map();
        const files = new Set();
        try {
            if (compilerPath) {
                const stdlib = inferStdlibDir();
                if (stdlib) {
                    for (const file of listSourceFiles(stdlib)) {
                        if (files.size >= STDLIB_MAX_FILES) break;
                        const uri = pathToFileURL(file).href;
                        const doc = documents.get(uri);
                        let text;
                        if (doc) text = doc.text;
                        else {
                            try { text = readFileSync(file, "utf8"); } catch { continue; }
                        }
                        try {
                            const result = await compilerApi.runSymbolsJson(compilerPath, file, text);
                            if (!result.ok) { log("stdlib symbols skip:", file, result.error ?? ""); continue; }
                            for (const sym of result.symbols ?? []) {
                                if (!sym?.name || sym.container) continue;
                                if (!STDLIB_DECL_KINDS.has(sym.kind)) continue;
                                if (!byName.has(sym.name)) byName.set(sym.name, []);
                                byName.get(sym.name).push({ ...sym, file });
                            }
                            files.add(file);
                        } catch (err) {
                            log("stdlib symbols failed:", file, err?.message ?? err);
                        }
                    }
                }
            }
        } catch (err) {
/* 索引构建异常：保留已收符号，下次失效再重建 */
            log("stdlib index build failed:", err?.message ?? err);
        }
        stdlibIndex = { built: true, building: null, byName, files };
        log("stdlib index:", byName.size, "names from", files.size, "files");
        return stdlibIndex;
    })();
    return stdlibIndex.building;
}

/* 失效标准库符号索引：配置变更 / 工作区文件变化 / 重命名 / 编辑标准库源码时调用 */
function resetStdlibIndex() {
    stdlibIndex = { built: false, building: null, byName: new Map(), files: new Set() };
}

/* 光标下标识符的符号悬停（本地文档的声明级符号；关键字/类型仍走 keywords.js） */
async function symbolHoverFor(uri, word) {
    const symbols = await documentSymbolsFor(uri);
    if (!symbols) return null;
    let sym = symbols.find((s) => s.name === word);
    if (!sym && workspaceIndex.built) {
        const remote = workspaceIndex.byName.get(word);
        if (remote && remote.length) sym = remote[0];
    }
    if (!sym) return null;
    const kindText = sym.kind + (sym.container ? ` · ${sym.container}` : "");
    return [
        `**\`${sym.name}\`** —— ${kindText}`,
        "",
        sym.detail ? `\`${sym.detail}\`` : "",
        sym.file ? `声明：\`${sym.file}:${Number(sym.line) + 1}\`` : "",
    ].filter((x, i) => x !== "" || i === 1).join("\n");
}

/* 当前文档的词法 token（`--tokens-json`） */
async function documentTokensFor(uri) {
    const doc = documents.get(uri);
    if (!doc || !compilerPath || !doc.filePath) return null;
    const cached = tokensCache.get(uri);
    if (cached && cached.text === doc.text) return cached.tokens;
    try {
        const result = await compilerApi.runTokensJson(compilerPath, doc.filePath, doc.text);
        const tokens = result.ok ? result.tokens : [];
        tokensCache.set(uri, { text: doc.text, tokens });
        return tokens;
    } catch (err) {
        log("tokens-json failed:", err?.message ?? err);
        return null;
    }
}

/* 语义 token 类型：词法 kind + 当前文档符号表（类/函数/字段…）+ 关键字/类型表 */
function semanticTypeOf(token, symbolKindByName) {
    const kind = String(token.kind ?? "");
    const text = String(token.text ?? "");
    if (kind === "keyword") return "keyword";
    if (kind === "int" || kind === "float") return "number";
    if (kind === "string" || kind === "char") return "string";
    if (kind === "punct") return OPERATOR_TEXTS.has(text) ? "operator" : null;
    if (kind === "ident") {
        if (TYPE_NAME_SET.has(text)) return "type";
        const sk = symbolKindByName.get(text);
        if (sk && SYMBOL_TO_SEMANTIC[sk]) return SYMBOL_TO_SEMANTIC[sk];
        if (contextualOf(text) || keywordOf(text)) return "keyword";
        return "variable";
    }
    return null;
}

/* 语义高亮数据（full/delta 共用）：返回相对编码的 u32 序列 */
async function computeSemanticTokensData(uri) {
    const doc = documents.get(uri);
    if (!doc) return [];
    const tokens = await documentTokensFor(uri);
    if (!tokens) return [];
    const symbols = (await documentSymbolsFor(uri)) ?? [];
    const symbolKindByName = new Map();
    for (const sym of symbols) if (sym?.name && !symbolKindByName.has(sym.name)) symbolKindByName.set(sym.name, sym.kind);
    /* 引用种类（refs-json）精确化使用处的语义类型：泛型类型参数→type、字段→property 等 */
    const REF_TO_SEMANTIC = {
        var: "variable", param: "variable", field: "property", method: "method",
        function: "function", class: "class", interface: "interface", enum: "enum",
        enumConstant: "enumMember", typeParam: "type",
    };
    const refKindAt = new Map();
    for (const r of (await documentRefsFor(uri)) ?? []) {
        const rk = REF_TO_SEMANTIC[r.kind];
        if (rk) refKindAt.set(`${Number(r.line)}:${Number(r.col)}`, rk);
    }
    const data = [];
    let prevLine = 0, prevCol = 0;
    for (const t of tokens) {
        const line = Number(t.line) || 0;
        const col = Number(t.col) || 0;
        const st = (String(t.kind) === "ident" ? refKindAt.get(`${line}:${col}`) : null)
                ?? semanticTypeOf(t, symbolKindByName);
        if (!st) continue;
        const length = Math.max(1, String(t.text ?? "").length);
        const deltaLine = line - prevLine;
        const deltaStart = deltaLine === 0 ? col - prevCol : col;
        data.push(deltaLine, deltaStart, length, SEM_TYPE_INDEX[st], 0);
        prevLine = line;
        prevCol = col;
    }
    return data;
}

/* 语义高亮缓存（uri → {text, data, resultId}）：full/delta 共用；text 相同即复用 */
const semanticCache = new Map();
let semanticResultSeq = 0;

async function handleSemanticTokensFull(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, { data: [], resultId: "" });
    const data = await computeSemanticTokensData(uri);
    const resultId = String(++semanticResultSeq);
    semanticCache.set(uri, { text: doc.text, data, resultId });
    return respond(id, { data, resultId });
}

/* semanticTokens/full/delta：无变化返回 null；有变化返回单个 5 元组对齐的 edit
 * 缓存缺失或 previousResultId 不匹配时按规范返回完整 SemanticTokens */
async function handleSemanticTokensFullDelta(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const prevId = String(params?.previousResultId ?? "");
    const cached = semanticCache.get(uri);
    if (cached && cached.text === doc.text) {
        if (cached.resultId === prevId) return respond(id, null);
        return respond(id, { resultId: cached.resultId, data: cached.data });
    }
    const data = await computeSemanticTokensData(uri);
    const resultId = String(++semanticResultSeq);
    const prev = cached && cached.resultId === prevId ? cached.data : null;
    semanticCache.set(uri, { text: doc.text, data, resultId });
    if (!prev) return respond(id, { resultId, data });
    let prefix = 0;
    const max = Math.min(prev.length, data.length);
    while (prefix + 5 <= max &&
           prev[prefix] === data[prefix] && prev[prefix + 1] === data[prefix + 1] &&
           prev[prefix + 2] === data[prefix + 2] && prev[prefix + 3] === data[prefix + 3] &&
           prev[prefix + 4] === data[prefix + 4]) prefix += 5;
    let suffix = 0;
    while (suffix + 5 <= max - prefix &&
           prev[prev.length - 5 - suffix] === data[data.length - 5 - suffix] &&
           prev[prev.length - 4 - suffix] === data[data.length - 4 - suffix] &&
           prev[prev.length - 3 - suffix] === data[data.length - 3 - suffix] &&
           prev[prev.length - 2 - suffix] === data[data.length - 2 - suffix] &&
           prev[prev.length - 1 - suffix] === data[data.length - 1 - suffix]) suffix += 5;
    const deleteCount = prev.length - prefix - suffix;
    const insert = data.slice(prefix, data.length - suffix);
    return respond(id, { resultId, edits: [{ start: prefix, deleteCount, data: insert }] });
}

/* 编译器内建函数（无需 import）：hover / 补全数据
 * 与 compiler/src/sema.c 的 `sys::` / `memory::` 内建表对应；签名与说明保持简短
 * 与 idea-mortise 的 MortiseBuiltins 同名同签名（MortiseBuiltinsTest 双向核对） */
const BUILTIN_NS_FUNCS = {
    memory: {
        alloc: { sig: "alloc(s64 size) → void*", desc: "分配 size 字节，失败返回 null（规范 §10.3）" },
        free: { sig: "free(void* p)", desc: "释放 alloc / realloc 得到的块；free(null) 为空操作" },
        realloc: { sig: "realloc(void* p, s64 size) → void*", desc: "扩缩块；p 为 null 等同 alloc，size 为 0 等同 free" },
    },
    sys: {
        write: { sig: "write(s32 fd, char[] data[, s32 n]) → ssize", desc: "Linux write(2)；省略长度时取数组头" },
        read: { sig: "read(s32 fd, char[] buf[, s32 n]) → ssize", desc: "Linux read(2)；返回字节数，0 为 EOF" },
        out: { sig: "out(char[] data[, s32 n]) → ssize", desc: "追加到运行时输出缓冲，满 64 KiB 或 flush 时写出" },
        flush: { sig: "flush()", desc: "立即写出运行时输出缓冲" },
        open: { sig: "open(char[] path, s32 flags) → s32", desc: "Linux open(2)；path 须 NUL 结尾，失败返回负 errno" },
        close: { sig: "close(s32 fd) → s32", desc: "Linux close(2)" },
        unlink: { sig: "unlink(char[] path) → s32", desc: "Linux unlink(2)，删除文件" },
        rename: { sig: "rename(char[] old, char[] new) → s32", desc: "Linux rename(2)" },
        lseek: { sig: "lseek(s32 fd, s64 off, s32 whence) → s64", desc: "Linux lseek(2)；whence 0 / 1 / 2 为 SET / CUR / END" },
        mkdir: { sig: "mkdir(char[] path, s32 mode) → s32", desc: "Linux mkdir(2)；mode 如 0755" },
        rmdir: { sig: "rmdir(char[] path) → s32", desc: "Linux rmdir(2)" },
        getdents: { sig: "getdents(s32 fd, char[] buf) → ssize", desc: "Linux getdents64(2)；缓冲长度取数组头" },
        getpid: { sig: "getpid() → s32", desc: "当前进程 pid" },
        getenv: { sig: "getenv(char[] name) → char*", desc: "环境变量的值（等号之后），未设置返回 null" },
        time: { sig: "time() → s64", desc: "Unix 时间戳（秒）" },
        timeMs: { sig: "timeMs() → s64", desc: "Unix 时间戳（毫秒）" },
        sleepMs: { sig: "sleepMs(s32 ms) → s32", desc: "睡眠毫秒" },
        atomicAdd: { sig: "atomicAdd(s64* p, s64 v) → s64", desc: "原子加，返回旧值" },
        atomicSub: { sig: "atomicSub(s64* p, s64 v) → s64", desc: "原子减，返回旧值" },
        atomicAnd: { sig: "atomicAnd(s64* p, s64 v) → s64", desc: "原子按位与，返回旧值" },
        atomicOr: { sig: "atomicOr(s64* p, s64 v) → s64", desc: "原子按位或，返回旧值" },
        atomicXor: { sig: "atomicXor(s64* p, s64 v) → s64", desc: "原子按位异或，返回旧值" },
        atomicXchg: { sig: "atomicXchg(s64* p, s64 v) → s64", desc: "原子交换，返回旧值" },
        atomicCas: { sig: "atomicCas(s64* p, s64 expect, s64 v) → bool", desc: "原子比较交换，返回是否成功" },
        atomicLoad: { sig: "atomicLoad(s64* p) → s64", desc: "原子读" },
        atomicStore: { sig: "atomicStore(s64* p, s64 v)", desc: "原子写" },
        atomicFence: { sig: "atomicFence()", desc: "全屏障（mfence）" },
        spawnThread: { sig: "spawnThread(入口函数) → s32", desc: "在 4 槽静态池里启动线程（原型 / 回归用）" },
        joinThread: { sig: "joinThread(s32 id) → s32", desc: "等待静态池线程结束" },
        threadYield: { sig: "threadYield() → s32", desc: "让出时间片" },
        spawnThreadArg: { sig: "spawnThreadArg(入口函数, ThreadSafe arg[, usize stackSize]) → usize", desc: "动态线程；返回句柄，0 为失败" },
        joinThreadArg: { sig: "joinThreadArg(usize handle) → s32", desc: "等待动态线程结束并释放栈" },
        coCreate: { sig: "coCreate(入口函数, ThreadSafe arg[, usize stackSize]) → usize", desc: "栈式协程；返回句柄" },
        coResume: { sig: "coResume(usize handle) → s32", desc: "切到协程，直到它 yield 或结束" },
        coYield: { sig: "coYield() → s32", desc: "让回主上下文" },
        coFree: { sig: "coFree(usize handle)", desc: "释放协程栈" },
        futexWait: { sig: "futexWait(s32* p, s32 expected) → s32", desc: "futex 等待；指针处的值等于 expected 时睡眠" },
        futexWaitTimeout: { sig: "futexWaitTimeout(s32* p, s32 expected, s32 ms) → s32", desc: "带超时的 futex 等待（毫秒）" },
        futexWake: { sig: "futexWake(s32* p, s32 n) → s32", desc: "唤醒至多 n 个等待者" },
    },
};

/* `ns::name` 的命名空间内建查询：返回 {ns, name, entry} 或 null */
function builtinOfQualified(ns, name) {
    const table = BUILTIN_NS_FUNCS[ns];
    if (!table || !name) return null;
    const entry = table[name];
    return entry ? { ns, name, entry } : null;
}

/* 行内提示：
 *  - keywordNames（initializationOptions.inlayHints.keywordNames）：关键字后显示中文名；
 *  - parameterNames（inlayHints.parameterNames）：调用点每个实参前显示「形参名:」 */
async function handleInlayHint(id, params) {
    if (!inlayKeywordNames && !inlayParamNames && !inlayReferenceCounts) return respond(id, []);
    const uri = params?.textDocument?.uri;
    const range = params?.range;
    const hints = [];
    const inRange = (line) => {
        if (!range) return true;
        return line >= Number(range.start?.line ?? 0) && line <= Number(range.end?.line ?? line);
    };
    if (inlayKeywordNames) {
        const tokens = await documentTokensFor(uri);
        for (const t of tokens ?? []) {
            if (String(t.kind) !== "keyword") continue;
            const entry = keywordOf(String(t.text ?? ""));
            if (!entry) continue;
            const line = Number(t.line) || 0;
            if (!inRange(line)) continue;
            hints.push({
                position: { line, character: (Number(t.col) || 0) + String(t.text ?? "").length },
                label: entry.name,
                kind: 1,             /* InlayHintKind.Type */
                paddingLeft: true,
            });
        }
    }
    if (inlayParamNames) {
        const doc = documents.get(uri);
        const symbols = await documentSymbolsFor(uri);
        if (doc && Array.isArray(symbols)) {
            const functions = [];
            for (const sym of symbols) {
                if (!sym || !sym.name) continue;
                if (sym.kind !== "function" && sym.kind !== "method" && sym.kind !== "constructor") continue;
                const m = /\(([^)]*)\)/.exec(String(sym.detail ?? ""));
                if (!m || !m[1].trim()) continue;
                const params = m[1].split(",").map((seg) => {
                    const words = String(seg).trim().split(/\s+/);
                    return words[words.length - 1] || "";
                }).filter((n) => /^[A-Za-z_][A-Za-z0-9_]*$/.test(n));
                if (params.length) functions.push({ name: sym.name, params });
            }
            for (const h of parameterHints(doc.text, functions)) {
                const line = Number(h.line) || 0;
                if (!inRange(line)) continue;
                hints.push({ position: { line, character: h.character }, label: h.label, kind: 2, paddingRight: true });
            }
        }
    }
/* 引用数：放在声明签名右侧（行内提示），不发代码镜头
 *
 * 代码镜头在 VS Code / IDEA 里画在行上方；行内提示落在文本流里，且只在可视范围内计算
 * 引用统计要扫工作区 refs，这里按可见行过滤后再逐个查 */
    if (inlayReferenceCounts) {
        const symbols = (await documentSymbolsFor(uri)) ?? [];
        const wanted = symbols.filter((sym) => sym && sym.name && sym.kind in CODE_LENS_KIND && inRange(Number(sym.line) || 0));
        if (wanted.length) {
            let refs = null;
            for (const sym of wanted) {
                const line = Number(sym.line) || 0;
                const col = Number(sym.col) || 0;
                if (refs === null) refs = await allWorkspaceRefs(wanted.map((sym) => sym.name));
                let count = 0;
                for (const entry of refs) {
                    for (const ref of entry.refs ?? []) {
                        if (ref.name !== sym.name) continue;
                        if (Number(ref.declLine) !== line || Number(ref.declCol) !== col) continue;
                        count++;
                    }
                }
                if (count <= 0) continue;
/* 位置：符号名之后（同一行内联）
 * symbols-json 的 col 是声明行起点（实测 class Widget → col 0），需在该行里定位名字：
 * 优先按 detail 里的出现位置；回退到行内首个完整词，再不行用行尾
 * 放错位置会把提示插到 class/返回类型之前（实测） */
                const doc = documents.get(uri);
                const srcLine = doc ? String(doc.text).split("\n")[line] ?? "" : "";
                let at = srcLine.indexOf(String(sym.name));
                if (at < 0) at = Math.max(0, srcLine.length);
                hints.push({
                    position: { line, character: at + String(sym.name).length },
                    label: ` · ${count} 处引用`,
                    kind: 2,
                    paddingLeft: false,
                });
            }
        }
    }
    respond(id, hints);
}

/* 文档格式化（缩进、行内空白、可选折行；字符串与注释内容原样保留） */
function handleFormatting(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const formatted = formatIndentation(doc.text, {
        ...(params?.options ?? {}),
        lineWidth: formatLineWidth,
        alignCaseValues: formatAlignCaseValues,
    });
    if (formatted === doc.text) return respond(id, null);
    const lastLine = doc.text.split("\n").length - 1;
    const lastChar = (doc.text.split("\n")[lastLine] ?? "").length;
    respond(id, [{
        range: {
            start: { line: 0, character: 0 },
            end: { line: lastLine, character: lastChar },
        },
        newText: formatted,
    }]);
}

/* 键入时格式化（onTypeFormatting）：回车后按当前块深度自动缩进新行（`{` 后多一层、
 * `case X:` / `default:` 后多一层），键入 `}` 时回到外层缩进；其它触发字符返回空数组 */
async function handleOnTypeFormatting(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const ch = String(params?.ch ?? "");
    if (ch !== "\n" && ch !== "}") return respond(id, []);
    const lines = doc.text.split("\n");
    if (!lines.length) return respond(id, []);
    const rawLine = Number(params?.position?.line);
    const line = Math.max(0, Math.min(lines.length - 1, Number.isFinite(rawLine) ? rawLine : 0));
    const rawChar = Number(params?.position?.character);
    const char = Math.max(0, Math.min((lines[line] ?? "").length, Number.isFinite(rawChar) ? rawChar : 0));
    const options = params?.options ?? {};
    const tabSize = Number.isInteger(options.tabSize) && options.tabSize > 0 ? options.tabSize : 4;
    const unit = options.insertSpaces === false ? "\t" : " ".repeat(tabSize);
    /* 光标前的块深度（token 已排除字符串/注释里的括号；同一行只算光标之前的花括号） */
    const tokens = await documentTokensFor(uri);
    let depth = 0;
    for (const t of tokens ?? []) {
        const tl = Number(t.line) || 0;
        const col = Number(t.col) || 0;
        if (tl > line || (tl === line && col >= char)) break;
        const text = String(t.text ?? "");
        if (text === "{") depth++;
        else if (text === "}") depth = Math.max(0, depth - 1);
    }
    let extra = 0;
    if (ch === "\n") {
        let prevLine = line - 1;
        while (prevLine >= 0 && (lines[prevLine] ?? "").trim() === "") prevLine--;
        const prev = prevLine >= 0 ? (lines[prevLine] ?? "").trim() : "";
        /* `{` 已经由深度计入；只有 `case X:` / `default:` 的语句体比标签多一层 */
        if (prev === "default:" || /^case\b.*:$/.test(prev)) extra = 1;
    }
    const indent = unit.repeat(depth + extra);
    const leading = ((lines[line] ?? "").match(/^[ \t]*/) ?? [""])[0];
    if (indent === leading) return respond(id, []);
    respond(id, [{
        range: { start: { line, character: 0 }, end: { line, character: leading.length } },
        newText: indent,
    }]);
}

/* 区域格式化：把请求范围**扩展到整行**，按文档中该行起始处的花括号深度补前缀后再格式化，
 * 最后返回整行替换编辑（与全文格式化同一套缩进/空白/折行规则；`-g` 无关） */
async function handleRangeFormatting(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const lines = doc.text.split("\n");
    if (!lines.length) return respond(id, null);
    const clampLine = (v) => Math.max(0, Math.min(lines.length - 1, Number.isFinite(v) ? v : 0));
    const startLine = clampLine(Number(params?.range?.start?.line));
    let endLine = clampLine(Number(params?.range?.end?.line));
    if (endLine < startLine) endLine = startLine;
    const selection = lines.slice(startLine, endLine + 1).join("\n") + "\n";
    if (selection.trim() === "") return respond(id, null);
    /* 该行起始处的花括号深度（token 已排除字符串/注释里的括号） */
    const tokens = await documentTokensFor(uri);
    let depth = 0;
    for (const t of tokens ?? []) {
        const line = Number(t.line) || 0;
        if (line >= startLine) break;
        const text = String(t.text ?? "");
        if (text === "{") depth++;
        else if (text === "}") depth = Math.max(0, depth - 1);
    }
    const prefix = depth > 0 ? "{\n".repeat(depth) : "";
    const formatted = formatIndentation(prefix + selection, {
        ...(params?.options ?? {}),
        lineWidth: formatLineWidth,
        alignCaseValues: formatAlignCaseValues,
    });
    const formattedLines = formatted.replace(/\n$/, "").split("\n").slice(depth);
    const newText = formattedLines.join("\n") + "\n";
    if (newText === selection) return respond(id, null);
    const end = endLine + 1 < lines.length
        ? { line: endLine + 1, character: 0 }
        : { line: endLine, character: (lines[endLine] ?? "").length };
    respond(id, [{
        range: { start: { line: startLine, character: 0 }, end },
        newText,
    }]);
}


/* 文档内高亮：当前光标下符号在同一文档里的全部出现位置（语义引用优先，回退词法） */
async function handleDocumentHighlight(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, []);
    const offset = positionToOffset(doc.text, params.position);
    const word = wordAtOffset(doc.text, offset);
    if (!word) return respond(id, []);
    const refs = await documentRefsFor(uri);
    const hitRef = refAtPosition(refs, params.position);
    if (hitRef) {
        const identity = refIdentity(hitRef);
        const out = (refs ?? []).filter((r) => refIdentity(r) === identity)
            .map((r) => ({ range: refRange(r), kind: 1 }));
        const declUri = refDeclUri(hitRef, doc, uri);
        if (declUri === uri) out.push({ range: refDeclRange(hitRef), kind: 1 });
        return respond(id, out);
    }
    return respond(id, identifierOccurrences(doc.text, word).map((range) => ({ range, kind: 1 })));
}

/* 签名帮助：找到光标所在的调用括号，按被调名在本文档/工作区符号索引里取签名 */
function findCallParen(text, offset) {
    const code = blankOutLiterals(text);
    let depth = 0;
    for (let i = offset - 1; i >= 0; i--) {
        const ch = code[i];
        if (ch === ")") depth++;
        else if (ch === "(") {
            if (depth === 0) return i;
            depth--;
        }
    }
    return -1;
}

async function handleSignatureHelp(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const offset = positionToOffset(doc.text, params.position);
    const open = findCallParen(doc.text, offset);
    if (open < 0) return respond(id, null);
    const code = blankOutLiterals(doc.text);
    let j = open - 1;
    while (j >= 0 && /\s/.test(code[j])) j--;
    const end = j + 1;
    while (j >= 0 && /[A-Za-z0-9_$]/.test(code[j])) j--;
    const word = code.slice(j + 1, end);
    if (!word) return respond(id, null);
    const wantKinds = new Set(["function", "method", "constructor", "annotation"]);
    let sym = (await documentSymbolsFor(uri) ?? []).find((x) => x.name === word && wantKinds.has(x.kind));
    if (!sym) {
        const index = await buildWorkspaceIndex();
        sym = (index.byName.get(word) ?? []).find((x) => wantKinds.has(x.kind));
    }
    if (!sym) return respond(id, null);
    const detail = String(sym.detail ?? "") || `${word}(...)`;
    let parameters = [];
    const lp = detail.indexOf("("), rp = detail.lastIndexOf(")");
    if (lp >= 0 && rp > lp) {
        const inner = detail.slice(lp + 1, rp).trim();
        if (inner) parameters = inner.split(",").map((p) => ({ label: p.trim() }));
    }
    let depth = 0, active = 0;
    for (let i = open + 1; i < offset; i++) {
        const ch = code[i];
        if (ch === "(" || ch === "[") depth++;
        else if (ch === ")" || ch === "]") depth--;
        else if (ch === "," && depth === 0) active++;
    }
    respond(id, {
        signatures: [{ label: detail, parameters }],
        activeSignature: 0,
        activeParameter: Math.min(active, Math.max(0, parameters.length - 1)),
    });
}

/* 折叠范围：花括号配对（token，字符串/注释里的括号已被词法忽略）+ `switch` 的 `case` 分支 +
 * 多行块注释（`kind: "comment"`）+ 文件头连续的 `import` 块（`kind: "imports"`）
 * 块注释/import 块需要源码文本，走打开中的文档缓冲 */
async function handleFoldingRange(id, params) {
    const uri = params?.textDocument?.uri;
    const ranges = await handleFoldingRangeData(uri);
    respond(id, ranges.map((r) => ({
        startLine: r.startLine,
        endLine: r.endLine,
        kind: r.kind ?? "region",
    })));
}

/* 选择范围：标识符 → 行 → 最内层折叠块 → 整文档，逐层扩大的嵌套结构 */
async function handleSelectionRange(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, []);
    const positions = Array.isArray(params?.positions) ? params.positions : [];
    const folds = await handleFoldingRangeData(uri);
    const lines = doc.text.split("\n");
    const docRange = {
        start: { line: 0, character: 0 },
        end: { line: Math.max(0, lines.length - 1), character: (lines[lines.length - 1] ?? "").length },
    };
    const out = [];
    for (const position of positions) {
        const line = Number(position?.line) || 0;
        const offset = positionToOffset(doc.text, position);
        const word = wordAtOffset(doc.text, offset);
        let wordRange = null;
        if (word) {
            const ws = wordAtOffsetRange(doc.text, offset);
            if (ws) wordRange = { start: { line: ws.line, character: ws.start }, end: { line: ws.line, character: ws.end } };
        }
        const lineRange = { start: { line, character: 0 }, end: { line, character: (lines[line] ?? "").length } };
        const foldCandidates = folds.filter((f) => f.startLine <= line && line <= f.endLine)
            .sort((a, b) => (a.endLine - a.startLine) - (b.endLine - b.startLine));
        const chain = [];
        if (wordRange) chain.push(wordRange);
        chain.push(lineRange);
        if (foldCandidates.length) chain.push({ start: { line: foldCandidates[0].startLine, character: 0 }, end: { line: foldCandidates[0].endLine, character: (lines[foldCandidates[0].endLine] ?? "").length } });
        chain.push(docRange);
        let node = null;
        for (let i = chain.length - 1; i >= 0; i--) {
            const next = { range: chain[i] };
            if (node) next.parent = node;
            node = next;
        }
        out.push(node);
    }
    respond(id, out);
}

/* 多行块注释的折叠范围：逐行扫描（字符串/字符/行注释内不算），注释不嵌套（规范）；未闭合的忽略 */
function scanBlockCommentFolds(text) {
    const lines = String(text ?? "").split("\n");
    const ranges = [];
    let inBlock = false, startLine = 0;
    for (let li = 0; li < lines.length; li++) {
        const line = lines[li];
        let i = 0;
        let inStr = null;
        while (i < line.length) {
            if (inBlock) {
                const end = line.indexOf("*/", i);
                if (end < 0) break;
                inBlock = false;
                if (li > startLine) ranges.push({ startLine, endLine: li, kind: "comment" });
                i = end + 2;
                continue;
            }
            const ch = line[i], nx = line[i + 1];
            if (inStr) {
                if (ch === "\\") { i += 2; continue; }
                if (ch === inStr) inStr = null;
                i++;
                continue;
            }
            if (ch === "/" && nx === "/") break;
            if (ch === "/" && nx === "*") { inBlock = true; startLine = li; i += 2; continue; }
            if (ch === '"' || ch === "'") { inStr = ch; i++; continue; }
            i++;
        }
    }
    return ranges;
}

/* 文件头连续 `import` 块（中间只允许空行）的折叠范围；少于两行不折叠 */
function scanImportFolds(text) {
    const lines = String(text ?? "").split("\n");
    let first = -1, last = -1;
    for (let i = 0; i < lines.length; i++) {
        if (/^\s*import\b/.test(lines[i])) {
            if (first < 0) first = i;
            last = i;
            continue;
        }
        if (first >= 0 && lines[i].trim() !== "") break;
    }
    return first >= 0 && last > first ? [{ startLine: first, endLine: last, kind: "imports" }] : [];
}

/* `switch` 内各 `case`/`default` 分支的折叠范围：花括号配对后，在 switch 体内深度 0 处收集
 * case/default 标签行；分支范围到下一个标签前一行（最后一个分支到 switch 闭括号前一行） */
function computeCaseFolds(tokens) {
    const stack = [];
    const match = new Map();
    for (let i = 0; i < tokens.length; i++) {
        const text = String(tokens[i].text ?? "");
        if (text === "{") stack.push(i);
        else if (text === "}" && stack.length) match.set(stack.pop(), i);
    }
    const ranges = [];
    for (let i = 0; i < tokens.length; i++) {
        if (String(tokens[i].text ?? "") !== "switch") continue;
        let open = -1;
        for (let j = i + 1; j < tokens.length; j++) {
            const text = String(tokens[j].text ?? "");
            if (text === "{") { open = j; break; }
            if (text === ";" || text === "}") break;
        }
        if (open < 0 || !match.has(open)) continue;
        const close = match.get(open);
        const labels = [];
        let depth = 0;
        for (let j = open + 1; j < close; j++) {
            const text = String(tokens[j].text ?? "");
            if (text === "{") { depth++; continue; }
            if (text === "}") { depth--; continue; }
            if (depth === 0 && (text === "case" || text === "default"))
                labels.push(Number(tokens[j].line) || 0);
        }
        const switchEnd = Number(tokens[close].line) || 0;
        for (let k = 0; k < labels.length; k++) {
            const startLine = labels[k];
            const endLine = k + 1 < labels.length ? labels[k + 1] - 1 : switchEnd - 1;
            if (endLine > startLine) ranges.push({ startLine, endLine });
        }
    }
    return ranges;
}

/* 折叠数据（供 selectionRange 复用）：花括号 → case 分支 → 块注释 → import 块；按行排序去重 */
async function handleFoldingRangeData(uri) {
    const tokens = await documentTokensFor(uri);
    if (!tokens) return [];
    const ranges = [];
    const stack = [];
    for (const t of tokens) {
        const text = String(t.text ?? "");
        if (text === "{") stack.push(Number(t.line) || 0);
        else if (text === "}" && stack.length) {
            const startLine = stack.pop();
            const endLine = Number(t.line) || 0;
            if (endLine > startLine) ranges.push({ startLine, endLine });
        }
    }
    for (const r of computeCaseFolds(tokens)) ranges.push(r);
    const doc = documents.get(uri);
    if (doc) {
        for (const r of scanBlockCommentFolds(doc.text)) ranges.push(r);
        for (const r of scanImportFolds(doc.text)) ranges.push(r);
    }
    ranges.sort((a, b) => (a.startLine - b.startLine) || (b.endLine - a.endLine));
    const out = [];
    for (const r of ranges) {
        const last = out[out.length - 1];
        if (last && last.startLine === r.startLine && last.endLine === r.endLine) continue;
        out.push(r);
    }
    return out;
}

/* 「import 路径写错」的本地拼写建议：
 * 消息形如 cannot resolve import: namespace 'mlibb' of package 'ws' is not declared in this unit，
 * 把 package + namespace 拼回完整路径，在 collectNamespacePaths()（stdlib + 工作区，只读文本）
 * 里找编辑距离 ≤2 的最近项，按编译器 (did you mean 'X'?) 的同形返回它的两段，
 * 同一条 codeAction 分支（整段替换）继续可用
 * worktree 里找不到更精确信息时给出；同一文件多个候选时按距离再按字典序取第一个 */
function closestNamespaceSuggestion(message) {
    const m = /namespace '([^']+)' of package '([^']+)' is not declared/.exec(String(message ?? ""));
    if (!m) return null;
    const namespace = m[1];
    const pkg = m[2];
    let best = null;   /* [距离, 完整路径] */
    for (const full of collectNamespacePaths()) {
        const dot = full.lastIndexOf(".");
        if (dot <= 0) continue;
        if (full.slice(0, dot) !== pkg) continue;   /* 同类包优先 */
        const candNs = full.slice(dot + 1);
        const dist = editDistance(namespace, candNs, 2);
        if (dist > 2) continue;
        if (!best || dist < best[0] || (dist === best[0] && full < best[1])) best = [dist, full];
    }
    if (!best) {
        for (const full of collectNamespacePaths()) {
            const dot = full.lastIndexOf(".");
            const candNs = dot >= 0 ? full.slice(dot + 1) : full;
            const dist = editDistance(namespace, candNs, 2);
            if (dist > 2) continue;
            if (!best || dist < best[0] || (dist === best[0] && full < best[1])) best = [dist, full];
        }
    }
    if (!best) return null;
    const betterNs = best[1].slice(best[1].lastIndexOf(".") + 1);
    if (betterNs === namespace) return null;
    /* 与编译器消息同形：索引 1 = 写错的那段，索引 2 = 建议 */
    return [null, namespace, betterNs];
}

/* 编辑距离（codeAction 的拼写建议用；长度差 > max 直接剪枝） */
function editDistance(a, b, max = 2) {
    if (Math.abs(a.length - b.length) > max) return max + 1;
    let prev = Array.from({ length: b.length + 1 }, (_, i) => i);
    for (let i = 1; i <= a.length; i++) {
        const cur = [i];
        for (let j = 1; j <= b.length; j++) {
            cur[j] = Math.min(
                prev[j] + 1,
                cur[j - 1] + 1,
                prev[j - 1] + (a[i - 1] === b[j - 1] ? 0 : 1),
            );
        }
        prev = cur;
    }
    return prev[b.length];
}

/* ---------- 工作区未使用 import 批量清理 ---------- */

/* 跨文件扫描「未使用 import」：对工作区里出现 import 的 .mortise/.mor 强制带 --warnings 跑一次 check
 * （打开中的文档用内存文本 + 临时快照；闭文件直接读盘），收集 `unused import` 警告所在行 → 删除整行的编辑
 * 只读：不修改任何源文件；文件数上限 WS_MAX_IMPORT_SCAN_FILES；结果按工作区状态缓存
 * （打开/编辑/关闭/配置/监视变更时由调用方置空缓存） */
async function scanWorkspaceUnusedImports(preferFile) {
    if (!compilerPath) return null;
    if (unusedImportScanCache) return unusedImportScanCache;
    const files = collectWorkspaceFiles();
/* 发起请求的文档优先扫描（文件数上限内） */
    const ordered = preferFile && files.includes(preferFile)
        ? [preferFile, ...files.filter((f) => f !== preferFile)]
        : files;
    const result = { changes: {}, fileCount: 0, importCount: 0 };
    let scanned = 0;
    for (const file of ordered) {
        if (scanned >= WS_MAX_IMPORT_SCAN_FILES) break;
        let text = null;
        let openUri = null;
        for (const [uri, d] of documents) {
            if (d.filePath === file) { text = d.text; openUri = uri; break; }
        }
        if (text === null) {
            try { text = readFileSync(file, "utf8"); } catch { continue; }
        }
        if (!/\bimport\b/.test(text)) continue;      /* 不含 import 的文件不必跑编译器 */
        scanned++;
        /* 强制打开 --warnings（去掉用户参数里已有的同名项）；没有未使用 import 诊断可复用；
         * 其余参数（--stdlib / 工作区库源码）按当前文件算 —— 与诊断走同一条输入路径 */
        const extraArgs = ["--warnings", ...checkArgsFor(file, text).filter((a) => String(a) !== "--warnings")];
        let diagnostics = [];
        try {
            const res = openUri
                ? await compilerApi.runBufferCompiler(compilerPath, file, text, { extraArgs })
                : await compilerApi.runCompiler(compilerPath, file, { extraArgs });
            diagnostics = Array.isArray(res.diagnostics) ? res.diagnostics : [];
        } catch (err) {
            log("unused import scan failed:", file, err?.message ?? err);
            continue;
        }
        const lines = String(text).split("\n");
        const edits = [];
        for (const d of diagnostics) {
            if (!/unused import '/.test(String(d?.message ?? ""))) continue;
            const line = Number(d?.line) || 0;
            const lineText = lines[line] ?? "";
            if (!/^\s*import\b/.test(lineText)) continue;
            if (edits.some((e) => e.range.start.line === line)) continue;
            const isLast = line >= lines.length - 1;
            edits.push({
                range: {
                    start: { line, character: 0 },
                    end: isLast ? { line, character: lineText.length } : { line: line + 1, character: 0 },
                },
                newText: "",
            });
        }
        if (!edits.length) continue;
        result.changes[openUri ?? pathToFileURL(file).href] = edits;
        result.fileCount++;
        result.importCount += edits.length;
    }
    unusedImportScanCache = result;
    log("workspace unused import scan:", result.fileCount, "files /", result.importCount, "imports");
    return result;
}

/* 一条 code action 删除工作区里全部未使用的 import：仅当前文档带未使用 import 诊断时提供，
 * 返回覆盖多个文件的 WorkspaceEdit */
async function workspaceUnusedImportAction(uri, diagnostics) {
    if (!compilerPath) return null;
    const own = (diagnostics ?? []).filter((d) => /unused import '/.test(String(d?.message ?? "")));
    if (!own.length) return null;
    const doc = documents.get(uri);
    const scan = await scanWorkspaceUnusedImports(doc?.filePath ?? null);
    if (!scan || !scan.fileCount || !scan.changes[uri]) return null;
    return {
        title: `删除工作区全部未使用的 import（${scan.fileCount} 个文件 / ${scan.importCount} 处）`,
        kind: "quickfix",
        diagnostics: own,
        edit: { changes: scan.changes },
    };
}

/* 整理 import（`source.organizeImports`）：把文件头**连续的 import 行**按行文本排序并去重
 * 只处理纯粹的 import 段（段内不允许注释/其它语句；允许空行，整理后空行合并掉）；
 * 少于 2 条 import、或整理结果与当前完全一致时返回 null */
function buildOrganizeImportsEdit(doc) {
    const lines = doc.text.split("\n");
    let first = -1, last = -1, count = 0;
    for (let i = 0; i < lines.length; i++) {
        if (/^\s*import\b/.test(lines[i])) {
            if (first < 0) first = i;
            last = i;
            count++;
            continue;
        }
        if (first >= 0 && lines[i].trim() === "") continue;   /* 段内空行允许 */
        if (first >= 0) break;
    }
    if (first < 0 || count < 2) return null;
    const block = lines.slice(first, last + 1);
    if (block.some((ln) => ln.trim() !== "" && !/^\s*import\b/.test(ln))) return null;
    const unique = [];
    const seen = new Set();
    for (const ln of block) {
        const t = ln.replace(/\s+$/, "");
        if (t.trim() === "" || seen.has(t)) continue;
        seen.add(t);
        unique.push(t);
    }
    const sorted = [...unique].sort((a, b) => (a < b ? -1 : a > b ? 1 : 0));
    const current = block.join("\n");
    const next = sorted.join("\n");
    if (next === current) return null;
    const end = last + 1 < lines.length
        ? { line: last + 1, character: 0 }
        : { line: last, character: (lines[last] ?? "").length };
    return {
        range: { start: { line: first, character: 0 }, end },
        newText: sorted.map((ln) => ln + "\n").join(""),
    };
}

/* 快速修复：未定义标识符/函数/类型 → 在本文档与工作区符号里找最接近的名字（编辑距离 ≤2） */
async function handleCodeAction(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, []);
    let diagnostics = Array.isArray(params?.context?.diagnostics) ? params.context.diagnostics : [];
    if (!diagnostics.length) diagnostics = diagnosticsCache.get(uri) ?? [];
    const actions = [];
    {
        const edit = buildOrganizeImportsEdit(doc);
        if (edit) {
            actions.push({
                title: "整理 import（排序 + 去重）",
                kind: "source.organizeImports",
                edit: { changes: { [uri]: [edit] } },
            });
        }
    }
    const docLines = doc.text.split("\n");
    const names = new Set();
    for (const sym of (await documentSymbolsFor(uri)) ?? []) if (sym?.name) names.add(sym.name);
    const index = await buildWorkspaceIndex();
    let count = 0;
    for (const name of index.byName.keys()) {
        names.add(name);
        if (++count >= 5000) break;
    }
    /* 批量删除全部未使用 import：一条动作删掉多行 */
    {
        const unused = [];
        for (const d of diagnostics) {
            const m = /unused import '([^']*)'/.exec(String(d?.message ?? ""));
            const line = d?.range?.start?.line;
            if (m && typeof line === "number" && /^\s*import\b/.test(docLines[line] ?? "")) unused.push({ d, line });
        }
        if (unused.length >= 2) {
            const edits = [];
            const seen = new Set();
            for (const { line } of unused.sort((a, b) => b.line - a.line)) {
                if (seen.has(line)) continue;
                seen.add(line);
                const isLast = line >= docLines.length - 1;
                edits.push({
                    range: {
                        start: { line, character: 0 },
                        end: isLast ? { line, character: (docLines[line] ?? "").length } : { line: line + 1, character: 0 },
                    },
                    newText: "",
                });
            }
            actions.push({
                title: `删除全部未使用的 import（${edits.length} 个）`,
                kind: "quickfix",
                diagnostics: unused.map((u) => u.d),
                edit: { changes: { [uri]: edits } },
            });
        }
    }
    /* 工作区级批量删除未使用 import（跨文件 WorkspaceEdit）：当前文档带未使用 import 诊断时才扫描 */
    {
        const wsAction = await workspaceUnusedImportAction(uri, diagnostics);
        if (wsAction) actions.push(wsAction);
    }
    for (const d of diagnostics) {
        const message = String(d?.message ?? "");
        /* 不可达语句（本地 lint）→ 删除整行（仅单行且括号平衡的语句） */
        if (d.code === "unreachable-after-jump") {
            const line = d.range?.start?.line;
            const lineText = line !== undefined ? docLines[line] ?? "" : "";
            const trimmed = lineText.trim();
            const count = (ch) => (lineText.split(ch).length - 1);
            const balanced = count("{") === count("}") && count("(") === count(")") && count("[") === count("]");
            if (line !== undefined && trimmed.endsWith(";") && balanced) {
                const isLast = line >= docLines.length - 1;
                actions.push({
                    title: "删除不可达语句",
                    kind: "quickfix",
                    diagnostics: [d],
                    edit: {
                        changes: {
                            [uri]: [{
                                range: {
                                    start: { line, character: 0 },
                                    end: isLast ? { line, character: lineText.length } : { line: line + 1, character: 0 },
                                },
                                newText: "",
                            }],
                        },
                    },
                });
            }
            continue;
        }
        /* 未使用 import（`--warnings` 诊断）→ 删除整行 */
        const unusedImport = /unused import '([^']*)'/.exec(message);
        if (unusedImport) {
            const line = d.range?.start?.line;
            const lineText = line !== undefined ? docLines[line] ?? "" : "";
            if (line !== undefined && /^\s*import\b/.test(lineText)) {
                const isLast = line >= docLines.length - 1;
                const range = {
                    start: { line, character: 0 },
                    end: isLast ? { line, character: lineText.length } : { line: line + 1, character: 0 },
                };
                actions.push({
                    title: `删除未使用的 import '${unusedImport[1]}'`,
                    kind: "quickfix",
                    diagnostics: [d],
                    edit: { changes: { [uri]: [{ range, newText: "" }] } },
                });
            }
            continue;
        }
        /* 未使用形参（`--warnings`）→ 重命名为 `_name`（下划线前缀即豁免） */
        const unusedParam = /unused parameter '([^']*)'/.exec(message);
        if (unusedParam && unusedParam[1] && unusedParam[1][0] !== "_") {
            const name = unusedParam[1];
            const start = d.range?.start;
            if (start && typeof start.line === "number" && typeof start.character === "number") {
                actions.push({
                    title: `重命名为 '_${name}'`,
                    kind: "quickfix",
                    diagnostics: [d],
                    edit: {
                        changes: {
                            [uri]: [{
                                range: {
                                    start: { line: start.line, character: start.character },
                                    end: { line: start.line, character: start.character + name.length },
                                },
                                newText: `_${name}`,
                            }],
                        },
                    },
                });
            }
            continue;
        }
        /* 未使用局部变量（`--warnings`）→ 重命名为 `_name`（下划线前缀即豁免） */
        const unusedVar = /unused variable '([^']*)'/.exec(message);
        if (unusedVar && unusedVar[1] && unusedVar[1][0] !== "_") {
            const name = unusedVar[1];
            const start = d.range?.start;
            if (start && typeof start.line === "number" && typeof start.character === "number") {
                actions.push({
                    title: `重命名为 '_${name}'`,
                    kind: "quickfix",
                    diagnostics: [d],
                    edit: {
                        changes: {
                            [uri]: [{
                                range: {
                                    start: { line: start.line, character: start.character },
                                    end: { line: start.line, character: start.character + name.length },
                                },
                                newText: `_${name}`,
                            }],
                        },
                    },
                });
            }
            continue;
        }
        /* 未使用私有字段（`--warnings`）→ 删除整行（仅当声明是单行且名字在全文只出现一次） */
        const unusedPrivateField = /private field '([^']+)' is never used/.exec(message);
        if (unusedPrivateField) {
            const full = unusedPrivateField[1];
            const fieldName = full.includes(".") ? full.slice(full.lastIndexOf(".") + 1) : full;
            const line = d.range?.start?.line;
            const lineText = line !== undefined ? docLines[line] ?? "" : "";
            const declRe = new RegExp(
                "^\\s*(?:public|private|self|protected)\\s+[^=;{}]*\\b" + escapeRegExp(fieldName) + "\\s*;\\s*$"
            );
            const occurrences = fieldName
                ? (doc.text.match(new RegExp("\\b" + escapeRegExp(fieldName) + "\\b", "g")) ?? []).length
                : 0;
            if (line !== undefined && fieldName && declRe.test(lineText) && occurrences === 1) {
                const nameCol = lineText.indexOf(fieldName);
                if (nameCol >= 0 && fieldName[0] !== "_") {
                    actions.push({
                        title: `重命名为 '_${fieldName}'`,
                        kind: "quickfix",
                        diagnostics: [d],
                        edit: {
                            changes: {
                                [uri]: [{
                                    range: {
                                        start: { line, character: nameCol },
                                        end: { line, character: nameCol + fieldName.length },
                                    },
                                    newText: `_${fieldName}`,
                                }],
                            },
                        },
                    });
                }
                const isLast = line >= docLines.length - 1;
                actions.push({
                    title: `删除未使用的私有字段 '${fieldName}'`,
                    kind: "quickfix",
                    diagnostics: [d],
                    edit: {
                        changes: {
                            [uri]: [{
                                range: {
                                    start: { line, character: 0 },
                                    end: isLast ? { line, character: lineText.length } : { line: line + 1, character: 0 },
                                },
                                newText: "",
                            }],
                        },
                    },
                });
            }
            continue;
        }
        /* 未使用私有方法（`--warnings`）→ 删除整个方法（诊断名全文只出现一次、有花括号体） */
        const unusedPrivateMethod = /private method '([^']+)' is never used/.exec(message);
        if (unusedPrivateMethod) {
            const full = unusedPrivateMethod[1];
            const methodName = full.includes(".") ? full.slice(full.lastIndexOf(".") + 1) : full;
            const line = d.range?.start?.line;
            const lineText = line !== undefined ? docLines[line] ?? "" : "";
            const occurrences = methodName
                ? (doc.text.match(new RegExp("\\b" + escapeRegExp(methodName) + "\\b", "g")) ?? []).length
                : 0;
            if (line !== undefined && methodName && occurrences === 1 && lineText.includes("private") && lineText.includes("(")) {
                const maskedDoc = blankOutLiterals(doc.text);
                let startOffset = 0;
                for (let i = 0; i < line; i++) {
                    const nl = doc.text.indexOf("\n", startOffset);
                    if (nl < 0) { startOffset = doc.text.length; break; }
                    startOffset = nl + 1;
                }
                const brace = maskedDoc.indexOf("{", startOffset);
                const semi = maskedDoc.indexOf(";", startOffset);
                if (brace >= 0 && (semi < 0 || brace < semi)) {
                    let depth = 0, end = -1;
                    for (let i = brace; i < maskedDoc.length; i++) {
                        const ch = maskedDoc[i];
                        if (ch === "{") depth++;
                        else if (ch === "}") {
                            depth--;
                            if (depth === 0) { end = i; break; }
                        }
                    }
                    if (end >= 0) {
                        const endLine = doc.text.slice(0, end).split("\n").length - 1;
                        const endLineText = docLines[endLine] ?? "";
                        const nameCol = lineText.indexOf(methodName);
                        if (nameCol >= 0 && methodName[0] !== "_") {
                            actions.push({
                                title: `重命名为 '_${methodName}'`,
                                kind: "quickfix",
                                diagnostics: [d],
                                edit: {
                                    changes: {
                                        [uri]: [{
                                            range: {
                                                start: { line, character: nameCol },
                                                end: { line, character: nameCol + methodName.length },
                                            },
                                            newText: `_${methodName}`,
                                        }],
                                    },
                                },
                            });
                        }
                        const isLast = endLine >= docLines.length - 1;
                        actions.push({
                            title: `删除未使用的私有方法 '${methodName}'`,
                            kind: "quickfix",
                            diagnostics: [d],
                            edit: {
                                changes: {
                                    [uri]: [{
                                        range: {
                                            start: { line, character: 0 },
                                            end: isLast ? { line: endLine, character: endLineText.length } : { line: endLine + 1, character: 0 },
                                        },
                                        newText: "",
                                    }],
                                },
                            },
                        });
                    }
                }
            }
            continue;
        }
        /* 未使用泛型类型参数（`--warnings`）→ 重命名为 `_T`（下划线前缀豁免） */
        const unusedTypeParam = /type parameter '([^']*)' of class '([^']*)' is never used/.exec(message);
        if (unusedTypeParam && unusedTypeParam[1] && unusedTypeParam[1][0] !== "_") {
            const name = unusedTypeParam[1];
            const start = d.range?.start;
            if (start && typeof start.line === "number" && typeof start.character === "number") {
                actions.push({
                    title: `重命名为 '_${name}'`,
                    kind: "quickfix",
                    diagnostics: [d],
                    edit: {
                        changes: {
                            [uri]: [{
                                range: {
                                    start: { line: start.line, character: start.character },
                                    end: { line: start.line, character: start.character + name.length },
                                },
                                newText: `_${name}`,
                            }],
                        },
                    },
                });
            }
            continue;
        }
        /* 非空 case 隐式贯穿（`--warnings`）→ 在下一个 case/default 前插入 break; */
        if (/^case falls through to the next case/.test(message)) {
            const startLine = d.range?.start?.line;
            if (typeof startLine === "number") {
                const lines = doc.text.split("\n");
                const caseIndent = (lines[startLine] ?? "").match(/^[ \t]*/)[0];
                let target = -1;
                for (let i = startLine + 1; i < lines.length; i++) {
                    const trimmed = lines[i].trimStart();
                    const indent = lines[i].match(/^[ \t]*/)[0];
                    if (indent === caseIndent && /^(case\b|default\s*:)/.test(trimmed)) { target = i; break; }
                    if (indent.length < caseIndent.length && trimmed.startsWith("}")) break;
                }
                if (target > 0) {
                    actions.push({
                        title: "插入 break",
                        kind: "quickfix",
                        diagnostics: [d],
                        edit: {
                            changes: {
                                [uri]: [{
                                    range: { start: { line: target, character: 0 }, end: { line: target, character: 0 } },
                                    newText: `${caseIndent}    break;\n`,
                                }],
                            },
                        },
                    });
                }
            }
            continue;
        }
        /* 隐式窄化常量越界（`--warnings`）→ 给字面量加显式转换 `(T)`（有意截断的写法） */
        const narrowConst = /constant (-?\d+) does not fit in '([^']+)'/.exec(message);
        if (narrowConst && d.range?.start && d.range?.end) {
            const typeName = narrowConst[2];
            let from = positionToOffset(doc.text, d.range.start);
            let to = positionToOffset(doc.text, d.range.end);
            /* 诊断只带起点（长度按 1 计）：把区间扩到完整数字字面量 */
            while (from > 0 && /[0-9]/.test(doc.text[from - 1])) from--;
            while (to < doc.text.length && /[0-9]/.test(doc.text[to])) to++;
            const literalText = doc.text.slice(from, to);
            if (/^-?\d+$/.test(literalText)) {
                actions.push({
                    title: `插入显式转换 '(${typeName})'`,
                    kind: "quickfix",
                    diagnostics: [d],
                    edit: {
                        changes: {
                            [uri]: [{
                                range: {
                                    start: offsetToPosition(doc.text, from),
                                    end: offsetToPosition(doc.text, to),
                                },
                                newText: `(${typeName})${literalText}`,
                            }],
                        },
                    },
                });
            }
            continue;
        }
/* import 路径拼写建议（多段点分名）→ 整段替换
 *
 * 编译器只在它看得见的命名空间里给 (did you mean ...)；不预编译 .lib 后，
 * 未解析的 import 不会让编译器看到工作区库源码 ⇒ 建议消失
 * 这里用 collectNamespacePaths()（stdlib + 工作区，只读文本）算同一个建议 */
        {
            const importFix = /cannot resolve import '([^']+)'[^()]*\(did you mean '([^']+)'\?\)/.exec(message)
                ?? /namespace '([^']+)' of package '[^']*' is not declared[^()]*\(did you mean '([^']+)'\?\)/.exec(message)
                ?? closestNamespaceSuggestion(message);
            const start = d.range?.start;
            if (importFix && start && typeof start.line === "number") {
                const wrong = importFix[1];
                const right = importFix[2];
                const docLines = doc.text.split("\n");
                const lineText = docLines[start.line] ?? "";
                const at = lineText.indexOf(wrong);
                if (wrong && right && at >= 0) {
                    actions.push({
                        title: `替换为 '${right}'`,
                        kind: "quickfix",
                        diagnostics: [d],
                        edit: {
                            changes: {
                                [uri]: [{
                                    range: {
                                        start: { line: start.line, character: at },
                                        end: { line: start.line, character: at + wrong.length },
                                    },
                                    newText: right,
                                }],
                            },
                        },
                    });
                    continue;
                }
            }
        }
        /* 编译器拼写建议（`(did you mean 'X'?)`）→ 把拼错的名字替换为建议名
         * import 路径建议（多段点分名）不在此处理：单标识符替换无法覆盖整条路径 */
        if (/did you mean '@?[A-Za-z_][A-Za-z0-9_]*'\?\)/.test(message) && !/cannot resolve import/.test(message)) {
            const tm = /'([^']*)'[^']*\(did you mean '@?([A-Za-z_][A-Za-z0-9_]*)'\?\)/.exec(message);
            const start = d.range?.start;
            if (tm && start && typeof start.line === "number" && typeof start.character === "number") {
                const wrong = tm[1].replace(/^@/, "");
                const right = tm[2];
                const docLines = doc.text.split("\n");
                const lineText = docLines[start.line] ?? "";
                if (wrong && wrong !== right && lineText) {
                    let at = lineText.indexOf(wrong, Math.max(0, start.character - 2));
                    if (at < 0) at = lineText.indexOf(wrong);
                    if (at >= 0 && /^[A-Za-z_][A-Za-z0-9_]*$/.test(wrong)) {
                        actions.push({
                            title: `替换为 '${right}'`,
                            kind: "quickfix",
                            diagnostics: [d],
                            edit: {
                                changes: {
                                    [uri]: [{
                                        range: {
                                            start: { line: start.line, character: at },
                                            end: { line: start.line, character: at + wrong.length },
                                        },
                                        newText: right,
                                    }],
                                },
                            },
                        });
                    }
                }
            }
            continue;
        }
        /* 不可达 / 重复的 catch（`--warnings`）→ 删除整个 catch 子句（保留前面的 `}`） */
        if (/^catch of '.+' is unreachable because|^duplicate catch of /.test(message)) {
            const start = d.range?.start;
            if (start && typeof start.line === "number" && typeof start.character === "number") {
                const startOffset = positionToOffset(doc.text, start);
                /* 诊断位置落在 catch 后的类型名上：回退到同一行的 `catch` 关键字 */
                const lineStart = doc.text.lastIndexOf("\n", startOffset - 1) + 1;
                const kw = doc.text.lastIndexOf("catch", startOffset);
                const delStart = kw >= lineStart ? kw : startOffset;
                const braceStart = doc.text.indexOf("{", startOffset);
                if (braceStart >= 0) {
                    let depth = 0, close = -1;
                    for (let i = braceStart; i < doc.text.length; i++) {
                        if (doc.text[i] === "{") depth++;
                        else if (doc.text[i] === "}") {
                            depth--;
                            if (depth === 0) { close = i; break; }
                        }
                    }
                    if (close > braceStart) {
                        let end = close + 1;
                        while (end < doc.text.length && (doc.text[end] === " " || doc.text[end] === "\t" || doc.text[end] === "\r")) end++;
                        if (doc.text[end] === "\n") end++;
                        actions.push({
                            title: "删除不可达的 catch",
                            kind: "quickfix",
                            diagnostics: [d],
                            edit: {
                                changes: {
                                    [uri]: [{
                                        range: { start: offsetToPosition(doc.text, delStart), end: offsetToPosition(doc.text, end) },
                                        newText: "",
                                    }],
                                },
                            },
                        });
                    }
                }
            }
            continue;
        }
        /* 枚举 switch 未覆盖全部常量（`--warnings`）→ 在 switch 末尾插入 default */
        const enumSwitchMiss = /switch on enum '([^']*)' does not handle constant '([^']*)' \(no default\)/.exec(message);
        if (enumSwitchMiss && d.range?.start) {
            const switchOffset = positionToOffset(doc.text, d.range.start);
            const braceStart = doc.text.indexOf("{", switchOffset);
            if (braceStart >= 0) {
                let depth = 0;
                let close = -1;
                for (let i = braceStart; i < doc.text.length; i++) {
                    if (doc.text[i] === "{") depth++;
                    else if (doc.text[i] === "}") {
                        depth--;
                        if (depth === 0) { close = i; break; }
                    }
                }
                if (close > braceStart) {
                    const lineStart = doc.text.lastIndexOf("\n", close - 1) + 1;
                    const indent = doc.text.slice(lineStart, close).match(/^[ \t]*/)[0];
                    const closePos = offsetToPosition(doc.text, close);
                    actions.push({
                        title: "插入 default 分支",
                        kind: "quickfix",
                        diagnostics: [d],
                        edit: {
                            changes: {
                                [uri]: [{
                                    range: { start: closePos, end: closePos },
                                    newText: `${indent}    default: break;\n${indent}`,
                                }],
                            },
                        },
                    });
                }
            }
            continue;
        }
        /* 未使用枚举常量（`--warnings`）→ 重命名为 `_name`（下划线前缀豁免） */
        const unusedEnumConst = /enum constant '([^']+)' is never used/.exec(message);
        if (unusedEnumConst) {
            const full = unusedEnumConst[1];
            const name = full.includes(".") ? full.slice(full.lastIndexOf(".") + 1) : full;
            const start = d.range?.start;
            if (name && name[0] !== "_" && start && typeof start.line === "number" && typeof start.character === "number") {
                actions.push({
                    title: `重命名为 '_${name}'`,
                    kind: "quickfix",
                    diagnostics: [d],
                    edit: {
                        changes: {
                            [uri]: [{
                                range: {
                                    start: { line: start.line, character: start.character },
                                    end: { line: start.line, character: start.character + name.length },
                                },
                                newText: `_${name}`,
                            }],
                        },
                    },
                });
            }
            continue;
        }
        /* 未定义名字但在工作区其它文件里有声明 → 添加对应的 import
         * 只对顶层符号生效（class/interface/enum/annotation/function）；命名空间取自该文件的
         * `namespaces` 索引（`import <pkg.namespace>::*;`） */
        {
            const undef = /(?:undefined identifier|undefined function|unknown type|undefined class|undefined interface|undefined enum|undefined annotation) '([^']+)'/.exec(message);
            const allowedKinds = new Set(["function", "class", "interface", "enum", "annotation"]);
            if (undef) {
                const word = undef[1];
                const candidates = index.byName.get(word) ?? [];
                for (const cand of candidates) {
                    if (!allowedKinds.has(cand.kind) || cand.container) continue;
                    if (cand.file === doc.filePath) continue;
                    const nsList = index.namespacesByFile?.get(cand.file) ?? [];
                    const nsPath = nsList.find((n) => n?.path)?.path ?? "";
                    if (!nsPath) continue;
                    if (doc.text.includes(`import ${nsPath}::`)) continue;
                    let insertLine = 0;
                    let lastImport = -1;
                    for (let i = 0; i < docLines.length; i++) {
                        const t = docLines[i].trim();
                        if (/^package\b/.test(t)) insertLine = i + 1;
                        if (/^import\b/.test(t)) lastImport = i;
                    }
                    const at = lastImport >= 0 ? lastImport + 1 : insertLine;
                    const newText = `import ${nsPath}::*;\n`;
                    actions.push({
                        title: `添加 import '${nsPath}::*;'（来自 ${cand.name}）`,
                        kind: "quickfix",
                        diagnostics: [d],
                        edit: {
                            changes: {
                                [uri]: [{
                                    range: { start: { line: at, character: 0 }, end: { line: at, character: 0 } },
                                    newText,
                                }],
                            },
                        },
                    });
                    break;
                }
                if (actions.length && actions[actions.length - 1].title.startsWith("添加 import")) continue;
            }
        }
        const m = /(?:undefined identifier|undefined function|unknown type) '([^']+)'/.exec(message);
        if (!m) continue;
        const word = m[1];
        let best = null, bestDist = 3;
        for (const name of names) {
            if (name === word) continue;
            const dist = editDistance(word, name, 2);
            if (dist < bestDist) { bestDist = dist; best = name; }
        }
        if (!best || !d.range) continue;
        actions.push({
            title: `替换为 '${best}'（拼写建议）`,
            kind: "quickfix",
            diagnostics: [d],
            edit: { changes: { [uri]: [{ range: d.range, newText: best }] } },
        });
    }
    respond(id, actions);
}

/* 光标处标识符的起止列（0-based，基于 UTF-16 长度） */
function wordAtOffsetRange(text, offset) {
    const before = text.slice(0, offset);
    const lineStart = before.lastIndexOf("\n") + 1;
    const lineText = text.slice(lineStart).split("\n")[0] ?? "";
    const col = offset - lineStart;
    let start = col;
    while (start > 0 && /[A-Za-z0-9_$]/.test(lineText[start - 1])) start--;
    let end = col;
    while (end < lineText.length && /[A-Za-z0-9_$]/.test(lineText[end])) end++;
    if (start === end) return null;
    const line = before.split("\n").length - 1;
    return { line, start, end };
}

/* 当前文档的调用边（`--refs-json` 的 calls；随 refs 缓存一起取） */
async function documentCallsFor(uri) {
    await documentRefsFor(uri);
    return refsCache.get(uri)?.calls ?? [];
}

/* 磁盘文件的调用边（打开中的文件用内存文本） */
async function diskCallsFor(file) {
    for (const [uri, doc] of documents) {
        if (doc.filePath === file) return documentCallsFor(uri);
    }
    await refsForDiskFile(file);
    return refsDiskCache.get(file)?.calls ?? [];
}

function isSourcePath(file) {
    return /\.(mortise|mor)$/.test(String(file ?? ""));
}

function callHierarchyItem(name, kind, file, line, col, fallbackUri, detail) {
    const uri = isSourcePath(file) ? pathToFileURL(file).href : fallbackUri;
    const line0 = Number(line) || 0, col0 = Number(col) || 0;
    return {
        name: String(name ?? ""),
        kind: LSP_SYMBOL_KIND[kind] ?? 12,
        ...(detail ? { detail } : {}),
        uri,
        range: { start: { line: line0, character: col0 }, end: { line: line0, character: col0 + String(name ?? "").length } },
        selectionRange: { start: { line: line0, character: col0 }, end: { line: line0, character: col0 + String(name ?? "").length } },
    };
}

/* 调用点/声明身份匹配：优先文件 + 行列，缺文件时按名字 + 行列 */
function callIdentityMatch(a, b) {
    if (!a || !b) return false;
    if (a.name !== b.name) return false;
    if (Number(a.line) !== Number(b.line) || Number(a.col) !== Number(b.col)) return false;
    if (a.file && b.file && a.file !== b.file) return false;
    return true;
}

async function handleOutgoingCalls(id, params) {
    const data = params?.item?.data;
    if (!data?.name) return respond(id, []);
    const itemUri = params?.item?.uri;
    const calls = [];
    for (const file of new Set([data.declFile, ...collectWorkspaceFiles()])) {
        if (!file) continue;
        if (data.declFile && file !== data.declFile) continue;   /* 只扫描声明所在文件 */
        calls.push(...(await diskCallsFor(file)));
        /* 当前打开文档也覆盖到（diskCallsFor 已按 filePath 走内存文本，重复无害） */
    }
    const groups = new Map();
    for (const call of calls) {
        if (String(call.callerName ?? "") !== data.name) continue;
        if (Number(call.callerLine) !== Number(data.declLine || 0)) continue;
        if (Number(call.callerCol) !== Number(data.declCol || 0)) continue;
        const key = `${call.name}|${call.file}|${call.line}|${call.col}`;
        let g = groups.get(key);
        if (!g) {
            g = { to: callHierarchyItem(call.name, call.kind, call.file, call.line, call.col, itemUri, call.kind), fromRanges: [] };
            groups.set(key, g);
        }
        g.fromRanges.push({
            start: { line: Number(call.callLine) || 0, character: Number(call.callCol) || 0 },
            end: { line: Number(call.callLine) || 0, character: (Number(call.callCol) || 0) + String(call.name ?? "").length },
        });
    }
    respond(id, [...groups.values()]);
}

async function handlePrepareCallHierarchy(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const offset = positionToOffset(doc.text, params.position);
    const word = wordAtOffset(doc.text, offset);
    if (!word) return respond(id, null);
    const refs = await documentRefsFor(uri);
    const hit = refAtPosition(refs, params.position);
    if (hit) {
        const file = hit.declFile ? String(hit.declFile) : "";
        const item = callHierarchyItem(hit.name, hit.kind === "method" ? "method" : "function",
                                       file, hit.declLine, hit.declCol, uri, hit.kind);
        item.data = { name: hit.name, declFile: file, declLine: Number(hit.declLine) || 0, declCol: Number(hit.declCol) || 0 };
        return respond(id, [item]);
    }
    const symbols = (await documentSymbolsFor(uri)) ?? [];
    const sym = symbols.find((x) => x.name === word && ["function", "method", "constructor"].includes(x.kind));
    if (!sym) return respond(id, null);
    const line = Number(sym.line) || 0, col = Number(sym.col) || 0;
    const item = callHierarchyItem(sym.name, sym.kind, doc.filePath, line, col, uri, sym.detail);
    item.data = { name: sym.name, declFile: doc.filePath, declLine: line, declCol: col };
    respond(id, [item]);
}

async function handleIncomingCalls(id, params) {
    const data = params?.item?.data;
    if (!data?.name) return respond(id, []);
    const itemUri = params?.item?.uri;
    const fallback = itemUri && documents.has(itemUri) ? itemUri : null;
    const groups = new Map();
    const add = (calls, fallbackUri) => {
        for (const call of calls ?? []) {
            const target = { name: data.name, file: data.declFile, line: data.declLine, col: data.declCol };
            if (!callIdentityMatch({ name: call.name, file: call.file, line: call.line, col: call.col }, target)) continue;
            const callerName = String(call.callerName ?? "?");
            const callerFile = String(call.callerFile ?? "");
            const key = `${callerFile}|${call.callerLine}|${call.callerCol}|${callerName}`;
            let g = groups.get(key);
            if (!g) {
                g = { from: callHierarchyItem(callerName, "function", callerFile, call.callerLine, call.callerCol, fallbackUri ?? fallback, "caller"), fromRanges: [] };
                groups.set(key, g);
            }
            g.fromRanges.push({
                start: { line: Number(call.callLine) || 0, character: Number(call.callCol) || 0 },
                end: { line: Number(call.callLine) || 0, character: (Number(call.callCol) || 0) + String(call.name ?? "").length },
            });
        }
    };
    /* 调用点必然含被调名：按文本预筛，每个命中文件只需一次 --refs-json
     * （整棵标准库的解析开销让无过滤的全工作区扫描超时） */
    const name = String(data.name);
    const declFile = String(data.declFile ?? "");
    /* 标准库不引用工作区代码：目标在工作区时跳过标准库文件 */
    const skipStdlib = !isUnderStdlib(declFile);
    for (const [uri, doc] of documents) {
        if (skipStdlib && isUnderStdlib(doc.filePath)) continue;
        if (!String(doc.text ?? "").includes(name)) continue;
        add(await documentCallsFor(uri), uri);
    }
    let scanned = 0;
    for (const file of collectWorkspaceFiles()) {
        if (scanned >= WS_MAX_REF_FILES) break;
        if (skipStdlib && isUnderStdlib(file)) continue;
        let openUri = null;
        for (const [uri, doc] of documents) if (doc.filePath === file) { openUri = uri; break; }
        if (openUri) continue;                 /* 已在上面的打开文档循环里处理 */
        let text = null;
        try { text = readFileSync(file, "utf8"); } catch { continue; }
        if (!text.includes(name)) continue;
        scanned++;
        add(await diskCallsFor(file), null);
    }
    respond(id, [...groups.values()]);
}

/* 在工作区索引里找声明了 package + namespace 的源文件（import 链接目标） */
async function findFileForNamespace(pkg, ns) {
    const index = await buildWorkspaceIndex();
    const pkgRe = new RegExp("\\bpackage\\s+" + escapeRegExp(pkg) + "\\s*;");
    const nsRe = new RegExp("\\bnamespace\\s+" + escapeRegExp(ns) + "\\s*;");
    for (const [file, text] of index.files) {
        if (pkgRe.test(text) && nsRe.test(text)) return file;
    }
    return null;
}

/* 文档链接：`import a.b.ns[::member];` 若能定位到工作区里的同名 package/namespace 源文件，
 * 返回指向该文件的 DocumentLink（标准库/系统库不在工作区索引里 → 不生成链接） */
/* 工作区所有文件的语义引用（当前打开文档用内存文本，闭文件走磁盘缓存）
 * names 非空时只扫文本里出现这些名字的文件：引用所在文件必然含被引名，
 * 每个文件一次 --refs-json，整库扫描会超时 */
async function allWorkspaceRefs(names) {
    const wanted = (Array.isArray(names) ? names : []).filter(Boolean);
    const mentions = (text) => !wanted.length || wanted.some((n) => String(text ?? "").includes(n));
    const out = [];
    const seenFiles = new Set();
    for (const [uri, doc] of documents) {
        if (!mentions(doc.text)) continue;
        const refs = await documentRefsFor(uri);
        out.push({ uri, file: doc.filePath ?? "", refs: refs ?? [] });
        if (doc.filePath) seenFiles.add(doc.filePath);
    }
    let scanned = 0;
    for (const file of collectWorkspaceFiles()) {
        if (seenFiles.has(file)) continue;
        if (scanned >= WS_MAX_REF_FILES) break;
        let text = null;
        try { text = readFileSync(file, "utf8"); } catch { continue; }
        if (!mentions(text)) continue;
        scanned++;
        const refs = await refsForDiskFile(file);
        out.push({ uri: pathToFileURL(file).href, file, refs: refs ?? [] });
    }
    return out;
}

const CODE_LENS_KIND = { class: "类", abstractClass: "抽象类", interface: "接口", enum: "枚举", function: "函数", method: "方法" };

/* 代码镜头：声明级符号的「N 处引用」，resolve 时统计工作区引用 */
async function handleCodeLens(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, []);
/* referenceCounts 开启时引用数已作为行内提示显示在签名右侧 ⇒ 不发代码镜头
 * （同一信息会同时出现在行上方与行尾）；关闭该设置退回代码镜头 */
    if (inlayReferenceCounts) return respond(id, []);
    const symbols = (await documentSymbolsFor(uri)) ?? [];
    const lenses = [];
    for (const sym of symbols) {
        if (!(sym.kind in CODE_LENS_KIND)) continue;
        const line = Number(sym.line) || 0;
        const col = Number(sym.col) || 0;
        lenses.push({
            range: { start: { line, character: 0 }, end: { line, character: 0 } },
            data: { name: sym.name, kind: sym.kind, file: doc.filePath ?? "", line, col, uri },
        });
    }
    respond(id, lenses);
}

async function handleResolveCodeLens(id, params) {
    const lens = params ?? {};
    const data = lens.data;
    if (!data?.name) return respond(id, { ...lens, title: "" });
    const target = { name: data.name, file: data.file, line: Number(data.line) || 0, col: Number(data.col) || 0 };
    let count = 0;
    const locations = [];
    for (const entry of await allWorkspaceRefs([target.name])) {
        for (const ref of entry.refs ?? []) {
            if (ref.name !== target.name) continue;
            if (Number(ref.declLine) !== target.line || Number(ref.declCol) !== target.col) continue;
            if (target.file && ref.declFile && ref.declFile !== target.file) continue;
            count++;
            if (locations.length < 200) {
                const locUri = isSourcePath(ref.file) ? pathToFileURL(ref.file).href : entry.uri;
                const line = Number(ref.line) || 0, col = Number(ref.col) || 0;
                locations.push({
                    uri: locUri,
                    range: { start: { line, character: col }, end: { line, character: col + String(ref.name ?? "").length } },
                });
            }
        }
    }
    const label = CODE_LENS_KIND[data.kind] ?? "符号";
    const title = `${label} · ${count} 处引用`;
    respond(id, {
        ...lens,
        title,
        command: {
            title,
            command: "mortise.showReferences",
            arguments: [data.uri ?? (isSourcePath(data.file) ? pathToFileURL(data.file).href : data.uri), { line: target.line, character: target.col }, locations],
        },
    });
}

async function handleDocumentLink(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, []);
    const lines = doc.text.split("\n");
    const links = [];
    for (let line = 0; line < lines.length; line++) {
        const m = /^(\s*import\s+)([A-Za-z0-9_$.]+)(?:\s*::\s*(\*\*?|[A-Za-z0-9_$]+))?(\s*;)/.exec(lines[line]);
        if (!m) continue;
        const segs = m[2].split(".");
        if (segs.length < 2) continue;
        const ns = segs[segs.length - 1];
        const pkg = segs.slice(0, -1).join(".");
        const target = await findFileForNamespace(pkg, ns);
        if (!target) continue;
        const startCol = lines[line].indexOf(m[2]);
        links.push({
            range: {
                start: { line, character: startCol },
                end: { line, character: startCol + m[2].length },
            },
            target: pathToFileURL(target).href,
            tooltip: `${pkg}.${ns}${m[3] ? "::" + m[3] : ""}`,
        });
    }
    respond(id, links);
}

/* 工作区符号搜索：`workspace/symbol` 按名字子串过滤，定位信息来自工作区符号索引 */
async function handleWorkspaceSymbol(id, params) {
    const query = String(params?.query ?? "").trim();
    const index = await buildWorkspaceIndex();
    const out = [];
    for (const [name, entries] of index.byName) {
        if (query && !name.toLowerCase().includes(query.toLowerCase())) continue;
        for (const sym of entries) {
            const line = Number(sym.line) || 0;
            const col = Number(sym.col) || 0;
            out.push({
                name,
                kind: LSP_SYMBOL_KIND[sym.kind] ?? 13,
                location: {
                    uri: sym.uri,
                    range: { start: { line, character: col }, end: { line, character: col + name.length } },
                },
            });
            if (out.length >= 200) break;
        }
        if (out.length >= 200) break;
    }
    respond(id, out);
}

async function handleDocumentSymbol(id, params) {
    const uri = params?.textDocument?.uri;
    const symbols = await documentSymbolsFor(uri);
    if (!symbols) return respond(id, []);
    const tops = symbols.filter((s) => !s.container);
    const childrenOf = (name) => symbols.filter((s) => s.container === name);
    const detailOf = (s) => {
        const base = s.detail ?? "";
        const tp = Array.isArray(s.typeParams) && s.typeParams.length ? `<${s.typeParams.join(", ")}>` : "";
        return `${base}${tp}`;
    };
    respond(id, tops.map((s) => {
        const range = symbolRange(s);
        const children = childrenOf(s.name).map((m) => {
            const r = symbolRange(m);
            return { name: m.name, kind: LSP_SYMBOL_KIND[m.kind] ?? 13, detail: detailOf(m), range: r, selectionRange: r };
        });
        return {
            name: s.name,
            kind: LSP_SYMBOL_KIND[s.kind] ?? 13,
            detail: detailOf(s),
            range,
            selectionRange: range,
            ...(children.length ? { children } : {}),
        };
    }));
}

const TYPE_DEF_PRIMITIVES = new Set(["s32", "u32", "s64", "u64", "f32", "f64", "char", "bool", "ssize", "void", "null"]);

/* 引用类型串 → 可跳转的类名（去掉数组/指针/引用后缀与泛型实参） */
function baseTypeName(typeText) {
    let t = String(typeText ?? "").trim();
    if (!t) return "";
    t = t.replace(/[\s\[\]\*&]+$/, "").trim();
    const lt = t.indexOf("<");
    if (lt >= 0) t = t.slice(0, lt).trim();
    t = t.replace(/^(?:const|final)\s+/, "").trim();
    return t;
}

/* 类型定义：光标处引用的静态类型 → 类/接口/枚举声明（refs-json 的 `type` 字段） */
/* 基类/接口名（去泛型实参与空白） */
function hierarchyBaseName(text) {
    let t = String(text ?? "").trim();
    const lt = t.indexOf("<");
    if (lt >= 0) t = t.slice(0, lt).trim();
    return t.replace(/[\s\[\]\*&]+$/, "");
}

/* 反向索引：基类/接口名 → 实现（extends / implements 的类）符号 */
async function buildImplementationIndex() {
    if (implIndexCache) return implIndexCache;
    const index = await buildWorkspaceIndex();
    const map = new Map();
    const add = (base, sym) => {
        if (!base) return;
        if (!map.has(base)) map.set(base, []);
        map.get(base).push(sym);
    };
    for (const entries of index.byName.values()) {
        for (const sym of entries) {
            if (sym.parent) add(hierarchyBaseName(sym.parent), sym);
            for (const im of sym.implements ?? []) add(hierarchyBaseName(im), sym);
        }
    }
    implIndexCache = map;
    return map;
}

/* 类型层级项：类/接口/枚举声明 → TypeHierarchyItem */
function typeHierarchyItem(name, kind, uri, line, col) {
    const line0 = Number(line) || 0, col0 = Number(col) || 0;
    const len = String(name ?? "").length;
    return {
        name: String(name ?? ""),
        kind: LSP_SYMBOL_KIND[kind] ?? 5,
        uri,
        range: { start: { line: line0, character: col0 }, end: { line: line0, character: col0 + len } },
        selectionRange: { start: { line: line0, character: col0 }, end: { line: line0, character: col0 + len } },
        data: { name: String(name ?? ""), kind },
    };
}

const TYPE_HIERARCHY_KINDS = new Set(["class", "abstractClass", "interface", "enum"]);

async function findTypeSymbol(name, preferUri) {
    if (!name) return null;
    const localUri = preferUri && documents.has(preferUri) ? preferUri : null;
    if (localUri) {
        const local = (await documentSymbolsFor(localUri) ?? []).find((x) => x.name === name && TYPE_HIERARCHY_KINDS.has(x.kind));
        if (local) return { ...local, uri: localUri };
    }
    const index = await buildWorkspaceIndex();
    const entries = index.byName.get(name) ?? [];
    const hit = entries.find((x) => TYPE_HIERARCHY_KINDS.has(x.kind) && (!preferUri || x.uri === preferUri))
        ?? entries.find((x) => TYPE_HIERARCHY_KINDS.has(x.kind));
    return hit ?? null;
}

async function handlePrepareTypeHierarchy(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const offset = positionToOffset(doc.text, params.position);
    const word = wordAtOffset(doc.text, offset);
    if (!word) return respond(id, null);
    let sym = (await documentSymbolsFor(uri) ?? []).find((x) => x.name === word && TYPE_HIERARCHY_KINDS.has(x.kind));
    let symUri = uri;
    if (!sym) {
        const remote = await findTypeSymbol(word, uri);
        if (remote) { sym = remote; symUri = remote.uri; } else return respond(id, null);
    }
    respond(id, [typeHierarchyItem(sym.name, sym.kind, symUri, sym.line, sym.col)]);
}

async function handleTypeHierarchySupertypes(id, params) {
    const data = params?.item?.data;
    if (!data?.name) return respond(id, []);
    const sym = await findTypeSymbol(data.name, params.item.uri);
    if (!sym) return respond(id, []);
    const names = [];
    if (sym.parent) names.push(hierarchyBaseName(sym.parent));
    for (const im of sym.implements ?? []) names.push(hierarchyBaseName(im));
    const out = [];
    const seen = new Set();
    for (const n of names) {
        if (!n || seen.has(n)) continue;
        seen.add(n);
        const base = await findTypeSymbol(n, null);
        if (!base) continue;
        out.push(typeHierarchyItem(base.name, base.kind, base.uri, base.line, base.col));
    }
    respond(id, out);
}

async function handleTypeHierarchySubtypes(id, params) {
    const data = params?.item?.data;
    if (!data?.name) return respond(id, []);
    const map = await buildImplementationIndex();
    const out = [];
    const seen = new Set();
    for (const sym of map.get(data.name) ?? []) {
        const key = `${sym.uri}|${sym.line}|${sym.col}`;
        if (seen.has(key)) continue;
        seen.add(key);
        out.push(typeHierarchyItem(sym.name, sym.kind, sym.uri, sym.line, sym.col));
        if (out.length >= 200) break;
    }
    respond(id, out);
}

/* 接口/基类 → 实现类声明（extends / implements） */
async function handleImplementation(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const offset = positionToOffset(doc.text, params.position);
    const word = wordAtOffset(doc.text, offset);
    const refs = await documentRefsFor(uri);
    const hit = refAtPosition(refs, params.position);
    let target = "";
    if (hit) {
        if (hit.type) target = baseTypeName(hit.type);
        if (!target && (hit.kind === "class" || hit.kind === "interface" || hit.kind === "enum")) target = hit.name;
    }
    if (!target && word) target = word;
    if (!target) return respond(id, null);
    const map = await buildImplementationIndex();
    const out = [];
    const seen = new Set();
    for (const sym of map.get(target) ?? []) {
        const key = `${sym.uri}|${sym.line}|${sym.col}`;
        if (seen.has(key)) continue;
        seen.add(key);
        const line = Number(sym.line) || 0, col = Number(sym.col) || 0;
        out.push({
            uri: sym.uri,
            range: { start: { line, character: col }, end: { line, character: col + String(sym.name).length } },
        });
        if (out.length >= 200) break;
    }
    respond(id, out.length ? out : null);
}

async function handleTypeDefinition(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const refs = await documentRefsFor(uri);
    const hit = refAtPosition(refs, params.position);
    if (!hit || !hit.type) return respond(id, null);
    const base = baseTypeName(hit.type);
    if (!base || TYPE_DEF_PRIMITIVES.has(base)) return respond(id, null);
    const wantKinds = new Set(["class", "abstractClass", "interface", "enum"]);
    const local = (await documentSymbolsFor(uri) ?? []).find((x) => x.name === base && wantKinds.has(x.kind));
    if (local) {
        const line = Number(local.line) || 0, col = Number(local.col) || 0;
        return respond(id, [{
            uri,
            range: { start: { line, character: col }, end: { line, character: col + base.length } },
        }]);
    }
    const index = await buildWorkspaceIndex();
    const out = [];
    for (const sym of index.byName.get(base) ?? []) {
        if (!wantKinds.has(sym.kind)) continue;
        const line = Number(sym.line) || 0, col = Number(sym.col) || 0;
        out.push({
            uri: sym.uri,
            range: { start: { line, character: col }, end: { line, character: col + base.length } },
        });
        if (out.length >= 20) break;
    }
    respond(id, out.length ? out : null);
}

async function handleDefinition(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const offset = positionToOffset(doc.text, params.position);
    const word = wordAtOffset(doc.text, offset);
    if (!word) return respond(id, null);
    /* 语义引用优先：精确定位到声明（区分同名局部/字段/方法） */
    const refs = await documentRefsFor(uri);
    const hitRef = refAtPosition(refs, params.position);
    if (hitRef) {
        const declUri = refDeclUri(hitRef, doc, uri);
        if (declUri) return respond(id, { uri: declUri, range: refDeclRange(hitRef) });
        /* 声明在 .o/.lib（外部库）：无源码位置 → 回退工作区索引/符号 */
    }
    const symbols = await documentSymbolsFor(uri);
    if (!symbols) return respond(id, null);
    const localMatches = symbols.filter((s) => s.name === word);
    if (localMatches.length) {
        const locations = localMatches.map((s) => symbolLocation(s, uri));
        return respond(id, locations.length === 1 ? locations[0] : locations);
    }
    /* 当前文档没有：查工作区符号索引（跨文件定义）；未命中的话重建一次（覆盖运行期新建的文件） */
    let index = await buildWorkspaceIndex();
    let remote = index.byName.get(word) ?? [];
    if (!remote.length) {
        workspaceIndex = { built: false, building: null, byName: new Map(), files: new Map(), namespacesByFile: new Map() };
        index = await buildWorkspaceIndex();
        remote = index.byName.get(word) ?? [];
    }
    if (!remote.length) return respond(id, null);
    const locations = remote.map((sym) => ({
        uri: sym.uri,
        range: {
            start: { line: Number(sym.line) || 0, character: Number(sym.col) || 0 },
            end: { line: Number(sym.line) || 0, character: (Number(sym.col) || 0) + String(sym.name).length },
        },
    }));
    respond(id, locations.length === 1 ? locations[0] : locations);
}

/* 解析名字的声明：当前文档优先；查工作区符号索引（跨文件） */
async function resolveDeclaration(uri, word) {
    const local = await documentSymbolsFor(uri);
    const localMatches = (local ?? []).filter((s) => s.name === word);
    if (localMatches.length) {
        return localMatches.map((s) => ({ sym: s, uri, local: true }));
    }
    const index = await buildWorkspaceIndex();
    const remote = index.byName.get(word) ?? [];
    return remote.map((s) => ({ sym: s, uri: s.uri, local: false }));
}

/* 当前文档 + 工作区索引里的全部文本（用于跨文件 references/rename；同一路径去重） */
async function occurrenceTexts(uri) {
    const doc = documents.get(uri);
    const out = [];
    const seen = new Set();
    if (doc?.filePath) seen.add(doc.filePath);
    if (doc) out.push({ uri, text: doc.text });
    const index = await buildWorkspaceIndex();
    for (const [file, text] of index.files) {
        if (seen.has(file)) continue;
        out.push({ uri: pathToFileURL(file).href, text });
    }
    return out;
}

async function handleReferences(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, []);
    const offset = positionToOffset(doc.text, params.position);
    const word = wordAtOffset(doc.text, offset);
    if (!word) return respond(id, []);
    const refs = await documentRefsFor(uri);
    const hitRef = refAtPosition(refs, params.position);
    if (hitRef && refDeclUri(hitRef, doc, uri)) {
        /* 精确模式：按声明身份跨文件收集（含声明位置；注释/字符串不计、同名不同作用域不混淆） */
        const includeDeclaration = params?.context?.includeDeclaration !== false;
        const locs = await collectIdentityRefs(hitRef, refs, doc, uri);
        const filtered = includeDeclaration
            ? locs
            : locs.filter((l) => !(l.uri === refDeclUri(hitRef, doc, uri)
                && l.range.start.line === Number(hitRef.declLine)
                && l.range.start.character === Number(hitRef.declCol)));
        return respond(id, filtered);
    }
    const declarations = await resolveDeclaration(uri, word);
    if (!declarations.length) return respond(id, []);
    const includeDeclaration = params?.context?.includeDeclaration !== false;
    const samePlace = (loc, range) => loc.uri === range.uri
        && loc.sym.line === range.start.line && loc.sym.col === range.start.character;
    const results = [];
    for (const { uri: fileUri, text } of await occurrenceTexts(uri)) {
        for (const range of identifierOccurrences(text, word)) {
            const decl = declarations.find((d) => samePlace(d, { uri: fileUri, ...range }));
            if (!includeDeclaration && decl) continue;
            results.push({ uri: fileUri, range });
        }
    }
    respond(id, results);
}

/* 光标是否落在「本文件声明」的位置：局部变量/形参/泛型类型参数在 symbols-json 里没有条目，
 * 但 refs-json 的每条引用都带声明行列（其中局部变量/形参/类型参数的声明列是名字起始列） */
function refDeclAtPosition(refs, doc, position, name) {
    if (!doc?.filePath || !name) return null;
    for (const r of refs ?? []) {
        if (String(r?.name ?? "") !== name) continue;
        if (String(r?.declFile ?? "") !== doc.filePath) continue;
        const line = Number(r.declLine) || 0;
        const col = Number(r.declCol) || 0;
        if (line !== Number(position?.line)) continue;
        if (position.character >= col && position.character < col + name.length) return r;
    }
    return null;
}

/* 光标是否落在声明级符号（类/接口/枚举/函数/字段/方法/枚举常量…）的名字上：
 * symbols-json 的 col 是声明起始列（可能落在修饰符/关键字上），按「同一行 + 同名」判断即可 */
function symbolDeclAtPosition(symbols, position, name) {
    for (const sym of symbols ?? []) {
        if (String(sym?.name ?? "") !== name) continue;
        if (Number(sym.line) !== Number(position?.line)) continue;
        return sym;
    }
    return null;
}

/* 重命名预览：仅对可重命名的符号返回精确 range（光标所在标识符），其余返回 null（客户端显示不可重命名）
 * 可重命名判定与 handleRename 的路径一致：① 光标在引用上（跨文件声明以 refs-json 能否定位到源码为准）；
 * ② 光标在声明级符号名字上；③ 光标在局部变量/形参/类型参数的声明上 */
async function handlePrepareRename(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    if (!doc) return respond(id, null);
    const offset = positionToOffset(doc.text, params.position);
    const word = wordRangeAt(doc, offset);
    if (!word) return respond(id, null);
    const result = { range: { start: word.start, end: word.end }, placeholder: word.name };
    const refs = await documentRefsFor(uri);
    const hitRef = refAtPosition(refs, params.position);
    if (hitRef && refDeclUri(hitRef, doc, uri)) return respond(id, result);
    if (symbolDeclAtPosition(await documentSymbolsFor(uri), params.position, word.name)) return respond(id, result);
    if (refDeclAtPosition(refs, doc, params.position, word.name)) return respond(id, result);
    respond(id, null);
}

async function handleRename(id, params) {
    const uri = params?.textDocument?.uri;
    const doc = documents.get(uri);
    const newName = String(params?.newName ?? "");
    if (!doc) return respond(id, null);
    if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(newName)) {
        return respondError(id, -32602, `invalid identifier: ${newName}`);
    }
    const offset = positionToOffset(doc.text, params.position);
    const word = wordAtOffset(doc.text, offset);
    if (!word) return respond(id, null);
    const refs = await documentRefsFor(uri);
    const hitRef = refAtPosition(refs, params.position);
    if (hitRef && refDeclUri(hitRef, doc, uri)) {
        /* 精确模式：按声明身份跨文件收集；声明在随附 stdlib（仓库文件）时只改当前文档，避免动标准库 */
        const stdlibDecl = isUnderStdlib(hitRef.declFile);
        const editsByUri = new Map();
        const addEdit = (locUri, range) => {
            if (stdlibDecl && locUri !== uri) return;
            const list = editsByUri.get(locUri) ?? [];
            if (list.some((e) => e.range.start.line === range.start.line &&
                              e.range.start.character === range.start.character)) return;
            list.push({ range, newText: newName });
            editsByUri.set(locUri, list);
        };
        if (!stdlibDecl) {
            for (const loc of await collectIdentityRefs(hitRef, refs, doc, uri)) addEdit(loc.uri, loc.range);
        } else {
            addEdit(uri, refDeclRange(hitRef));
            for (const r of refs ?? []) if (refIdentity(r) === refIdentity(hitRef)) addEdit(uri, refRange(r));
        }
        if (!editsByUri.size) return respond(id, null);
        const changes = {};
        for (const [u, edits] of editsByUri) changes[u] = edits;
        return respond(id, { changes });
    }
    const declarations = await resolveDeclaration(uri, word);
    if (!declarations.length) return respond(id, null);
    const changes = {};
    for (const { uri: fileUri, text } of await occurrenceTexts(uri)) {
        const edits = identifierOccurrences(text, word).map((range) => ({ range, newText: newName }));
        if (edits.length) changes[fileUri] = edits;
    }
    if (!Object.keys(changes).length) return respond(id, null);
    respond(id, { changes });
}

function cleanDirs(list) {
    if (!Array.isArray(list)) return [];
    return list.filter((d) => typeof d === "string" && d.trim()).map(String);
}

/* 由 baseArgs + 库目录重建传给编译器的参数（初始化与 didChangeConfiguration 共用） */
function rebuildCompilerArgs() {
    compilerArgs = Array.isArray(baseArgs) ? baseArgs.map(String) : [];
    for (const d of initLibdirs) compilerArgs.push("--libdir", d);
    for (const d of initSyslibdirs) compilerArgs.push("--syslibdir", d);
}

/* 配置/编译器变化后丢弃工作区索引、标准库符号索引与语义引用缓存，并对已打开文档重跑诊断 */
function invalidateWorkspaceCaches() {
    nsPathsCache = null;
    implIndexCache = null;
    unusedImportScanCache = null;
    workspaceIndex = { built: false, building: null, byName: new Map(), files: new Map(), namespacesByFile: new Map() };
    resetStdlibIndex();
    refsCache.clear();
    refsDiskCache.clear();
    refsDocBuilding.clear();
    refsDiskBuilding.clear();
    refsInputsCache = null;
    tokensCache.clear();
    for (const uri of documents.keys()) scheduleDiagnostics(uri);
}

/* 应用客户端设置（`workspace/didChangeConfiguration`）：支持 mortise.* 或根对象两种形状 */
function applyConfiguration(settings) {
    const cfg = (settings && typeof settings === "object" && settings.mortise && typeof settings.mortise === "object")
        ? settings.mortise
        : settings;
    if (!cfg || typeof cfg !== "object") return;
    if (typeof cfg.compilerPath === "string") {
        initOptions.compilerPath = cfg.compilerPath;
        const found = compilerApi.locateCompiler({ configuredPath: cfg.compilerPath, workspaceFolders });
        compilerPath = found?.path ?? null;
    }
    if (typeof cfg.stdlibDir === "string") initOptions.stdlibDir = cfg.stdlibDir;
    if (Array.isArray(cfg.args)) baseArgs = cfg.args;
    if (Array.isArray(cfg.libdirs)) initLibdirs = cleanDirs(cfg.libdirs);
    if (Array.isArray(cfg.syslibdirs)) initSyslibdirs = cleanDirs(cfg.syslibdirs);
    if (cfg.inlayHints && typeof cfg.inlayHints === "object") {
        inlayKeywordNames = cfg.inlayHints.keywordNames === true;
        inlayParamNames = cfg.inlayHints.parameterNames === true;
    if (typeof cfg.inlayHints.referenceCounts === "boolean") inlayReferenceCounts = cfg.inlayHints.referenceCounts;
    }
    if (cfg.formatting && typeof cfg.formatting === "object") {
        formatLineWidth = Number(cfg.formatting.lineWidth) || 0;
        formatAlignCaseValues = cfg.formatting.alignCaseValues === true;
    }
    rebuildCompilerArgs();
    invalidateWorkspaceCaches();
    log("configuration updated");
}


/* 工作区文件系统变更（客户端 watcher 上报）：丢弃库/索引/引用缓存，让后续请求重建 */
/* workspace/didRenameFiles：旧路径的文档（若有打开）按新 URI 重新登记，并让所有缓存在下次
 * 请求时重建（工作区索引、文档链接、命名空间表、引用缓存） */
function handleRenamedFiles(params) {
    const files = Array.isArray(params?.files) ? params.files : [];
    if (!files.length) return;
    for (const entry of files) {
        const oldUri = entry?.oldUri;
        const newUri = entry?.newUri;
        if (!oldUri || !newUri) continue;
        const doc = documents.get(oldUri);
        if (doc) {
            documents.delete(oldUri);
            documents.set(newUri, { ...doc, filePath: uriToPath(newUri) });
            pendingTimers.delete(oldUri);
            diagnosticsCache.delete(oldUri);
            /* 旧 URI 上发布的诊断清空（文件已不在原路径） */
            notify("textDocument/publishDiagnostics", { uri: oldUri, diagnostics: [] });
        }
        /* 打开文档的语义缓存是按 uri 存的 → 一并迁移/清理 */
        symbolCache.delete(oldUri);
        refsCache.delete(oldUri);
        tokensCache.delete(oldUri);
    }
    invalidateWorkspaceCaches();
    log("renamed files:", files.length);
}

function handleWatchedFiles(params) {
    const changes = Array.isArray(params?.changes) ? params.changes : [];
    if (!changes.length) return;
    invalidateWorkspaceCaches();
    log("watched files changed:", changes.length);
}

function handleInitialize(id, params) {
    const folders = Array.isArray(params?.workspaceFolders)
        ? params.workspaceFolders.map((f) => uriToPath(f?.uri)).filter(Boolean)
        : [];
    workspaceFolders = folders;
    initOptions = params?.initializationOptions ?? {};
    const options = {
        configuredPath: initOptions.compilerPath ?? "",
        workspaceFolders: folders,
    };
    const found = compilerApi.locateCompiler(options);
    compilerPath = found?.path ?? null;
    baseArgs = Array.isArray(initOptions.args) ? initOptions.args.map(String) : [];
    initLibdirs = cleanDirs(initOptions.libdirs);
    initSyslibdirs = cleanDirs(initOptions.syslibdirs);
    rebuildCompilerArgs();
    inlayKeywordNames = initOptions?.inlayHints?.keywordNames === true;
    inlayParamNames = initOptions?.inlayHints?.parameterNames === true;
    inlayReferenceCounts = initOptions?.inlayHints?.referenceCounts !== false;
    formatLineWidth = Number(initOptions?.formatting?.lineWidth) || 0;
    formatAlignCaseValues = initOptions?.formatting?.alignCaseValues === true;
    log("compiler:", compilerPath ?? "<not found>");

    respond(id, {
        capabilities: {
            textDocumentSync: 1,               /* Full */
            hoverProvider: true,
            completionProvider: { triggerCharacters: [".", ":", "<"], resolveProvider: false },
            documentSymbolProvider: true,
            definitionProvider: true,
            referencesProvider: true,
            renameProvider: { prepareProvider: true },
            typeDefinitionProvider: true,
            implementationProvider: true,
            typeHierarchyProvider: true,
            semanticTokensProvider: {
                legend: { tokenTypes: SEMANTIC_TYPES, tokenModifiers: [] },
                full: { delta: true },
            },
            inlayHintProvider: true,
            documentFormattingProvider: true,
            documentRangeFormattingProvider: true,
            documentOnTypeFormattingProvider: { firstTriggerCharacter: "\n", moreTriggerCharacter: ["}"] },
            documentHighlightProvider: true,
            signatureHelpProvider: { triggerCharacters: ["(", ","] },
            workspaceSymbolProvider: true,
            foldingRangeProvider: true,
            selectionRangeProvider: true,
            codeActionProvider: true,
            callHierarchyProvider: true,
            documentLinkProvider: { resolveProvider: false },
            codeLensProvider: { resolveProvider: true },
            diagnosticProvider: { interFileDependencies: false, workspaceDiagnostics: true },
            workspace: {
                fileOperations: {
                    willRename: { filters: [{ scheme: "file", pattern: { glob: "**/*.{mortise,mor}" } }] },
                    didRename: { filters: [{ scheme: "file", pattern: { glob: "**/*.{mortise,mor}" } }] },
                },
            },
        },
        serverInfo: { name: SERVER_NAME, version: SERVER_VERSION },
    });
}

function refsStats() {
    return {
        refs: {
            builds: refsBuildCount,
            docBuilds: refsDocBuildCount,
            diskBuilds: refsDiskBuildCount,
            diskCacheSize: refsDiskCache.size,
            active: refsBuildActive,
            queued: refsBuildQueue.length,
            docBuilding: refsDocBuilding.size,
            diskBuilding: refsDiskBuilding.size,
        },
        memory: process.memoryUsage(),
    };
}

function dispatch(message) {
    const method = message?.method;
    const id = message?.id;
    const isRequest = id !== undefined && id !== null;
    try {
        if (method === "initialize") return handleInitialize(id, message.params);
        if (method === "initialized") { initialized = true; return; }
        if (method === "workspace/didChangeConfiguration") { applyConfiguration(message.params?.settings); return; }
        if (method === "workspace/didChangeWatchedFiles") { handleWatchedFiles(message.params); return; }
/* 文件重命名（LSP 3.16 fileOperations）：Mortise 的 import 走 package/namespace 而非路径，
 * 重命名源文件通常不改 import；工作区索引、文档链接（命名空间→文件）与各种缓存都要失效
 * willRenameFiles 恒返回 null：不需要额外的文件级重命名编辑 */
        if (method === "workspace/willRenameFiles") { respond(id, null); return; }
        if (method === "workspace/didRenameFiles") { handleRenamedFiles(message.params); return; }
        if (method === "shutdown") { shuttingDown = true; return respond(id, null); }
        if (method === "exit") return process.exit(shuttingDown ? 0 : 1);

        if (method === "textDocument/didOpen") return openDocument(message.params);
        if (method === "textDocument/didChange") return changeDocument(message.params);
        if (method === "textDocument/didSave") return scheduleDiagnostics(message.params?.textDocument?.uri);
        if (method === "textDocument/didClose") return closeDocument(message.params);

        if (method === "textDocument/hover") return handleHover(id, message.params);
        if (method === "textDocument/completion") return handleCompletion(id, message.params);
        if (method === "textDocument/documentSymbol") return handleDocumentSymbol(id, message.params);
        if (method === "textDocument/definition") return handleDefinition(id, message.params);
        if (method === "textDocument/typeDefinition") return handleTypeDefinition(id, message.params);
        if (method === "textDocument/implementation") return handleImplementation(id, message.params);
        if (method === "textDocument/prepareTypeHierarchy") return handlePrepareTypeHierarchy(id, message.params);
        if (method === "typeHierarchy/supertypes") return handleTypeHierarchySupertypes(id, message.params);
        if (method === "typeHierarchy/subtypes") return handleTypeHierarchySubtypes(id, message.params);
        if (method === "textDocument/references") return handleReferences(id, message.params);
        if (method === "textDocument/prepareRename") return handlePrepareRename(id, message.params);
        if (method === "textDocument/rename") return handleRename(id, message.params);
        if (method === "textDocument/semanticTokens/full") return handleSemanticTokensFull(id, message.params);
        if (method === "textDocument/semanticTokens/full/delta") return handleSemanticTokensFullDelta(id, message.params);
        if (method === "textDocument/inlayHint") return handleInlayHint(id, message.params);
        if (method === "textDocument/diagnostic") return handlePullDiagnostics(id, message.params);
        if (method === "workspace/diagnostic") return handleWorkspaceDiagnostic(id, message.params);
        if (method === "textDocument/formatting") return handleFormatting(id, message.params);
        if (method === "textDocument/rangeFormatting") return handleRangeFormatting(id, message.params);
        if (method === "textDocument/onTypeFormatting") return handleOnTypeFormatting(id, message.params);
        if (method === "textDocument/documentHighlight") return handleDocumentHighlight(id, message.params);
        if (method === "textDocument/signatureHelp") return handleSignatureHelp(id, message.params);
        if (method === "workspace/symbol") return handleWorkspaceSymbol(id, message.params);
        if (method === "textDocument/prepareCallHierarchy") return handlePrepareCallHierarchy(id, message.params);
        if (method === "callHierarchy/incomingCalls") return handleIncomingCalls(id, message.params);
        if (method === "callHierarchy/outgoingCalls") return handleOutgoingCalls(id, message.params);
        if (method === "textDocument/foldingRange") return handleFoldingRange(id, message.params);
        if (method === "textDocument/selectionRange") return handleSelectionRange(id, message.params);
        if (method === "textDocument/documentLink") return handleDocumentLink(id, message.params);
        if (method === "textDocument/codeLens") return handleCodeLens(id, message.params);
        if (method === "codeLens/resolve") return handleResolveCodeLens(id, message.params);
        if (method === "textDocument/codeAction") return handleCodeAction(id, message.params);
        /* 内部诊断：引用构建计数与缓存规模（端到端门禁用） */
        if (method === "mortise/stats") return respond(id, refsStats());
        if (method === "mortise/resetStats") {
            refsBuildCount = 0;
            refsDocBuildCount = 0;
            refsDiskBuildCount = 0;
            return respond(id, true);
        }

        if (isRequest) return respondError(id, -32601, `method not found: ${method}`);
        /* 未知通知：忽略（LSP 允许客户端发扩展通知） */
    } catch (err) {
        log("dispatch error:", err?.stack ?? err);
        if (isRequest) respondError(id, -32603, String(err?.message ?? err));
    }
}

/* ---------- 启动 ---------- */

if (typeof process.stdin?.on === "function") {
    createMessageReader(
        process.stdin,
        (message) => {
            log("recv:", message?.method ?? message?.id);
            dispatch(message);
        },
        (err) => log("protocol error:", err?.message ?? err),
    );
    process.stdin.on("end", () => { process.exit(shuttingDown ? 0 : 1); });
}
