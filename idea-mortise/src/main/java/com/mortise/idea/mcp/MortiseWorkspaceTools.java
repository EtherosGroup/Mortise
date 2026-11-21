/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.mcpserver.McpToolCallResult;
import com.mortise.idea.toolchain.CompilerRunner;
import kotlinx.serialization.json.JsonObject;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * 工作区与定位类工具
 *
 * 编译器 JSON 已在词法/引用层给出位置与类型，hover 与 definition 由 tokens + refs + symbols 组合得出
 * 与 VS Code 侧走 LSP 的实现相比，这里不依赖额外的 LSP 会话
 */
final class MortiseWorkspaceTools {

    /** 工作区符号扫描上限：限制进程调用次数与总耗时 */
    private static final int SCAN_LIMIT = 2000;

    /** 单次编译器调用的输入文件上限（编译器上限 64） */
    private static final int BATCH_SIZE = 60;

    private MortiseWorkspaceTools() {
    }

    /** 位置悬停 */
    static @NotNull McpToolCallResult hover(@NotNull McpContext context) throws Exception {
        Target target = targetAt(context);
        Map<String, Object> value = McpJson.object();
        value.put("found", target != null);
        value.put("markdown", target == null ? "" : target.markdown());
        return McpJson.result(value);
    }

    /** 位置定义 */
    static @NotNull McpToolCallResult definition(@NotNull McpContext context) throws Exception {
        Target target = targetAt(context);
        List<Object> locations = McpJson.array();
        if (target != null && target.declaration() != null) {
            Declaration declaration = target.declaration();
            Map<String, Object> location = McpJson.object();
            location.put("uri", uriOf(declaration.file()));
            location.put("file", declaration.file());
            location.put("line", declaration.line());
            location.put("col", declaration.col());
            locations.add(location);
        }
        Map<String, Object> value = McpJson.object();
        value.put("count", locations.size());
        value.put("locations", locations);
        return McpJson.result(value);
    }

    /** 工作区诊断：逐文件跑 --check --diagnostics-json */
    static @NotNull McpToolCallResult workspaceCheck(@NotNull McpContext context) throws Exception {
        context.requireCompiler();
        int limit = context.args().integer("limit", 50, 1, 200);
        boolean warnings = context.args().bool("warnings", true);

        List<Path> discovered = context.workspaceMortiseFiles(limit + 1);
        boolean truncated = discovered.size() > limit;
        List<Path> files = truncated ? discovered.subList(0, limit) : discovered;

        List<Object> entries = McpJson.array();
        int diagnosticCount = 0;
        int filesWithDiagnostics = 0;
        for (Path file : files) {
            List<String> flags = new ArrayList<>();
            flags.add("--check");
            flags.add("--diagnostics-json");
            if (warnings) flags.add("--warnings");
            CompilerRunner.Result result = McpCompiler.run(context, file, flags, CompilerRunner.DEFAULT_TIMEOUT_MS);
            JsonObject report = McpJson.parseObject(result.stdout());
            List<Object> diagnostics = McpJson.toJavaList(McpJson.member(report, "diagnostics"));
            diagnosticCount += diagnostics.size();
            if (diagnostics.isEmpty()) continue;
            filesWithDiagnostics++;
            Map<String, Object> entry = McpJson.object();
            entry.put("file", file.toString());
            entry.put("diagnostics", diagnostics);
            entries.add(entry);
        }

        Map<String, Object> value = McpJson.object();
        value.put("ok", diagnosticCount == 0);
        value.put("fileCount", files.size());
        value.put("diagnosticCount", diagnosticCount);
        value.put("filesWithDiagnostics", filesWithDiagnostics);
        value.put("truncated", truncated);
        value.put("warnings", warnings);
        value.put("files", entries);
        return McpJson.result(value);
    }

