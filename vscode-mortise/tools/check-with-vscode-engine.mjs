#!/usr/bin/env node
/*
 * 用 VS Code 自带的 TextMate + Oniguruma 引擎验证 grammar
 *
 * 为什么需要它：JS 正则与 Oniguruma 不等价 —— 一条 Oniguruma 判非法的正则会让**整份 grammar**
 * 编译失败，症状是「全文件都不着色」，而只按 JS 正则模拟的自检看不出来（真实踩过：`[(){}[\];,]`）
 *
 * 引擎从 VS Code 安装目录的 `node_modules.asar` 里就地抽出（不联网、不装依赖），
 * 找不到 VS Code 时打印「跳过」并以 0 退出
 *
 * 用法：node tools/check-with-vscode-engine.mjs [--corpus]
 */

import { execFileSync } from "node:child_process";
import { createRequire } from "node:module";
import { existsSync, mkdirSync, readFileSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);

/* ---------- 定位 VS Code 的引擎 ---------- */

const APP_CANDIDATES = [
    "/usr/share/code/resources/app",
    "/usr/lib/code/resources/app",
    "/opt/visual-studio-code/resources/app",
    join(process.env.HOME ?? "", ".local/share/code/resources/app"),
    "/Applications/Visual Studio Code.app/Contents/Resources/app",
];

function findEngine() {
    for (const app of APP_CANDIDATES) {
        const asar = join(app, "node_modules.asar");
        if (existsSync(asar)) return { app, asar };
    }
    return null;
}

