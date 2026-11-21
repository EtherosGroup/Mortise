/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.mcpserver.McpTool;
import com.intellij.mcpserver.McpToolCallResult;
import com.intellij.mcpserver.McpToolCategory;
import com.intellij.mcpserver.McpToolDescriptor;
import com.intellij.mcpserver.McpToolSchema;
import io.modelcontextprotocol.kotlin.sdk.types.ToolAnnotations;
import kotlinx.serialization.json.JsonArray;
import kotlinx.serialization.json.JsonElement;
import kotlinx.serialization.json.JsonObject;
import kotlinx.serialization.json.JsonPrimitive;
import kotlin.coroutines.Continuation;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.Set;

/**
 * IDEA 内置 MCP 服务器的工具实现
 *
 * call 是 Kotlin suspend 函数；这里同步返回结果（直接返回即表示协程立即完成）
 * 编译器调用是阻塞的，平台在后台协程里调用本方法
 */
final class MortiseMcpTool implements McpTool {

    private static final McpToolCategory CATEGORY =
            new McpToolCategory("mortise", "com.mortise.idea.mcp.tools", false, true);

    private final MortiseMcpToolSpec spec;
    private final McpToolDescriptor descriptor;

    MortiseMcpTool(@NotNull MortiseMcpToolSpec spec) {
        this.spec = spec;
        this.descriptor = new McpToolDescriptor(
                spec.name(),
                spec.title(),
                spec.description(),
                CATEGORY,
                "com.mortise.idea.mcp.tools." + spec.name(),
                schema(spec.inputSchema()),
                schema(spec.outputSchema()),
                new ToolAnnotations(spec.title(), spec.readOnly(), false, spec.idempotent(), false));
    }

    @Override
    public @NotNull McpToolDescriptor getDescriptor() {
        return descriptor;
    }

    @Override
    public Object call(@NotNull JsonObject args, @NotNull Continuation<? super McpToolCallResult> continuation) {
        try {
            McpContext context = McpContext.of(args, continuation);
            return MortiseMcpTools.call(spec.name(), context);
        } catch (McpToolError error) {
            return McpJson.error(error.getMessage());
        } catch (Throwable throwable) {
            return McpJson.error("工具执行失败：" + MortiseMcpTools.describe(throwable));
        }
    }

    /** 入参/出参 schema：属性表与 required 拆成 McpToolSchema 的两个入参 */
    private static @Nullable McpToolSchema schema(@Nullable JsonObject schema) {
        if (schema == null) return null;
        JsonElement propertiesElement = schema.get("properties");
        JsonObject properties = propertiesElement instanceof JsonObject object ? object : new JsonObject(new HashMap<>());
        Set<String> required = new LinkedHashSet<>();
        if (schema.get("required") instanceof JsonArray array) {
            for (JsonElement item : array) {
                if (item instanceof JsonPrimitive primitive && primitive.isString()) {
                    required.add(primitive.getContent());
                }
            }
        }
        return McpToolSchema.Companion.ofPropertiesSchema(
                properties, required, new HashMap<>(), McpToolSchema.DEFAULT_DEFINITIONS_PATH);
    }
}
