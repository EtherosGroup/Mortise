#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 扩展打包/发布元数据自检（无 VS Code、无网络）
 *
 * 校验 package.json 的 Marketplace 必备字段、图标（128×128 PNG）、CHANGELOG 版本、
 * README 关键章节，以及 build-vsix --dry-run 的 payload 是否包含 icon/CHANGELOG/MCP/LSP 入口
 * 许可证/仓库地址等「发布前需人工决定」的项只作为提示（notes），不判失败
 *
 * 用法：cd vscode-mortise && node tools/check-package.mjs
 */
import { execFileSync } from "node:child_process";
import { createRequire } from "node:module";
import { existsSync, readdirSync, readFileSync, statSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");

const notes = [];
const warnings = [];
const problems = [];
const fail = (m) => problems.push(m);
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);

function readPngSize(file) {
    const buf = readFileSync(file);
    if (buf.length < 24) return null;
    const sig = buf.subarray(0, 8);
    if (!sig.equals(Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]))) return null;
    if (buf.toString("ascii", 12, 16) !== "IHDR") return null;
    return { width: buf.readUInt32BE(16), height: buf.readUInt32BE(20) };
}

/* ---------- package.json ---------- */

let pkg = null;
try {
    pkg = JSON.parse(readFileSync(join(root, "package.json"), "utf8"));
} catch (err) {
    fail(`package.json 无法解析：${err.message}`);
}

