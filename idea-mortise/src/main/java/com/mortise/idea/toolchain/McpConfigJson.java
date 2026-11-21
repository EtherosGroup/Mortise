/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.List;

// MCP 客户端配置（mcpServers.mortise）：与 vscode-mortise/src/mcpconfig.js 同形
// 纯 JDK 实现；tools/check-integration.mjs 编译本文件后与 Node 侧结果逐字节对照
public final class McpConfigJson {

    private McpConfigJson() {
    }

    public static @NotNull String build(@NotNull String nodePath,
                                        @NotNull String serverEntry,
                                        @Nullable String root,
                                        @Nullable String compiler) {
        List<String> args = new ArrayList<>();
        args.add(serverEntry);
        if (isPresent(root)) {
            args.add("--root");
            args.add(root);
        }
        if (isPresent(compiler)) {
            args.add("--compiler");
            args.add(compiler);
        }

        StringBuilder json = new StringBuilder();
        json.append("{\n");
        json.append("  \"mcpServers\": {\n");
        json.append("    \"mortise\": {\n");
        json.append("      \"command\": ").append(quote(nodePath)).append(",\n");
        json.append("      \"args\": [\n");
        for (int index = 0; index < args.size(); index++) {
            json.append("        ").append(quote(args.get(index)));
            json.append(index + 1 < args.size() ? ",\n" : "\n");
        }
        json.append("      ]\n");
        json.append("    }\n");
        json.append("  }\n");
        json.append("}");
        return json.toString();
    }

    private static boolean isPresent(@Nullable String value) {
        return value != null && !value.isBlank();
    }

    // 与 JSON.stringify 相同的转义：引号、反斜杠、控制字符；非 ASCII 原样保留
    private static @NotNull String quote(@NotNull String value) {
        StringBuilder out = new StringBuilder(value.length() + 2);
        out.append('"');
        for (int index = 0; index < value.length(); index++) {
            char c = value.charAt(index);
            switch (c) {
                case '"' -> out.append("\\\"");
                case '\\' -> out.append("\\\\");
                case '\b' -> out.append("\\b");
                case '\f' -> out.append("\\f");
                case '\n' -> out.append("\\n");
                case '\r' -> out.append("\\r");
                case '\t' -> out.append("\\t");
                default -> {
                    if (c < 0x20) out.append(String.format("\\u%04x", (int) c));
                    else out.append(c);
                }
            }
        }
        out.append('"');
        return out.toString();
    }
}
