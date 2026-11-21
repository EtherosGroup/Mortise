/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.mcpserver.McpTool;
import com.intellij.mcpserver.McpToolDescriptor;

import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.util.List;

/**
 * 工具清单输出：开发期校验入口，运行时不加载
 *
 * tools/check-mcp.mjs 用 javac + java 直接跑本类，拿到真实 descriptor 后与 Node 侧 tools/list 比对
 * 只读取 descriptor，不访问工程模型，因此无需 IDE 应用实例
 */
public final class McpToolManifest {

    private McpToolManifest() {
    }

    public static void main(String[] args) {
        PrintStream out = new PrintStream(System.out, true, StandardCharsets.UTF_8);
        if (args.length > 0 && "calls".equals(args[0])) {
            out.println(McpToolCalls.callsJson());
            return;
        }
        if (args.length > 0 && "config".equals(args[0])) {
            out.println(McpNodeServerLauncher.clientConfigJson(null));
            return;
        }
        out.println(manifestJson());
    }

    /** 工具清单 JSON：名称、类别、注解、入参/出参 schema */
    public static String manifestJson() {
        List<McpTool> tools = new MortiseMcpToolsProvider().getTools();
        StringBuilder json = new StringBuilder();
        json.append("{\"tools\":[");
        for (int index = 0; index < tools.size(); index++) {
            if (index > 0) json.append(',');
            McpToolDescriptor descriptor = tools.get(index).getDescriptor();
            json.append('{');
            json.append("\"name\":\"").append(escape(descriptor.getName())).append("\",");
            json.append("\"title\":\"").append(escape(descriptor.getTitle())).append("\",");
            json.append("\"description\":\"").append(escape(descriptor.getDescription())).append("\",");
            json.append("\"category\":\"").append(escape(descriptor.getCategory().getShortName())).append("\",");
            json.append("\"fullyQualifiedName\":\"").append(escape(descriptor.getFullyQualifiedName())).append("\",");
            json.append("\"readOnly\":").append(Boolean.TRUE.equals(descriptor.getAnnotations().getReadOnlyHint())).append(',');
            json.append("\"idempotent\":").append(Boolean.TRUE.equals(descriptor.getAnnotations().getIdempotentHint())).append(',');
            json.append("\"inputSchema\":").append(schemaJson(descriptor.getInputSchema())).append(',');
            json.append("\"outputSchema\":").append(descriptor.getOutputSchema() == null
                    ? "null" : descriptor.getOutputSchema().prettyPrint());
            json.append('}');
        }
        json.append("]}");
        return json.toString();
    }

    private static String schemaJson(com.intellij.mcpserver.McpToolSchema schema) {
        return schema == null ? "null" : schema.prettyPrint();
    }

    /** JSON 字符串转义：保留非 ASCII 字符 */
    private static String escape(String value) {
        if (value == null) return "";
        StringBuilder out = new StringBuilder(value.length() + 8);
        for (int index = 0; index < value.length(); index++) {
            char c = value.charAt(index);
            switch (c) {
                case '"' -> out.append("\\\"");
                case '\\' -> out.append("\\\\");
                case '\n' -> out.append("\\n");
                case '\r' -> out.append("\\r");
                case '\t' -> out.append("\\t");
                case '\b' -> out.append("\\b");
                case '\f' -> out.append("\\f");
                default -> {
                    if (c < 0x20) {
                        out.append(String.format("\\u%04x", (int) c));
                    } else {
                        out.append(c);
                    }
                }
            }
        }
        return out.toString();
    }
}
