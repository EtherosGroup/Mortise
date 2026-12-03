#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 标准库定位自检：逐条锁定 `src/stdlib.js` 的发现顺序
 *
 *  1 显式设置优先（且容忍给到仓库根 / `stdlib` / `mortise` 层级，迁移前的 `mortise/lang` 也向上归一）
 *  2 环境变量次之
 *  3 工作区根下的 `stdlib/mortise`（**递归**探测：根下只有子目录，没有直接的 .mortise）
 *  4 编译器上两级（仓库布局 `compiler/build/mortisec`）
 *  5 扩展目录上两级（扩展在仓库内时即仓库根）
 *  6 都没有时返回 null 且 `tried` 记录尝试过的位置（供提示文案）
 *  7 `describeStdlib` 文案在命中/未命中两种情况下都可用
 *
 * 用法：cd vscode-mortise && node tools/check-stdlib-detect.mjs
 */
import * as fs from "node:fs";
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const repoRoot = resolve(root, "..");
const require = createRequire(import.meta.url);
const stdlib = require(resolve(root, "src", "stdlib.js"));

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const realStdlib = join(repoRoot, "stdlib", "mortise");
const legacyStdlib = join(realStdlib, "lang");
const realCompiler = join(repoRoot, "compiler", "build", "mortisec");

/* ---------- 1 显式设置 / 环境变量 / 层级容错 ---------- */
let before = problems.length;
{
    const cases = [
        ["直接给到标准库根", realStdlib],
        ["给到仓库根", repoRoot],
        ["给到 stdlib 层", join(repoRoot, "stdlib")],
    ];
    for (const [label, configured] of cases) {
        const r = stdlib.detectStdlib({ configured, workspaceRoots: [], compilerPath: "", extensionPath: "" });
        if (r.dir !== realStdlib) fail(`${label} 未被归一成 ${realStdlib}（实得 ${r.dir}）`);
        if (r.source !== `设置 ${stdlib.SETTING_KEY}`) fail(`${label} 的 source 应为设置项（实得 ${r.source}）`);
    }
    /* 迁移前的旧根（`…/mortise/lang`）：新布局下那层只有核心库，必须向上归一到根 */
    const legacy = stdlib.detectStdlib({ configured: legacyStdlib, workspaceRoots: [], compilerPath: "", extensionPath: "" });
    if (legacy.dir !== realStdlib) fail(`旧配置 ${legacyStdlib} 应向上归一到 ${realStdlib}（实得 ${legacy.dir}）`);
    const viaEnv = stdlib.detectStdlib({ configured: "", env: realStdlib, workspaceRoots: [] });
    if (viaEnv.dir !== realStdlib) fail(`环境变量方式未命中（实得 ${viaEnv.dir}）`);
    if (!/环境变量/.test(viaEnv.source)) fail(`环境变量命中的 source 文案不对：${viaEnv.source}`);
    /* 设置优先于环境变量 */
    const fakeDir = mkdtempSync(join(tmpdir(), "mortise-fake-stdlib-"));
    try {
        /* 新布局：根下只有层目录，**.mortise 在层目录里** —— 只看直接文件会漏 */
        const fakeRoot = join(fakeDir, "stdlib", "mortise");
        mkdirSync(join(fakeRoot, "util"), { recursive: true });
        writeFileSync(join(fakeRoot, "util", "fake.mortise"), "package fake.util;\n", "utf8");
        const priority = stdlib.detectStdlib({ configured: fakeDir, env: realStdlib, workspaceRoots: [] });
        if (priority.dir !== fakeRoot) fail(`设置应优先于环境变量（实得 ${priority.dir}）`);
    } finally {
        rmSync(fakeDir, { recursive: true, force: true });
    }
    /* 递归探测本身：分层根（无直接 .mortise）要判是，空目录 / 超深嵌套要判否 */
    if (!stdlib.isStdlibDir(realStdlib)) fail(`分层根 ${realStdlib} 应被 isStdlibDir 判为标准库（递归探测失效）`);
    const directFiles = fs.readdirSync(realStdlib).filter((n) => n.endsWith(".mortise"));
    if (directFiles.length !== 0) fail(`标准库根下不应有直接的 .mortise（递归探测用例前提失效）：${directFiles.join(", ")}`);
    const probe = mkdtempSync(join(tmpdir(), "mortise-depth-"));
    try {
        if (stdlib.isStdlibDir(probe)) fail("空目录不应判为标准库");
        /* 比标准库最深一层（util/concurrent/）还深：递归要有上限；任何目录都能命中 */
        const tooDeep = join(probe, "a", "b", "c", "d");
        mkdirSync(tooDeep, { recursive: true });
        writeFileSync(join(tooDeep, "deep.mortise"), "package a.b.c.d;\n", "utf8");
        if (stdlib.isStdlibDir(probe)) fail("递归应有深度上限：4 层以下的 .mortise 不应让根判为标准库");
        /* 标准库最深一层要够得着：util/concurrent/executor.mortise */
        if (!stdlib.isStdlibDir(join(realStdlib, "util"))) fail("标准库层目录 util/ 应判为标准库");
    } finally {
        rmSync(probe, { recursive: true, force: true });
    }
}
if (problems.length === before) notes.push("显式设置 / 环境变量 OK（三层级归一、设置优先于环境变量）");

