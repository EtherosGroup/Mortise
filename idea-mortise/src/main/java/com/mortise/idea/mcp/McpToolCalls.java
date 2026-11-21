/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.mcpserver.McpToolCallResult;
import com.intellij.mcpserver.McpToolCallResultContent;
import kotlinx.serialization.json.Json;
import kotlinx.serialization.json.JsonObject;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * 开发期工具调用自检：运行时不加载
 *
 * 每个工具用固定入参跑一次，输出 {工具名: {text, structuredContent, errorResult, error}}
 * tools/check-mcp.mjs 用本类确认 13 个工具在当前工作区都能产出结构化 JSON
 */
final class McpToolCalls {

    private McpToolCalls() {
    }

    /** 探针用例：工具名 → 入参 JSON；文件类用例在 examples 缺失时跳过 */
    private static @NotNull Map<String, String> cases() {
        Map<String, String> cases = new LinkedHashMap<>();
        String example = "examples/hexdump.mortise";
        boolean hasExample = Files.isRegularFile(Path.of(example));
        cases.put(MortiseMcpToolNames.VERSION, null);
        if (hasExample) {
            cases.put(MortiseMcpToolNames.CHECK, "{\"text\":\"fn helper() { s32 unused = 1; }\"}");
            cases.put(MortiseMcpToolNames.SYMBOLS, "{\"path\":\"" + example + "\"}");
            cases.put(MortiseMcpToolNames.TOKENS, "{\"path\":\"" + example + "\"}");
            cases.put(MortiseMcpToolNames.DEPS, "{\"path\":\"" + example + "\"}");
            cases.put(MortiseMcpToolNames.REFS, "{\"path\":\"" + example + "\"}");
            cases.put(MortiseMcpToolNames.BUILD, "{\"entry\":\"" + example + "\"}");
            cases.put(MortiseMcpToolNames.RUN, "{\"entry\":\"" + example + "\",\"timeoutMs\":3000}");
            cases.put(MortiseMcpToolNames.HOVER, "{\"path\":\"" + example + "\",\"line\":18,\"col\":6}");
            cases.put(MortiseMcpToolNames.DEFINITION, "{\"path\":\"" + example + "\",\"line\":18,\"col\":6}");
        }
        cases.put(MortiseMcpToolNames.FORMAT, "{\"text\":\"fn main(){let x:s32=1;}\"}");
        cases.put(MortiseMcpToolNames.WORKSPACE_CHECK, "{\"limit\":3}");
        cases.put(MortiseMcpToolNames.WORKSPACE_SYMBOLS, "{\"query\":\"main\",\"limit\":3}");
        return cases;
    }

    /** 调用结果 JSON */
    static @NotNull String callsJson() {
        StringBuilder json = new StringBuilder("{\"calls\":[");
        boolean first = true;
        for (Map.Entry<String, String> entry : cases().entrySet()) {
            if (!first) json.append(',');
            first = false;
            json.append("{\"name\":");
            appendString(json, entry.getKey());
            appendResult(json, entry.getKey(), entry.getValue());
            json.append('}');
        }
        json.append("],\"skipped\":").append(skippedJson()).append('}');
        return json.toString();
    }

    private static void appendResult(StringBuilder json, String name, @Nullable String argsJson) {
        try {
            JsonObject args = argsJson == null ? null : (JsonObject) Json.Default.parseToJsonElement(argsJson);
            McpToolCallResult result = MortiseMcpTools.call(name, McpContext.of(args, null));
            StringBuilder text = new StringBuilder();
            for (McpToolCallResultContent content : result.getContent()) {
                text.append(((McpToolCallResultContent.Text) content).getText());
            }
            json.append(",\"text\":");
            appendString(json, text.toString());
            json.append(",\"structuredContent\":").append(result.getStructuredContent() != null);
            json.append(",\"errorResult\":").append(result.isError());
        } catch (Throwable throwable) {
            String message = throwable.getMessage() == null ? throwable.getClass().getSimpleName() : throwable.getMessage();
            json.append(",\"error\":");
            appendString(json, message);
        }
    }

    private static String skippedJson() {
        return Files.isRegularFile(Path.of("examples/hexdump.mortise")) ? "[]" : "[\"examples/hexdump.mortise 不存在，文件类工具未调用\"]";
    }

    private static void appendString(StringBuilder json, String value) {
        json.append('"');
        for (int index = 0; index < value.length(); index++) {
            char c = value.charAt(index);
            switch (c) {
                case '"' -> json.append("\\\"");
                case '\\' -> json.append("\\\\");
                case '\n' -> json.append("\\n");
                case '\r' -> json.append("\\r");
                case '\t' -> json.append("\\t");
                default -> {
                    if (c < 0x20) json.append(String.format("\\u%04x", (int) c));
                    else json.append(c);
                }
            }
        }
        json.append('"');
    }
}
