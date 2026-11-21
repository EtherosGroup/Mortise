/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.JsonParser;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/*
 * mortisec --diagnostics-json 输出解析
 *
 * 输出形状（compiler/src/main.c 的 diag_json_finish）：
 *   {"format":"mortise-diagnostics/1","warningsAsErrors":false,
 *    "diagnostics":[{"file":"","line":4,"col":28,"severity":"error","message":"..."}]}
 * 行列 1 起；line/col 为 0 表示命令行级诊断（没有位置），file 为空串表示诊断属于第一个输入文件
 * severity 只取 error / warning；缺失或未知一律 error
 */
public final class Diagnostics {

    public enum Severity { ERROR, WARNING }

    // 旧形状：只含位置与消息，保持 lang/ 包既有用法
    public record Diagnostic(int line, int column, @NotNull Severity severity, @NotNull String message) {
        public boolean fileLevel() {
            return line <= 0 || column <= 0;
        }
    }

    public record Report(boolean warningsAsErrors, @NotNull List<Diagnostic> diagnostics) {
        public long errorCount() {
            return diagnostics.stream().filter(d -> d.severity() == Severity.ERROR).count();
        }

        public long warningCount() {
            return diagnostics.stream().filter(d -> d.severity() == Severity.WARNING).count();
        }
    }

    // 带文件名与「有无位置」的完整形状
    public record Item(@NotNull String file,
                       int line,
                       int column,
                       @NotNull Severity severity,
                       @NotNull String message) {
        public boolean fileLevel() {
            return line <= 0 || column <= 0;
        }
    }

    public record Parsed(boolean warningsAsErrors, @NotNull List<Item> items) {
        public long errorCount() {
            return items.stream().filter(item -> item.severity() == Severity.ERROR).count();
        }

        public long warningCount() {
            return items.stream().filter(item -> item.severity() == Severity.WARNING).count();
        }
    }

    private Diagnostics() {
    }

    // 解析诊断 JSON；格式不符返回 null
    public static @Nullable Report parse(@Nullable String json) {
        Parsed parsed = parseAll(json);
        if (parsed == null) return null;
        List<Diagnostic> items = new ArrayList<>(parsed.items().size());
        for (Item item : parsed.items()) {
            items.add(new Diagnostic(Math.max(1, item.line()), Math.max(1, item.column()),
                    item.severity(), item.message()));
        }
        return new Report(parsed.warningsAsErrors(), Collections.unmodifiableList(items));
    }

    public static @Nullable Parsed parseAll(@Nullable String text) {
        if (text == null || text.isBlank()) return null;
        JsonElement root;
        try {
            root = JsonParser.parseString(text.trim());
        } catch (JsonParseException | IllegalStateException e) {
            return null;
        }
        if (!root.isJsonObject()) return null;
        JsonObject object = root.getAsJsonObject();
        if (!object.has("diagnostics") || !object.get("diagnostics").isJsonArray()) return null;
        JsonArray array = object.getAsJsonArray("diagnostics");
        List<Item> items = new ArrayList<>(array.size());
        for (JsonElement element : array) {
            if (!element.isJsonObject()) continue;
            JsonObject item = element.getAsJsonObject();
            String message = asString(item, "message");
            if (message == null || message.isEmpty()) continue;
            String severityText = asString(item, "severity");
            Severity severity = "warning".equalsIgnoreCase(severityText) ? Severity.WARNING : Severity.ERROR;
            String file = asString(item, "file");
            items.add(new Item(file == null ? "" : file, asInt(item, "line"), asInt(item, "col"),
                    severity, message));
        }
        boolean warningsAsErrors = object.has("warningsAsErrors")
                && object.get("warningsAsErrors").isJsonPrimitive()
                && object.get("warningsAsErrors").getAsBoolean();
        return new Parsed(warningsAsErrors, Collections.unmodifiableList(items));
    }

    // stdout 优先，其次 stderr：--diagnostics-json 建临时文件失败时会退回 stderr 文本
    public static @Nullable Parsed parseStreams(@Nullable String stdout, @Nullable String stderr) {
        Parsed parsed = parseAll(stdout);
        if (parsed != null) return parsed;
        return parseAll(stderr);
    }

    private static int asInt(JsonObject object, String key) {
        JsonElement element = object.get(key);
        if (element == null || element.isJsonNull() || !element.isJsonPrimitive()) return 0;
        try {
            return element.getAsInt();
        } catch (NumberFormatException | UnsupportedOperationException e) {
            return 0;
        }
    }

    private static @Nullable String asString(JsonObject object, String key) {
        JsonElement element = object.get(key);
        if (element == null || element.isJsonNull() || !element.isJsonPrimitive()) return null;
        try {
            return element.getAsString();
        } catch (UnsupportedOperationException e) {
            return null;
        }
    }
}
