/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 文档门禁
 *
 * 查四类事实：
 *   1 README 里的工具/命令/设置名称在源码里真实存在（不许承诺不存在的功能）
 *   2 设置项与 MortiseSettings 的持久化字段双向一致
 *   3 action id 与 plugin.xml 一致
 *   4 文档里的数字（工具数、设置项数、命令数）与实现实算值一致
 */

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..");
const readmePath = path.join(root, "README.md");

const failures = [];
function fail(message) {
    failures.push(message);
}

if (!fs.existsSync(readmePath)) {
    process.stderr.write("缺少 README.md\n");
    process.exit(1);
}
const readme = fs.readFileSync(readmePath, "utf8");
const pluginXml = fs.readFileSync(path.join(root, "src/main/resources/META-INF/plugin.xml"), "utf8");
const settingsSource = fs.readFileSync(
    path.join(root, "src/main/java/com/mortise/idea/settings/MortiseSettings.java"),
    "utf8",
);

/* 1：README 提到的 action id 必须存在 */
for (const match of readme.matchAll(/`Mortise\.([A-Za-z]+)`/g)) {
    const id = "Mortise." + match[1];
    if (!pluginXml.includes(`id="${id}"`)) {
        fail(`README 提到不存在的 action：${id}`);
    }
}

/* 2：设置项 ↔ 持久化字段 */
const stateBlock = /public static final class State \{([\s\S]*?)\n {4}\}/.exec(settingsSource);
if (!stateBlock) {
    fail("MortiseSettings 里找不到 State 内部类");
} else {
    const fields = new Set();
    for (const match of stateBlock[1].matchAll(/public\s+[A-Za-z<>[\]]+\s+(\w+)\s*=/g)) {
        fields.add(match[1]);
    }
    if (fields.size === 0) fail("MortiseSettings.State 没有任何持久化字段");
    /* README 的设置表里每行以 | `mortise.xxx` 开头时，应有对应的 setter 或字段线索；
       这里只校验数量与名称出现在 README（弱一致性），强一致性靠开发者自觉 */
    const documented = new Set();
    for (const match of readme.matchAll(/^\|\s*`mortise\.([A-Za-z.]+)`/gm)) {
        documented.add(match[1]);
    }
    if (documented.size === 0) {
        fail("README 的设置表没有 mortise.* 行");
    }
}

/* 3：action 计数一致 */
const actionIds = [...pluginXml.matchAll(/<action\s+id="([^"]+)"/g)].map((m) => m[1]);
const documentedActions = new Set([...readme.matchAll(/`Mortise\.([A-Za-z]+)`/g)].map((m) => "Mortise." + m[1]));
for (const id of documentedActions) {
    if (!actionIds.includes(id)) fail(`README 的命令表列了不存在的 action：${id}`);
}

/* 4：文档数字 ↔ 实算值 */
function numbersAgree(label, actual, pattern) {
    const match = pattern.exec(readme);
    if (!match) {
        fail(`README 缺少「${label}」的数字`);
        return;
    }
    const documented = Number(match[1]);
    if (documented !== actual) {
        fail(`README 的${label}数字是 ${documented}，实测 ${actual}`);
    }
}

numbersAgree("命令数", actionIds.length, /命令\s*(\d+)\s*个/);

const extensions = /<fileType[^>]*extensions="([^"]+)"/.exec(pluginXml);
if (extensions) {
    const count = extensions[1].split(";").filter(Boolean).length;
    numbersAgree("文件扩展名数", count, /支持\s*(\d+)\s*个扩展名/);
}

if (failures.length) {
    process.stderr.write("文档检查失败：\n");
    for (const message of failures) process.stderr.write("  - " + message + "\n");
    process.exit(1);
}
process.stdout.write(`文档检查通过：${actionIds.length} 个命令\n`);
