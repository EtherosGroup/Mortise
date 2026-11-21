/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.intellij.mcpserver.McpToolCallResult;
import kotlinx.serialization.json.Json;
import kotlinx.serialization.json.JsonArray;
import kotlinx.serialization.json.JsonElement;
import kotlinx.serialization.json.JsonNull;
import kotlinx.serialization.json.JsonObject;
import kotlinx.serialization.json.JsonPrimitive;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * 工具结果 JSON
 *
 * 文本与 structuredContent 由同一份值生成，协议两侧同源
 * Gson 负责排版，kotlinx 负责结构化内容
 */
final class McpJson {

    private static final Gson GSON = new GsonBuilder()
            .setPrettyPrinting()
            .disableHtmlEscaping()
            .create();

    private McpJson() {
    }

    /** 工具成功结果 */
    static @NotNull McpToolCallResult result(@NotNull Map<String, ?> value) {
        String text = GSON.toJson(value);
        return McpToolCallResult.Companion.text(text, objectOrNull(text));
    }

    /** 工具错误结果 */
    static @NotNull McpToolCallResult error(@NotNull String message) {
        Map<String, Object> value = object();
        value.put("ok", false);
        value.put("error", message);
        return error(value);
    }

    /** 工具错误结果，带字段 */
    static @NotNull McpToolCallResult error(@NotNull Map<String, ?> value) {
        String text = GSON.toJson(value);
        return McpToolCallResult.Companion.error(text, objectOrNull(text));
    }

    /** 编译器 JSON 透传 */
    static @NotNull McpToolCallResult payload(@Nullable JsonElement element) {
        if (element == null) return error("编译器无 JSON 输出");
        String text = GSON.toJson(toJava(element));
        return McpToolCallResult.Companion.text(text, element instanceof JsonObject object ? object : null);
    }

    /** 新建有序对象 */
    static @NotNull Map<String, Object> object() {
        return new LinkedHashMap<>();
    }

    /** 新建数组 */
    static @NotNull List<Object> array() {
        return new ArrayList<>();
    }

    static @NotNull String stringify(@NotNull Object value) {
        return GSON.toJson(value);
    }

    static @Nullable JsonElement parse(@Nullable String text) {
        if (text == null) return null;
        String trimmed = text.trim();
        if (trimmed.isEmpty()) return null;
        try {
            return Json.Default.parseToJsonElement(trimmed);
        } catch (RuntimeException exception) {
            return null;
        }
    }

    static @Nullable JsonObject parseObject(@Nullable String text) {
        return parse(text) instanceof JsonObject object ? object : null;
    }

    private static @Nullable JsonObject objectOrNull(@NotNull String text) {
        return parse(text) instanceof JsonObject object ? object : null;
    }

    static @Nullable String stringMember(@Nullable JsonObject object, @NotNull String key) {
        if (object == null) return null;
        JsonElement element = object.get(key);
        if (!(element instanceof JsonPrimitive primitive) || primitive instanceof JsonNull) return null;
        return primitive.isString() ? primitive.getContent() : null;
    }

    /** 标量原文：数字与布尔也返回内容 */
    static @Nullable String rawMember(@Nullable JsonObject object, @NotNull String key) {
        if (object == null) return null;
        JsonElement element = object.get(key);
        if (!(element instanceof JsonPrimitive primitive) || primitive instanceof JsonNull) return null;
        return primitive.getContent();
    }

    static @Nullable JsonElement member(@Nullable JsonObject object, @NotNull String key) {
        return object == null ? null : object.get(key);
    }

    static boolean boolMember(@Nullable JsonObject object, @NotNull String key, boolean fallback) {
        JsonElement element = member(object, key);
        if (!(element instanceof JsonPrimitive primitive) || primitive instanceof JsonNull) return fallback;
        String content = primitive.getContent();
        if ("true".equals(content)) return true;
        if ("false".equals(content)) return false;
        return fallback;
    }

    /** 数组元素转为 Java 值（对象 → Map，数组 → List） */
    static @NotNull List<Object> toJavaList(@Nullable JsonElement element) {
        List<Object> values = array();
        if (!(element instanceof JsonArray array)) return values;
        for (JsonElement item : array) values.add(toJava(item));
        return values;
    }

    /** kotlinx JSON → Java 值 */
    static @Nullable Object toJava(@Nullable JsonElement element) {
        if (element == null || element instanceof JsonNull) return null;
        if (element instanceof JsonObject object) {
            Map<String, Object> value = object();
            for (Map.Entry<String, JsonElement> entry : object.entrySet()) {
                value.put(entry.getKey(), toJava(entry.getValue()));
            }
            return value;
        }
        if (element instanceof JsonArray array) {
            List<Object> values = array();
            for (JsonElement item : array) values.add(toJava(item));
            return values;
        }
        JsonPrimitive primitive = (JsonPrimitive) element;
        if (primitive.isString()) return primitive.getContent();
        String content = primitive.getContent();
        if ("true".equals(content)) return true;
        if ("false".equals(content)) return false;
        if ("null".equals(content)) return null;
        try {
            return Long.valueOf(content);
        } catch (NumberFormatException ignored) {
            try {
                return Double.valueOf(content);
            } catch (NumberFormatException ignoredAgain) {
                return content;
            }
        }
    }

    /** 输出截断 */
    static @NotNull Clip clip(@Nullable String text, int limit) {
        String value = text == null ? "" : text;
        if (value.length() <= limit) return new Clip(value, false, value.length());
        return new Clip(value.substring(0, limit), true, value.length());
    }

    static @NotNull String display(@Nullable Path path) {
        return path == null ? "" : path.toString();
    }

    /** 截断结果 */
    record Clip(@NotNull String text, boolean truncated, int bytes) {
    }
}