    /** 工作区符号：逐文件 --symbols-json，按名字子串过滤 */
    static @NotNull McpToolCallResult workspaceSymbols(@NotNull McpContext context) throws Exception {
        context.requireCompiler();
        String query = context.args().optionalString("query");
        String needle = query == null ? "" : query.toLowerCase(Locale.ROOT);
        int limit = context.args().integer("limit", 100, 1, 500);

        List<Path> files = context.workspaceMortiseFiles(SCAN_LIMIT);
        List<Object> symbols = McpJson.array();
        boolean truncated = false;
        for (int start = 0; start < files.size() && !truncated; start += BATCH_SIZE) {
            List<Path> batch = files.subList(start, Math.min(files.size(), start + BATCH_SIZE));
            List<JsonObject> reports = new ArrayList<>();
            try {
                reports.add(MortiseMcpTools.compilerJsonForFiles(context, batch, List.of("--symbols-json"), "--symbols-json"));
            } catch (McpToolError batchError) {
                /* 批次里有无法解析的文件时逐文件重试，单个文件失败不影响其余结果 */
                for (Path file : batch) {
                    try {
                        reports.add(MortiseMcpTools.compilerJson(context, file, List.of("--symbols-json"), "--symbols-json"));
                    } catch (McpToolError ignored) {
                        // 该文件无符号 JSON
                    }
                }
            }
            for (JsonObject output : reports) for (Object item : McpJson.toJavaList(McpJson.member(output, "symbols"))) {
                if (!(item instanceof Map<?, ?> symbol)) continue;
                Object name = symbol.get("name");
                String text = name == null ? "" : name.toString();
                if (!needle.isEmpty() && !text.toLowerCase(Locale.ROOT).contains(needle)) continue;
                symbols.add(item);
                if (symbols.size() > limit) {
                    truncated = true;
                    break;
                }
            }
        }
        List<Object> trimmed = truncated ? new ArrayList<>(symbols.subList(0, limit)) : symbols;

        Map<String, Object> value = McpJson.object();
        value.put("count", trimmed.size());
        value.put("truncated", truncated);
        value.put("symbols", trimmed);
        return McpJson.result(value);
    }

    // ---------- 位置查询 ----------

    /** 位置目标：markdown 与可选的声明位置 */
    private record Target(@NotNull String markdown, @Nullable Declaration declaration) {
    }

    /** 声明位置，行列 1-based */
    private record Declaration(@NotNull String file, int line, int col) {
    }

    /** 位置上的词法 token，行列 0-based */
    private record Token(@NotNull String text, @NotNull String kind, int line, int col, int length) {
        boolean contains(int targetLine, int targetColumn) {
            return line == targetLine && targetColumn >= col && targetColumn < col + length;
        }
    }

    private static @Nullable Target targetAt(@NotNull McpContext context) throws Exception {
        Path file = context.mortiseFile("path");
        int line = context.args().integer("line", 1, 1, 1_000_000);
        int col = context.args().integer("col", 1, 1, 1_000_000);

        JsonObject tokenReport = MortiseMcpTools.compilerJson(
                context, file, List.of("--tokens-json"), "--tokens-json");
        Token token = tokenAt(McpJson.toJavaList(McpJson.member(tokenReport, "tokens")), file, line - 1, col - 1);
        if (token == null) return null;

        JsonObject refsReport = MortiseMcpTools.compilerJsonWithStdlib(
                context, file, List.of("--refs-json", "--refs-doc-only"), "--refs-json");
        Map<?, ?> reference = findReference(McpJson.toJavaList(McpJson.member(refsReport, "refs")), file, token);
        if (reference != null) {
            String name = textOf(reference.get("name"));
            String kind = textOf(reference.get("kind"));
            String type = textOf(reference.get("type"));
            String declFile = textOf(reference.get("declFile"));
            int declLine = intOf(reference.get("declLine")) + 1;
            int declCol = intOf(reference.get("declCol")) + 1;
            String markdown = "**" + name + "** · " + kind + (type.isEmpty() ? "" : " · `" + type + "`")
                    + "\n\n声明：" + context.display(pathOf(declFile)) + ":" + declLine + ":" + declCol;
            return new Target(markdown, new Declaration(declFile, declLine, declCol));
        }

        JsonObject symbolReport = MortiseMcpTools.compilerJson(
                context, file, List.of("--symbols-json"), "--symbols-json");
        Map<?, ?> symbol = findSymbol(McpJson.toJavaList(McpJson.member(symbolReport, "symbols")), file, token);
        if (symbol != null) {
            String name = textOf(symbol.get("name"));
            String kind = textOf(symbol.get("kind"));
            String detail = textOf(symbol.get("detail"));
            String markdown = "**" + name + "** · " + kind
                    + (detail.isEmpty() ? "" : "\n\n```mortise\n" + detail + "\n```");
            return new Target(markdown, new Declaration(file.toString(), token.line() + 1, token.col() + 1));
        }

        if ("keyword".equals(token.kind())) {
            return new Target("关键字 `" + token.text() + "`", null);
        }
        return new Target("`" + token.text() + "` · " + token.kind(), null);
    }