/* asar：头 16 字节里第 2 个 uint32 是 pickle 大小，JSON 从 offset 16 开始，内容基址 8 + pickle */
function extractFromAsar(asarPath, wanted, outDir) {
    const data = readFileSync(asarPath);
    const pickleSize = data.readUInt32LE(4);
    const jsonLen = data.readUInt32LE(12);
    const tree = JSON.parse(data.subarray(16, 16 + jsonLen).toString("utf8"));
    const base = 8 + pickleSize;
    const found = [];
    const walk = (node, prefix) => {
        for (const [name, child] of Object.entries(node.files ?? {})) {
            const p = `${prefix}/${name}`;
            if (child.files) { walk(child, p); continue; }
            if (!wanted.some((w) => p.includes(w))) continue;
            if (typeof child.offset !== "string") continue;   /* unpacked：另有目录 */
            const dest = join(outDir, p.replace(/^\//, ""));
            mkdirSync(dirname(dest), { recursive: true });
            writeFileSync(dest, data.subarray(base + Number(child.offset), base + Number(child.offset) + child.size));
            found.push(dest);
        }
    };
    walk(tree, "");
    return found;
}

const engine = findEngine();
if (!engine) {
    console.log("跳过：未找到 VS Code 安装目录（node_modules.asar）");
    process.exit(0);
}

const work = "/tmp/mortise-grammar-engine";
rmSync(work, { recursive: true, force: true });
mkdirSync(work, { recursive: true });
const files = extractFromAsar(engine.asar, ["vscode-textmate/release/main.js", "vscode-oniguruma/release/main.js"], work);
if (files.length < 2) {
    console.log(`跳过：asar 里没有完整引擎（找到 ${files.length} 个文件）`);
    process.exit(0);
}
const wasmPath = [
    join(engine.app, "node_modules.asar.unpacked/vscode-oniguruma/release/onig.wasm"),
    join(work, "vscode-oniguruma/release/onig.wasm"),
].find((p) => existsSync(p));
if (!wasmPath) {
    console.log("跳过：找不到 onig.wasm");
    process.exit(0);
}

const vsctm = require(join(work, "vscode-textmate/release/main.js"));
const onig = require(join(work, "vscode-oniguruma/release/main.js"));

/* ---------- 规范词表 ---------- */

const spec = readFileSync(resolve(root, "..", "mortise-spec.md"), "utf8");
const kwSection = spec.slice(spec.indexOf("### 2.3 关键字"));
const specKw = kwSection
    .slice(kwSection.indexOf("```") + 3, kwSection.indexOf("```", kwSection.indexOf("```") + 3))
    .split(/\s+/).filter(Boolean);
const tySection = spec.slice(spec.indexOf("### 3.1 基础类型"), spec.indexOf("### 3.2"));
const specTy = [...new Set([...tySection.matchAll(/^\|\s*`([a-z0-9]+)`\s*\|/gm)].map((m) => m[1]).concat(["uptr", "sptr"]))];

/* ---------- 分词 ---------- */

const GRAMMAR = resolve(root, "syntaxes/mortise.tmLanguage.json");
const KEYWORD = /^(keyword|storage\.type|storage\.modifier|constant\.language|variable\.language)/;
const SKIP = /^(comment|string|constant\.character)/;

const wasm = readFileSync(wasmPath);
await onig.loadWASM(wasm.buffer.slice(wasm.byteOffset, wasm.byteOffset + wasm.byteLength));
const registry = new vsctm.Registry({
    onigLib: Promise.resolve({
        createOnigScanner: (patterns) => new onig.OnigScanner(patterns),
        createOnigString: (s) => new onig.OnigString(s),
    }),
    loadGrammar: async () => vsctm.parseRawGrammar(readFileSync(GRAMMAR, "utf8"), GRAMMAR),
});
const grammar = await registry.loadGrammar("source.mortise");
if (!grammar) {
    console.log("错误：grammar 加载失败");
    process.exit(1);
}

function tokenize(path) {
    const text = readFileSync(path, "utf8");
    const lines = text.split("\n");
    const starts = [];
    let at = 0;
    for (const line of lines) { starts.push(at); at += line.length + 1; }
    const spans = [];
    let stack = vsctm.INITIAL;
    lines.forEach((line, i) => {
        const r = grammar.tokenizeLine(line, stack);
        stack = r.ruleStack;
        for (const t of r.tokens) spans.push({ start: starts[i] + t.startIndex, end: starts[i] + t.endIndex, scopes: t.scopes.slice(1) });
    });
    return { text, spans };
}

function spanAt(spans, pos) {
    let lo = 0, hi = spans.length - 1, hit = null;
    while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        if (spans[mid].start <= pos) { hit = spans[mid]; lo = mid + 1; } else hi = mid - 1;
    }
    return hit && pos < hit.end ? hit : null;
}

const problems = [];
const check = (path, { coverage }) => {
    const { text, spans } = tokenize(path);
    const scoped = spans.filter((s) => s.scopes.length > 0).length;
    if (scoped === 0) {
        problems.push(`${path}: 整份文件没有任何 token 命中（grammar 很可能编译失败）`);
        return;
    }
    let covered = 0;
    for (const word of [...specKw, ...specTy]) {
        for (const m of text.matchAll(new RegExp(`\\b${word}\\b`, "g"))) {
            const span = spanAt(spans, m.index);
            const scope = span ? span.scopes.join(" ") : "";
            if (SKIP.test(scope)) continue;
            if (!KEYWORD.test(scope)) {
                problems.push(`${path}: 词 ${word} 落在 ${scope || "(无 scope)"}`);
                continue;
            }
            covered++;
        }
    }
    if (coverage && covered === 0) problems.push(`${path}: 没有任何规范词被高亮`);
    return scoped;
};

const sampleDir = resolve(root, "samples");
let scoped = 0;
for (const f of readdirSync(sampleDir).filter((f) => f.endsWith(".mortise")).sort()) {
    scoped += check(resolve(sampleDir, f), { coverage: true });
}
console.log(`· 样例：${readdirSync(sampleDir).filter((f) => f.endsWith(".mortise")).length} 个文件，命中 token ${scoped}`);

if (process.argv.includes("--corpus")) {
    const testsDir = resolve(root, "..", "compiler", "tests");
    const walk = (dir) => readdirSync(dir, { withFileTypes: true }).flatMap((e) =>
        e.isDirectory() ? walk(join(dir, e.name)) : [join(dir, e.name)]);
    const files = walk(testsDir).filter((f) => f.endsWith(".mortise"));
    let n = 0;
    for (const f of files) n += check(f, { coverage: false });
    console.log(`· 语料：${files.length} 个用例，命中 token ${n}`);
}

if (problems.length) {
    for (const p of problems.slice(0, 10)) console.log(`错误：${p}`);
    console.log(`真实引擎校验失败：${problems.length} 项`);
    process.exit(1);
}
console.log("真实引擎校验通过（VS Code 自带 textmate + oniguruma）");
void execFileSync;