/* ---------- 2 自动发现（工作区根 / 编译器 / 扩展目录） ---------- */
before = problems.length;
{
    const byRoot = stdlib.detectStdlib({ workspaceRoots: [repoRoot] });
    if (byRoot.dir !== realStdlib) fail(`工作区根未命中（实得 ${byRoot.dir}）`);
    if (!/工作区根/.test(byRoot.source)) fail(`工作区根命中的 source 文案不对：${byRoot.source}`);

    const byCompiler = stdlib.detectStdlib({ compilerPath: realCompiler });
    if (byCompiler.dir !== realStdlib) fail(`编译器上两级未命中（实得 ${byCompiler.dir}）`);
    if (!/编译器/.test(byCompiler.source)) fail(`编译器命中的 source 文案不对：${byCompiler.source}`);

    const byExt = stdlib.detectStdlib({ extensionPath: root });
    if (byExt.dir !== realStdlib) fail(`扩展目录上两级未命中（实得 ${byExt.dir}）`);
    if (!/扩展目录/.test(byExt.source)) fail(`扩展目录命中的 source 文案不对：${byExt.source}`);

    /* 显式 > 环境 > 工作区根（优先级顺序） */
    const order = stdlib.detectStdlib({ configured: realStdlib, env: realStdlib, workspaceRoots: ["/tmp"], compilerPath: "/tmp/x" });
    if (order.source !== `设置 ${stdlib.SETTING_KEY}`) fail(`优先级顺序不对：${order.source}`);
}
if (problems.length === before) notes.push("自动发现 OK（工作区根 / 编译器上两级 / 扩展目录上两级）");

/* ---------- 3 未命中的提示与 hasStdlibArg ---------- */
before = problems.length;
{
    const miss = stdlib.detectStdlib({ workspaceRoots: ["/tmp"], compilerPath: "/tmp/none/mortisec", extensionPath: "/tmp" });
    if (miss.dir !== null) fail(`不存在的路径不应命中（实得 ${miss.dir}）`);
    if (!miss.tried.length) fail("未命中时应记录尝试过的位置");
    const text = stdlib.describeStdlib(miss);
    if (!text.includes(stdlib.SETTING_KEY)) fail(`未命中文案应包含设置项 ${stdlib.SETTING_KEY}：${text}`);
    if (!/已尝试/.test(text)) fail(`未命中文案应列出尝试过的位置：${text}`);
    const hit = stdlib.describeStdlib(stdlib.detectStdlib({ workspaceRoots: [repoRoot] }));
    if (!hit.includes(realStdlib)) fail(`命中文案应给出目录：${hit}`);

    if (!stdlib.hasStdlibArg(["--stdlib", "/x"])) fail("hasStdlibArg 未识别 --stdlib <dir>");
    if (!stdlib.hasStdlibArg(["--stdlib=/x"])) fail("hasStdlibArg 未识别 --stdlib=<dir>");
    if (stdlib.hasStdlibArg(["--warnings"])) fail("hasStdlibArg 误判 --warnings");
    if (stdlib.hasStdlibArg(null)) fail("hasStdlibArg(null) 应为 false");
}
if (problems.length === before) notes.push("提示与参数检查 OK（未命中给出设置项与已尝试位置、hasStdlibArg 两种写法）");