    private static @Nullable Token tokenAt(List<Object> tokens, Path file, int line, int column) {
        Token fallback = null;
        for (Object item : tokens) {
            if (!(item instanceof Map<?, ?> token)) continue;
            if (!sameFile(textOf(token.get("file")), file)) continue;
            int tokenLine = intOf(token.get("line"));
            int tokenCol = intOf(token.get("col"));
            int length = Math.max(1, intOf(token.get("len")));
            String text = textOf(token.get("text"));
            String kind = textOf(token.get("kind"));
            Token candidate = new Token(text, kind, tokenLine, tokenCol, length);
            if (!candidate.contains(line, column)) continue;
            if ("ident".equals(kind) || "keyword".equals(kind)) return candidate;
            fallback = candidate;
        }
        return fallback;
    }

    private static @Nullable Map<?, ?> findReference(List<Object> references, Path file, Token token) {
        for (Object item : references) {
            if (!(item instanceof Map<?, ?> reference)) continue;
            if (intOf(reference.get("line")) != token.line()) continue;
            if (intOf(reference.get("col")) != token.col()) continue;
            if (!sameFile(textOf(reference.get("file")), file)) continue;
            return reference;
        }
        return null;
    }

    /** 符号匹配：先按「名字 + 声明行」，再退回「行列完全一致」（声明首列是类型名而非符号名） */
    private static @Nullable Map<?, ?> findSymbol(List<Object> symbols, Path file, Token token) {
        for (Object item : symbols) {
            if (!(item instanceof Map<?, ?> symbol)) continue;
            if (!sameFile(textOf(symbol.get("file")), file)) continue;
            if (intOf(symbol.get("line")) != token.line()) continue;
            if (textOf(symbol.get("name")).equals(token.text())) return symbol;
        }
        for (Object item : symbols) {
            if (!(item instanceof Map<?, ?> symbol)) continue;
            if (!sameFile(textOf(symbol.get("file")), file)) continue;
            if (intOf(symbol.get("line")) != token.line()) continue;
            if (intOf(symbol.get("col")) == token.col()) return symbol;
        }
        return null;
    }

    private static boolean sameFile(String value, Path file) {
        if (value == null || value.isEmpty()) return false;
        try {
            return Paths.get(value).toAbsolutePath().normalize().equals(file);
        } catch (Exception exception) {
            return false;
        }
    }

    private static String uriOf(String file) {
        try {
            return Paths.get(file).toAbsolutePath().toUri().toString();
        } catch (Exception exception) {
            return file;
        }
    }

    private static Path pathOf(String file) {
        try {
            return Paths.get(file);
        } catch (Exception exception) {
            return Paths.get("");
        }
    }

    private static String textOf(@Nullable Object value) {
        return value == null ? "" : value.toString();
    }

    private static int intOf(@Nullable Object value) {
        if (value instanceof Number number) return number.intValue();
        if (value == null) return 0;
        try {
            return Integer.parseInt(value.toString().trim());
        } catch (NumberFormatException exception) {
            return 0;
        }
    }
}
