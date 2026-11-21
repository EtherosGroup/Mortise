/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import kotlinx.serialization.json.JsonArray;
import kotlinx.serialization.json.JsonElement;
import kotlinx.serialization.json.JsonNull;
import kotlinx.serialization.json.JsonObject;
import kotlinx.serialization.json.JsonPrimitive;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.List;

/** 工具入参读取：缺省值、类型校验、越界报错 */
final class McpArgs {

    private final JsonObject values;

    McpArgs(@Nullable JsonObject values) {
        this.values = values;
    }

    static @NotNull McpArgs of(@Nullable JsonObject values) {
        return new McpArgs(values);
    }

    @Nullable String optionalString(@NotNull String key) {
        JsonElement element = element(key);
        if (!(element instanceof JsonPrimitive primitive) || primitive instanceof JsonNull) return null;
        if (!primitive.isString()) throw new McpToolError("参数 '" + key + "' 必须是字符串");
        return primitive.getContent();
    }

    @NotNull String string(@NotNull String key) {
        String value = optionalString(key);
        if (value == null || value.trim().isEmpty()) throw new McpToolError("参数 '" + key + "' 必须是非空字符串");
        return value;
    }

    @Nullable String text(@NotNull String key) {
        JsonElement element = element(key);
        if (!(element instanceof JsonPrimitive primitive) || primitive instanceof JsonNull) return null;
        if (!primitive.isString()) throw new McpToolError("参数 '" + key + "' 必须是字符串");
        return primitive.getContent();
    }

    boolean bool(@NotNull String key, boolean fallback) {
        JsonElement element = element(key);
        if (!(element instanceof JsonPrimitive primitive) || primitive instanceof JsonNull) return fallback;
        String content = primitive.getContent();
        if ("true".equals(content)) return true;
        if ("false".equals(content)) return false;
        throw new McpToolError("参数 '" + key + "' 必须是布尔值");
    }

    int integer(@NotNull String key, int fallback, int min, int max) {
        JsonElement element = element(key);
        if (!(element instanceof JsonPrimitive primitive) || primitive instanceof JsonNull) return fallback;
        long value;
        try {
            value = Long.parseLong(primitive.getContent().trim());
        } catch (NumberFormatException exception) {
            throw new McpToolError("参数 '" + key + "' 必须是整数");
        }
        if (value < min || value > max) {
            throw new McpToolError("参数 '" + key + "' 超出范围 " + min + ".." + max + "：" + value);
        }
        return (int) value;
    }

    @NotNull List<String> stringArray(@NotNull String key) {
        JsonElement element = element(key);
        if (element == null || element instanceof JsonNull) return new ArrayList<>();
        if (!(element instanceof JsonArray array)) throw new McpToolError("参数 '" + key + "' 必须是字符串数组");
        List<String> values = new ArrayList<>();
        for (JsonElement item : array) {
            if (!(item instanceof JsonPrimitive primitive) || !primitive.isString() || primitive instanceof JsonNull) {
                throw new McpToolError("参数 '" + key + "' 必须是字符串数组");
            }
            values.add(primitive.getContent());
        }
        return values;
    }

    /** 子对象；缺省返回 null */
    @Nullable JsonObject object(@NotNull String key) {
        JsonElement element = element(key);
        if (element == null || element instanceof JsonNull) return null;
        if (!(element instanceof JsonObject object)) throw new McpToolError("参数 '" + key + "' 必须是对象");
        return object;
    }

    private @Nullable JsonElement element(@NotNull String key) {
        if (values == null) return null;
        JsonElement element = values.get(key);
        return element instanceof JsonNull ? null : element;
    }
}
