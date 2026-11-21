/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.mcpserver.McpTool;
import com.intellij.mcpserver.McpToolsProvider;
import org.jetbrains.annotations.NotNull;

import java.util.ArrayList;
import java.util.List;

/**
 * 内置 MCP 服务器工具集
 *
 * 注册于 mortise-mcp.xml 的 mcpServer.mcpToolsProvider 扩展点
 * 插件未启用 MCP 服务器插件时本类不会被加载
 */
public final class MortiseMcpToolsProvider implements McpToolsProvider {

    private static final List<McpTool> TOOLS = build();

    @Override
    public @NotNull List<McpTool> getTools() {
        return TOOLS;
    }

    private static @NotNull List<McpTool> build() {
        List<McpTool> tools = new ArrayList<>();
        for (MortiseMcpToolSpec spec : MortiseMcpToolSpec.all()) {
            tools.add(new MortiseMcpTool(spec));
        }
        return List.copyOf(tools);
    }
}
