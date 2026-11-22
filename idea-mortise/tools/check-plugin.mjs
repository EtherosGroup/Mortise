/* SPDX-License-Identifier: Apache-2.0 */
/*
 * plugin.xml ↔ 源码一致性门禁
 *
 * 查四类事实：
 *   1 每个 implementationClass / instance / class / factoryClass 在 src/main/java 下都有 .java 文件
 *   2 action / extensionPoint 没有重复 id
 *   3 depends 的模块 id 在支持集合内（避免写错模块名导致插件加载失败）
 *   4 mcp 配置文件存在且只注册 mcpToolsProvider
 *   5 tools/*.sh 可执行、`bash -n` 通过、带 SPDX 头；README 里 `./tools/xxx.sh` 提到的脚本都存在
 */

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { spawnSync } from "node:child_process";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..");
const pluginXmlPath = path.join(root, "src/main/resources/META-INF/plugin.xml");
const mcpXmlPath = path.join(root, "src/main/resources/META-INF/mortise-mcp.xml");
const javaRoot = path.join(root, "src/main/java");

const failures = [];
function fail(message) {
    failures.push(message);
}

function read(file) {
    return fs.readFileSync(file, "utf8");
}

function listJavaFiles(dir) {
    const out = [];
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
        const full = path.join(dir, entry.name);
        if (entry.isDirectory()) out.push(...listJavaFiles(full));
        else if (entry.name.endsWith(".java")) out.push(full);
    }
    return out;
}

const javaClasses = new Set();
for (const file of listJavaFiles(javaRoot)) {
    const relative = path.relative(javaRoot, file).replace(/\.java$/, "").split(path.sep).join(".");
    javaClasses.add(relative);
}

if (!fs.existsSync(pluginXmlPath)) {
    fail("缺少 " + path.relative(root, pluginXmlPath));
}
const pluginXml = fs.existsSync(pluginXmlPath) ? read(pluginXmlPath) : "";

/* 类名属性统一收集 */
const classAttributes = ["implementationClass", "instance", "class", "factoryClass"];
const referenced = new Map(); // className -> attribute
for (const attribute of classAttributes) {
    const re = new RegExp(attribute + '="([^"]+)"', "g");
    let match;
    while ((match = re.exec(pluginXml)) !== null) {
        const value = match[1];
        if (!value.includes(".")) continue;
        if (!referenced.has(value)) referenced.set(value, attribute);
    }
}
for (const [className, attribute] of referenced) {
    if (!javaClasses.has(className)) {
        fail(`plugin.xml 引用的类不存在：${className}（${attribute}）`);
    }
}

/* action id 唯一 */
const ids = new Map();
for (const match of pluginXml.matchAll(/<action\s+id="([^"]+)"/g)) {
    const id = match[1];
    if (ids.has(id)) fail(`重复的 action id：${id}`);
    ids.set(id, true);
}
if (ids.size === 0) fail("plugin.xml 没有任何 action");

/* extensionPoint 元素不重复声明同一 qualifiedName（本插件不声明 EP，出现即错误） */
if (pluginXml.includes("<extensionPoint")) fail("插件不声明扩展点，plugin.xml 出现 <extensionPoint");

/* depends 模块白名单 */
const moduleWhitelist = new Set([
    "com.intellij.modules.platform",
    "com.intellij.modules.lang",
    "com.intellij.modules.lsp",
    "com.intellij.modules.xml",
]);
for (const match of pluginXml.matchAll(/<depends[^>]*>([^<]+)<\/depends>/g)) {
    const id = match[1].trim();
    if (!moduleWhitelist.has(id) && !id.startsWith("com.intellij.mcpServer")) {
        fail(`depends 出现白名单外的模块：${id}`);
    }
}
/* 可选依赖的 config-file 必须存在 */
for (const match of pluginXml.matchAll(/config-file="([^"]+)"/g)) {
    const file = path.join(root, "src/main/resources/META-INF", match[1]);
    if (!fs.existsSync(file)) fail("depends 的 config-file 不存在：" + match[1]);
}

/* mcp 扩展点文件 */
if (!fs.existsSync(mcpXmlPath)) {
    fail("缺少 META-INF/mortise-mcp.xml");
} else {
    const mcpXml = read(mcpXmlPath);
    const allowed = new Set(["mcpServer.mcpToolsProvider"]);
    for (const match of mcpXml.matchAll(/<(mcpServer\.[a-zA-Z]+)\s/g)) {
        if (!allowed.has(match[1])) fail("mortise-mcp.xml 出现未使用的扩展点：" + match[1]);
    }
    const provider = /<mcpServer\.mcpToolsProvider\s+implementation="([^"]+)"/.exec(mcpXml);
    if (!provider) {
        fail("mortise-mcp.xml 没有注册 mcpToolsProvider");
    } else if (!javaClasses.has(provider[1])) {
        fail("mcpToolsProvider 实现类不存在：" + provider[1]);
    }
}

/* 语言 id 与文件类型一致性 */
const languageId = /<fileType[^>]*language="([^"]+)"/.exec(pluginXml);
if (!languageId) {
    fail("fileType 未声明 language");
} else {
    const extensions = /<fileType[^>]*extensions="([^"]+)"/.exec(pluginXml);
    const expected = ["mortise", "mor"];
    const actual = extensions ? extensions[1].split(";") : [];
    for (const candidate of expected) {
        if (!actual.includes(candidate)) fail(`fileType 缺少扩展名：${candidate}`);
    }
}

/* ---------- 5 tools/*.sh 与 README 引用一致性 ---------- */

{
    const toolsDir = path.join(root, "tools");
    const scripts = fs.readdirSync(toolsDir).filter((f) => f.endsWith(".sh"));
    if (!scripts.length) fail("tools/ 下没有 .sh 脚本");

    for (const name of scripts) {
        const full = path.join(toolsDir, name);
        const text = fs.readFileSync(full, "utf8");
        if (!text.startsWith("#!/usr/bin/env bash") && !text.startsWith("#!/bin/bash")) {
            fail(`tools/${name} 缺 bash shebang`);
        }
        if (!text.includes("SPDX-License-Identifier: Apache-2.0")) {
            fail(`tools/${name} 缺 SPDX 短标识`);
        }
        let mode = 0;
        try { mode = fs.statSync(full).mode; } catch { /* ignore */ }
        if (!(mode & 0o111)) fail(`tools/${name} 没有可执行位（chmod +x）`);
        /* bash -n：语法检查（不执行） */
        const check = spawnSync("bash", ["-n", full], { encoding: "utf8" });
        if (check.status !== 0) fail(`tools/${name} 语法错误：${(check.stderr || "").trim().slice(0, 200)}`);
    }

    /* README 里提到的 ./tools/*.sh 必须存在（防止文档承诺不存在的脚本） */
    const readme = fs.readFileSync(path.join(root, "README.md"), "utf8");
    const referenced = new Set([...readme.matchAll(/\.\/tools\/([A-Za-z0-9_-]+\.sh)/g)].map((m) => m[1]));
    for (const name of referenced) {
        if (!scripts.includes(name)) fail(`README 引用了不存在的脚本 tools/${name}`);
    }
}

if (failures.length) {
    process.stderr.write("plugin.xml 一致性检查失败：\n");
    for (const message of failures) process.stderr.write("  - " + message + "\n");
    process.exit(1);
}
process.stdout.write(`plugin.xml 一致性检查通过：${referenced.size} 个类引用，${ids.size} 个 action\n`);
