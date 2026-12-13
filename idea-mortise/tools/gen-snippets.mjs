/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 代码片段生成：vscode-mortise/snippets/mortise.json → IDEA live templates XML
 *
 * 两侧共用一份片段来源，避免各写一套后漂移
 *
 * 转换口径：
 *   ${1:name}  → $NAME$ 变量（默认值落在 defaultValue，多个同名占位符指向同一个变量）
 *   $0         → $END$
 *   同一片段有多个 prefix 时展开成多个 <template>，名称各自独立
 *
 * 用法：node tools/gen-snippets.mjs [--check]
 *   --check  只比对不写入，差异时非 0 退出（门禁用）
 */

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..");
const sourcePath = path.resolve(root, "../vscode-mortise/snippets/mortise.json");
const targetPath = path.join(root, "src/main/resources/liveTemplates/Mortise.xml");

const checkOnly = process.argv.includes("--check");

/* ---------- 转换 ---------- */

function xmlEscape(text) {
    return text
        .replace(/&/g, "&amp;")
        .replace(/</g, "&lt;")
        .replace(/>/g, "&gt;")
        .replace(/"/g, "&quot;");
}

/** 变量名：取默认值里的标识符部分；取不到时用 V<n> */
function variableName(index, fallback) {
    const cleaned = String(fallback ?? "")
        .replace(/::/g, "_")
        .replace(/[^A-Za-z0-9_]/g, "");
    if (cleaned.length > 0) {
        return cleaned.charAt(0).toUpperCase() + cleaned.slice(1);
    }
    return "V" + index;
}

function convertBody(body) {
    const byIndex = new Map(); // 占位序号 → { name, defaultValue }
    let anonymous = 0;

    const text = body
        .map((line) =>
            line.replace(/\$(?:\{(\d+)(?::([^}]*))?\}|(\d+))/g, (_match, indexBraced, defaultValue, indexBare) => {
                const key = Number(indexBraced ?? indexBare);
                if (key === 0) return "$END$";
                if (!byIndex.has(key)) {
                    const existing = new Set([...byIndex.values()].map((entry) => entry.name));
                    let name = variableName(key, defaultValue);
                    let unique = name;
                    let suffix = 2;
                    while (existing.has(unique)) {
                        unique = name + suffix++;
                    }
                    byIndex.set(key, { name: unique, defaultValue: defaultValue ?? "" });
                    anonymous++;
                }
                return "$" + byIndex.get(key).name + "$";
            }),
        )
        .join("\n");

    return { text, variables: [...byIndex.values()] };
}

/* IDEA 模板描述不展示规范章节，只留片段用途 */
function displayDescription(text) {
    return String(text ?? "")
        .replace(/规范\s*§[\d.、§\s]*/g, "")
        .replace(/[，、]\s*）/g, "）")
        .replace(/（\s*）/g, "")
        .trim();
}

function renderTemplateXml(name, snippet) {
    const prefixes = Array.isArray(snippet.prefix) ? snippet.prefix : [snippet.prefix];
    const { text, variables } = convertBody(snippet.body);
    const description = displayDescription(snippet.description ?? name);
    const lines = [];
    for (const prefix of prefixes) {
        lines.push(
            `  <template name="${xmlEscape(prefix)}"` +
            ` value="${xmlEscape(text)}"` +
            ` description="${xmlEscape(description)}"` +
            ` toReformat="false" toShortenFQNames="true"` +
            ` context="${MortiseContextId}">`,
        );
        for (const variable of variables) {
            lines.push(
                `    <variable name="${xmlEscape(variable.name)}"` +
                ` expression=""` +
                ` defaultValue="${xmlEscape(variable.defaultValue)}"` +
                ` alwaysStopAt="true" />`,
            );
        }
        lines.push("  </template>");
    }
    return lines.join("\n");
}

/* ---------- 生成 ---------- */

const MortiseContextId = "MORTISE";

const snippets = JSON.parse(fs.readFileSync(sourcePath, "utf8"));
const groups = Object.entries(snippets).map(([name, snippet]) => renderTemplateXml(name, snippet));
const xml = [
    '<?xml version="1.0" encoding="UTF-8"?>',
    '<!-- 由 tools/gen-snippets.mjs 从 vscode-mortise/snippets/mortise.json 生成，勿手改 -->',
    '<templateSet group="Mortise">',
    groups.join("\n"),
    "</templateSet>",
].join("\n") + "\n";

if (checkOnly) {
    const current = fs.existsSync(targetPath) ? fs.readFileSync(targetPath, "utf8") : "";
    if (current !== xml) {
        process.stderr.write("代码片段与 vscode-mortise/snippets/mortise.json 不一致，跑 tools/gen-snippets.mjs 重新生成\n");
        process.exit(1);
    }
    const templateCount = (xml.match(/<template /g) ?? []).length;
    process.stdout.write(`代码片段一致：${Object.keys(snippets).length} 组 / ${templateCount} 个模板\n`);
} else {
    fs.mkdirSync(path.dirname(targetPath), { recursive: true });
    fs.writeFileSync(targetPath, xml, "utf8");
    const templateCount = (xml.match(/<template /g) ?? []).length;
    process.stdout.write(`已生成 ${path.relative(root, targetPath)}：${Object.keys(snippets).length} 组 / ${templateCount} 个模板\n`);
}