/* ---------- 3b 真实安装布局：向上查找 & PATH 兜底 ---------- */
before = problems.length;
{
    /* 造两种常见布局：A `/opt/<x>/bin/mortisec`（向上 2 级）；B `<root>/build/mortisec`（向上 1 级） */
    const base = mkdtempSync(join(tmpdir(), "mortise-layout-"));
    /* 造新布局：<布局根>/stdlib/mortise/<层>/xxx.mortise（根下只有子目录） */
    const mk = (binDir, stdDir) => {
        mkdirSync(binDir, { recursive: true });
        mkdirSync(join(stdDir, "io"), { recursive: true });
        writeFileSync(join(stdDir, "io", "stdio.mortise"), "package mortise.io;\nlibrary namespace stdio;\n", "utf8");
        const bin = join(binDir, "mortisec");
        writeFileSync(bin, "#!/bin/sh\n", "utf8");
        return bin;
    };
    try {
        const layoutA = join(base, "optlang", "mortise");
        const stdA = join(layoutA, "stdlib", "mortise");
        const binA = mk(join(layoutA, "bin"), stdA);
        const layoutB = join(base, "b");
        const stdB = join(layoutB, "stdlib", "mortise");
        const binB = mk(join(layoutB, "build"), stdB);

        const ra = stdlib.detectStdlib({ compilerPath: binA, env: "", workspaceRoots: [] });
        if (ra.dir !== stdA) fail(`/opt 式布局未命中（实得 ${ra.dir}，source=${ra.source}）`);
        if (!/向上查找/.test(ra.source)) fail(`/opt 式布局的 source 应说明是向上查找（实得 ${ra.source}）`);

        const rb = stdlib.detectStdlib({ compilerPath: binB, env: "", workspaceRoots: [] });
        if (rb.dir !== stdB) fail(`build 式布局未命中（实得 ${rb.dir}，source=${rb.source}）`);

        /* PATH 兜底：把 A 的 bin 放进 PATH、编译器参数指向别处的不存在路径 → 应能从 PATH 找到 */
        const oldPath = process.env.PATH;
        process.env.PATH = `${join(layoutA, "bin")}${require("node:path").delimiter}${oldPath ?? ""}`;
        try {
            const rp = stdlib.detectStdlib({ compilerPath: "/tmp/definitely/not/here/mortisec", env: "", workspaceRoots: [] });
            if (rp.dir !== stdA) fail(`PATH 兜底未命中（实得 ${rp.dir}，source=${rp.source}）`);
            if (!/PATH/.test(rp.source)) fail(`PATH 兜底的 source 文案不对（实得 ${rp.source}）`);
        } finally {
            process.env.PATH = oldPath;
        }
    } finally {
        rmSync(base, { recursive: true, force: true });
    }
}
if (problems.length === before) notes.push("真实布局 OK（/opt 式与 build 式向上查找都能命中、PATH 兜底可用）");

/* ---------- 4 配置转发：stdlib.path 变更要能到 LSP ---------- */
before = problems.length;
{
    const wiring = fs.readFileSync(join(root, "src", "lspwiring.js"), "utf8");
    if (!/stdlibDir:\s*cfg\.get\("stdlib\.path"/.test(wiring))
        fail("lspwiring 未把 mortise.stdlib.path 转发为 stdlibDir（改设置后 LSP 不知道新路径）");
    const lspServer = fs.readFileSync(join(root, "src", "lsp", "server.js"), "utf8");
    if (!/if \(typeof cfg\.stdlibDir === "string"\) initOptions\.stdlibDir = cfg\.stdlibDir;/.test(lspServer))
        fail("LSP applyConfiguration 未接受 stdlibDir（运行期改设置不生效）");
    const ext = fs.readFileSync(join(root, "src", "extension.js"), "utf8");
    if (!/affectsConfiguration\("mortise\.stdlib\.path"\)/.test(ext))
        fail("扩展未在 stdlib.path 变更时失效缓存并重启语言服务器");
}
if (problems.length === before) notes.push("配置转发 OK（扩展 → didChangeConfiguration → LSP，且设置变更触发重启）");

const passed = problems.length === 0;
console.log(`标准库定位：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
