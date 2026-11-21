/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP 客户端配置生成（纯函数，零依赖）
 *
 * 供扩展命令 `mortise.copyMcpConfig` 使用；也便于 tools/check-extension.mjs 无 VS Code 单测
 * 生成的是常见 MCP 客户端（Claude Desktop / Cursor 等）的 `mcpServers` 片段：
 *   { "mcpServers": { "mortise": { "command": <node>, "args": [...] } } }
 */
const path = require("node:path");

/* 扩展目录里的 MCP 服务器入口（随 VSIX 分发：src/mcp/server.mjs） */
function mcpServerPath(extensionRoot) {
    if (!extensionRoot || typeof extensionRoot !== "string") throw new Error("mcpServerPath: 缺少 extensionRoot");
    return path.join(extensionRoot, "src", "mcp", "server.mjs");
}

/* 生成配置对象；root/compiler 为空时省略对应参数（服务器会用自己的默认值） */
function buildMcpConfig({ extensionRoot, root = "", compiler = "", nodePath = process.execPath } = {}) {
    const args = [mcpServerPath(extensionRoot)];
    if (root) args.push("--root", String(root));
    if (compiler) args.push("--compiler", String(compiler));
    return {
        mcpServers: {
            mortise: {
                command: String(nodePath || process.execPath),
                args,
            },
        },
    };
}

function buildMcpConfigJson(options = {}) {
    return JSON.stringify(buildMcpConfig(options), null, 2);
}

module.exports = { mcpServerPath, buildMcpConfig, buildMcpConfigJson };