let before = problems.length;
if (pkg) {
    if (!/^[a-z0-9][a-z0-9-]*$/.test(String(pkg.name ?? ""))) fail(`name 不合规：${pkg.name}`);
    if (!String(pkg.displayName ?? "").trim()) fail("缺 displayName");
    if (!String(pkg.description ?? "").trim()) fail("缺 description");
    if (!/^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$/.test(String(pkg.version ?? ""))) fail(`version 不是 semver：${pkg.version}`);
    if (!String(pkg.publisher ?? "").trim()) fail("缺 publisher");
    if (!String(pkg.engines?.vscode ?? "").trim()) fail("缺 engines.vscode");
    if (!Array.isArray(pkg.categories) || !pkg.categories.includes("Programming Languages")) fail("categories 缺 Programming Languages");
    if (!Array.isArray(pkg.activationEvents) || !pkg.activationEvents.includes("onLanguage:mortise")) fail("activationEvents 缺 onLanguage:mortise");
    /* ：命令与工作区也要能激活扩展——否则没打开 Mortise 文件时状态栏不出现、
     * `mortise.copyMcpConfig` 这类命令在命令面板里跑不了（原 activationEvents 只有 onLanguage） */
    const events = new Set(pkg.activationEvents ?? []);
    for (const cmd of pkg.contributes?.commands ?? []) {
        if (!events.has(`onCommand:${cmd.command}`)) fail(`activationEvents 缺 onCommand:${cmd.command}`);
    }
    for (const glob of ["workspaceContains:**/*.mortise", "workspaceContains:**/*.mor"]) {
        if (!events.has(glob)) fail(`activationEvents 缺 ${glob}（打开含 Mortise 文件的工作区时应激活）`);
    }
    if (new Set(pkg.activationEvents ?? []).size !== (pkg.activationEvents ?? []).length) fail("activationEvents 有重复项");
    if (!Array.isArray(pkg.keywords) || !pkg.keywords.includes("mortise")) fail("keywords 缺 mortise");
    if (new Set(pkg.keywords ?? []).size !== (pkg.keywords ?? []).length) fail("keywords 有重复项");

    const contributes = pkg.contributes ?? {};
    const lang = (contributes.languages ?? []).find((l) => l.id === "mortise");
    if (!lang) fail("contributes.languages 缺 mortise");
    if (lang && !(lang.extensions ?? []).includes(".mortise")) fail("languages.mortise 缺 .mortise 扩展名");
    for (const [what, list, key] of [
        ["grammars", contributes.grammars, "path"],
        ["snippets", contributes.snippets, "path"],
    ]) {
        for (const item of list ?? []) {
            if (!item?.[key]) fail(`${what} 条目缺 ${key}`);
            else if (!existsSync(join(root, item[key]))) fail(`${what} 文件不存在：${item[key]}`);
        }
    }
    if (lang?.configuration && !existsSync(join(root, lang.configuration))) fail(`language configuration 不存在：${lang.configuration}`);
    if (pkg.main && !existsSync(join(root, pkg.main))) fail(`main 不存在：${pkg.main}`);

    /* 设置项与 README 表格由 check-extension 负责；这里只看发布相关字段 */

    /* 图标 */
    const icon = pkg.icon;
    if (!icon) fail("缺 icon（Marketplace 列表图标）");
    else {
        const iconPath = join(root, icon);
        if (!existsSync(iconPath)) fail(`icon 文件不存在：${icon}`);
        else {
            const size = readPngSize(iconPath);
            if (!size) fail(`icon 不是 PNG：${icon}`);
            else if (size.width !== 128 || size.height !== 128) fail(`icon 应为 128×128，实为 ${size.width}×${size.height}`);
            else notes.push(`icon OK（${icon}，128×128 PNG，${statSync(iconPath).size} 字节）`);
        }
    }

    /* galleryBanner */
    const banner = pkg.galleryBanner;
    if (!banner) warnings.push("未声明 galleryBanner（可选，列表页横幅配色）");
    else {
        if (!/^#[0-9a-fA-F]{6}$/.test(String(banner.color ?? ""))) fail(`galleryBanner.color 不是 #RRGGBB：${banner.color}`);
        if (!["dark", "light"].includes(banner.theme)) fail(`galleryBanner.theme 应为 dark/light：${banner.theme}`);
    }

    /* 许可证：package.json 必须给 SPDX 标识，仓库根必须有全文 + NOTICE */
    const repoRoot = resolve(root, "..");
    const licenseId = String(pkg.license ?? "");
    if (!licenseId || licenseId === "UNLICENSED") {
        fail("package.json 缺 license（应为 SPDX 标识，如 Apache-2.0）");
    } else {
        const licensePath = join(repoRoot, "LICENSE");
        if (!existsSync(licensePath)) fail("仓库根缺 LICENSE（许可证全文）");
        else {
            const text = readFileSync(licensePath, "utf8");
            if (licenseId === "Apache-2.0") {
                if (!/Apache License\s+Version 2\.0/.test(text) && !text.includes("Apache License") ) fail("LICENSE 不是 Apache-2.0 全文");
                if (!text.includes("TERMS AND CONDITIONS FOR USE, REPRODUCTION, AND DISTRIBUTION")) fail("LICENSE 缺 Apache-2.0 正文");
                if (!text.includes("END OF TERMS AND CONDITIONS")) fail("LICENSE 缺 Apache-2.0 结尾");
            }
            notes.push(`LICENSE OK（${licenseId}，仓库根 ${text.length} 字节）`);
        }
        const noticePath = join(repoRoot, "NOTICE");
        if (licenseId === "Apache-2.0") {
            if (!existsSync(noticePath)) fail("Apache-2.0 要求随分发附带 NOTICE（仓库根缺 NOTICE）");
            else notes.push(`NOTICE OK（${readFileSync(noticePath, "utf8").length} 字节）`);
        }
    }
    /* 发布前需人工决定的项：只提示。用户已明确「后续提供」，因此这里恒为提示、不阻断 */
    if (!pkg.repository || !pkg.bugs || !pkg.homepage) {
        warnings.push("repository / bugs / homepage 暂留空（用户已确认后续提供，上架前补上即可）");
    }

    /* CHANGELOG */
    const changelog = join(root, "CHANGELOG.md");
    if (!existsSync(changelog)) fail("缺 CHANGELOG.md");
    else {
        const text = readFileSync(changelog, "utf8");
        if (!text.includes("## [Unreleased]")) fail("CHANGELOG 缺 ## [Unreleased] 段");
        if (!text.includes(`## [${pkg.version}]`)) fail(`CHANGELOG 缺当前版本段 ## [${pkg.version}]`);
        else notes.push(`CHANGELOG OK（Unreleased + [${pkg.version}]）`);
    }

    /* README 关键章节 */
    const readmePath = join(root, "README.md");
    if (!existsSync(readmePath)) fail("缺 README.md");
    else {
        const readme = readFileSync(readmePath, "utf8");
        for (const heading of ["## 安装", "## 设置", "## 自检", "## 命令与状态栏", "## MCP 服务器", "## 语言服务器（LSP）"]) {
            if (!readme.includes(heading)) fail(`README 缺章节：${heading}`);
        }
        if (!notes.some((n) => n.startsWith("README"))) notes.push("README 关键章节齐全（安装/设置/自检/命令/ MCP / LSP）");
    }
}
if (problems.length === before && pkg) {
    const contributes = pkg.contributes ?? {};
    notes.unshift(`package.json 元数据齐全（${pkg.name} ${pkg.version}，${(contributes.commands ?? []).length} 命令、${Object.keys(contributes.configuration?.properties ?? {}).length} 设置）`);
}

/* ---------- README 的 MCP 客户端配置 ----------
 * ① 示例 JSON 必须可解析且形状为 {mcpServers:{mortise:{command,args}}}；
 * ② 生成的配置要能被 `mcpconfig.buildMcpConfig` 复现（与 `mortise.copyMcpConfig` 同源）；
 * ③ 常见客户端名都要在表格里出现（Claude Desktop / Cursor / Cline / Continue） */
before = problems.length;
{
    const readme = readFileSync(join(root, "README.md"), "utf8");
    const start = readme.indexOf("MCP 客户端配置（");
    const section = start < 0 ? "" : readme.slice(start, start + 4000);
    if (!section) fail("README 缺「MCP 客户端配置」小节");
    const jsonMatch = /```json\n([\s\S]*?)```/.exec(section);
    if (!jsonMatch) fail("README 的 MCP 客户端配置缺 json 代码块");
    else {
        let parsed = null;
        try { parsed = JSON.parse(jsonMatch[1]); } catch (err) { fail(`README 的 MCP 配置示例 JSON 解析失败：${err.message}`); }
        const entry = parsed?.mcpServers?.mortise;
        if (!entry) fail("README 的 MCP 配置示例缺 mcpServers.mortise");
        else {
            if (typeof entry.command !== "string" || !entry.command) fail("README 的 MCP 配置示例缺 command");
            if (!Array.isArray(entry.args) || !entry.args.some((a) => String(a).endsWith("mcp/server.mjs")))
                fail("README 的 MCP 配置示例 args 未指向 src/mcp/server.mjs");
            if (!entry.args.includes("--root")) fail("README 的 MCP 配置示例 args 缺 --root");
        }
        /* 与扩展生成器同源校验 */
        const { buildMcpConfig } = require(resolve(root, "src", "mcpconfig.js"));
        const generated = buildMcpConfig({ extensionRoot: "/ext", root: "/repo", compiler: "/repo/compiler/build/mortisec", nodePath: "node" });
        if (!generated.mcpServers?.mortise?.args?.includes("--compiler")) fail("buildMcpConfig 未生成 --compiler");
        if (generated.mcpServers.mortise.command !== "node") fail(`buildMcpConfig 的 command 应为传入的 nodePath（got ${generated.mcpServers.mortise.command}）`);
    }
    for (const client of ["Claude Desktop", "Cursor", "Cline", "Continue"]) {
        if (!section.includes(client)) fail(`README 的 MCP 客户端表缺 ${client}`);
    }
    if (problems.length === before) notes.push("README 的 MCP 客户端配置 OK（示例 JSON 可解析 / 与 buildMcpConfig 同源 / 4 个客户端已列）");
}

/* ---------- CHANGELOG 与实现一致性 ----------
 * Unreleased 里点名的工具/命令/设置必须真实存在（防止「写进变更记录但没实现」或名字拼错） */
before = problems.length;
{
    const changelog = readFileSync(join(root, "CHANGELOG.md"), "utf8");
    const unreleasedStart = changelog.indexOf("## [Unreleased]");
    const unreleasedEnd = changelog.indexOf("\n## ", unreleasedStart + 5);
    const section = unreleasedStart < 0 ? "" : changelog.slice(unreleasedStart, unreleasedEnd < 0 ? changelog.length : unreleasedEnd);
    if (!section) fail("CHANGELOG 缺 [Unreleased] 小节");
    const toolsSrc = readFileSync(join(root, "src", "mcp", "tools.mjs"), "utf8");
    const extSrc = readFileSync(join(root, "src", "extension.js"), "utf8");
    const names = [...section.matchAll(/`(mortise_[a-z_]+)`/g)].map((m) => m[1]);
    for (const name of [...new Set(names)]) {
        if (!toolsSrc.includes(`name: "${name}"`)) fail(`CHANGELOG 提到的 MCP 工具未实现：${name}`);
    }
    const commands = [...section.matchAll(/`(mortise\.[A-Za-z0-9_]+)`/g)].map((m) => m[1]);
    for (const id of [...new Set(commands)]) {
        if (!extSrc.includes(`"${id}"`)) fail(`CHANGELOG 提到的命令/设置未实现：${id}`);
    }
    const settings = [...section.matchAll(/`(mortise\.[a-z]+\.[A-Za-z0-9_]+)`/g)].map((m) => m[1]);
    for (const key of [...new Set(settings)]) {
        if (!extSrc.includes(`"${key}"`)) fail(`CHANGELOG 提到的设置未实现：${key}`);
    }
    if (problems.length === before) notes.push(`CHANGELOG ↔ 实现 OK（${new Set(names).size} 工具 / ${new Set(commands).size} 命令或设置名可在代码中找到）`);
}

/* ---------- SPDX 短标识：源码/工具文件头必须声明 Apache-2.0 ---------- */

before = problems.length;
{
    const dirs = ["src", "src/lsp", "src/mcp", "tools"];
    const files = [];
    for (const dir of dirs) {
        for (const f of readdirSync(join(root, dir))) {
            if (/\.(js|mjs)$/.test(f)) files.push(join(dir, f));
        }
    }
    if (!files.length) fail("未找到 src/ 或 tools/ 下的源码文件");
    for (const rel of files) {
        const head = readFileSync(join(root, rel), "utf8").split("\n").slice(0, 4).join("\n");
        if (!head.includes("SPDX-License-Identifier: Apache-2.0")) fail(`源文件头缺 SPDX 标识：${rel}`);
    }
    if (problems.length === before) notes.push(`SPDX 标识 OK（${files.length} 个 src/tools 文件头均为 Apache-2.0）`);
}

/* ---------- VSIX payload（build-vsix --dry-run） ---------- */

before = problems.length;
if (pkg) {
    try {
        const out = execFileSync("python3", [join(root, "tools", "build-vsix.py"), "--dry-run"], {
            cwd: root, encoding: "utf8", timeout: 30000,
        });
        for (const want of ["icon.png", "CHANGELOG.md", "LICENSE", "NOTICE", "src/mcp/server.mjs", "src/lspwiring.js", "src/lspclient.js"]) {
            if (!out.includes(want)) fail(`VSIX payload 缺 ${want}`);
        }
        const m = /payload：(\d+) 个文件/.exec(out);
        if (!m) fail("build-vsix --dry-run 输出缺 payload 统计");
        else {
            /* 仓库根的 LICENSE/NOTICE 是额外附加项，不在 payload 计数里 */
            const extra = /另附仓库根 ([^）]+)/.exec(out);
            if (!extra) fail("build-vsix 未附加仓库根 LICENSE/NOTICE");
            notes.push(`VSIX payload OK（${m[1]} 个文件 + 仓库根 ${extra ? extra[1] : "?"}，含 icon/CHANGELOG/MCP/LSP）`);
        }
    } catch (err) {
        fail(`build-vsix --dry-run 失败：${err?.stderr ?? err?.message ?? err}`);
    }
}

/* ---------- 输出 ---------- */

const passed = problems.length === 0;
console.log(`打包元数据：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const w of warnings) console.log(`  ! ${w}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
