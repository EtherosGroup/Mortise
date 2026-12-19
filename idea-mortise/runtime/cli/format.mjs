/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 格式化 CLI：idea-mortise 的 mortise_format MCP 工具调用入口
 * 用法：node cli/format.mjs [--options '{"tabSize":4,"insertSpaces":true}'] <file>
 * 输出：格式化后的全文到 stdout；失败时 stderr 写错误并以 1 退出
 */
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const require = createRequire(import.meta.url);
const { formatIndentation } = require(join(here, "..", "src", "lsp", "format.js"));

const args = process.argv.slice(2);
let options = {};
const optIndex = args.indexOf("--options");
if (optIndex >= 0) {
    try {
        options = JSON.parse(args[optIndex + 1] ?? "{}");
    } catch (e) {
        process.stderr.write(`错误：--options 不是合法 JSON：${e.message}\n`);
        process.exit(1);
    }
}
const file = args.find((a, i) => !a.startsWith("--") && i !== optIndex + 1);
if (!file) {
    process.stderr.write("错误：缺少输入文件\n");
    process.exit(1);
}
try {
    process.stdout.write(formatIndentation(readFileSync(file, "utf8"), options));
} catch (e) {
    process.stderr.write(`错误：格式化失败：${e.message}\n`);
    process.exit(1);
}
