/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.mcpserver.McpTool;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.util.ArrayList;
import java.util.List;

/**
 * MCP 工具集在真实平台里可用
 *
 * 平台单元测试不加载 com.intellij.mcpServer 插件，扩展点本身取不到；
 * 可验证的是「工具集真的能注册进 MCP 服务器」所需的全部条件：
 * provider 实例可构造、工具 descriptor 合法、工具在 IDE 上下文里能产出结果
 * EP 注册本身由 tools/check-mcp.mjs（扫 plugin.xml + mortise-mcp.xml）把守
 */
public final class MortiseMcpIntegrationTest extends BasePlatformTestCase {

    public void testToolsProviderUsable() {
        com.mortise.idea.mcp.MortiseMcpToolsProvider provider =
                new com.mortise.idea.mcp.MortiseMcpToolsProvider();
        List<McpTool> tools = provider.getTools();
        assertNotNull("getTools 返回 null", tools);
        assertFalse("provider 没有暴露任何工具", tools.isEmpty());
        assertTrue("至少应暴露 13 个工具，实际 " + tools.size(), tools.size() >= 13);
    }

    public void testToolDescriptorsAreWellFormed() {
        com.mortise.idea.mcp.MortiseMcpToolsProvider provider =
                new com.mortise.idea.mcp.MortiseMcpToolsProvider();
        List<String> names = new ArrayList<>();
        for (McpTool tool : provider.getTools()) {
            var descriptor = tool.getDescriptor();
            assertNotNull("工具缺 descriptor", descriptor);
            String name = descriptor.getName();
            assertNotNull(name);
            assertTrue("工具名应带 mortise_ 前缀：" + name, name.startsWith("mortise_"));
            assertFalse("工具名重复：" + name, names.contains(name));
            names.add(name);
            assertNotNull("工具 " + name + " 缺描述", descriptor.getDescription());
            assertFalse("工具 " + name + " 描述为空", descriptor.getDescription().isBlank());
            assertNotNull("工具 " + name + " 缺入参 schema", descriptor.getInputSchema());
        }
        assertTrue("缺少 mortise_check", names.contains("mortise_check"));
        assertTrue("缺少 mortise_run", names.contains("mortise_run"));
        assertTrue("缺少 mortise_format", names.contains("mortise_format"));
    }

    public void testVersionToolCallableInIde() {
        com.mortise.idea.mcp.MortiseMcpToolsProvider provider =
                new com.mortise.idea.mcp.MortiseMcpToolsProvider();
        for (McpTool tool : provider.getTools()) {
            if (!"mortise_version".equals(tool.getDescriptor().getName())) continue;
            Object result = callSynchronously(tool);
            assertNotNull("mortise_version 返回 null", result);
            assertFalse("mortise_version 应含编译器或工具链信息",
                    String.valueOf(result).isEmpty());
            return;
        }
        fail("没有找到 mortise_version 工具");
    }

    /** Kotlin suspend 函数在 Java 里同步返回；给一个不用的 continuation 满足 @NotNull */
    private static Object callSynchronously(McpTool tool) {
        return tool.call(emptyArgs(), new kotlin.coroutines.Continuation<>() {
            @Override
            public kotlin.coroutines.CoroutineContext getContext() {
                return kotlin.coroutines.EmptyCoroutineContext.INSTANCE;
            }

            @Override
            public void resumeWith(Object result) {
                /* 同步实现不会回填 */
            }
        });
    }

    private static kotlinx.serialization.json.JsonObject emptyArgs() {
        return (kotlinx.serialization.json.JsonObject) kotlinx.serialization.json.Json.Default
                .parseToJsonElement("{}");
    }
}
