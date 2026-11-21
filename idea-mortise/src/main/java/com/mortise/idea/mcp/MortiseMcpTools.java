/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.ide.plugins.IdeaPluginDescriptor;
import com.intellij.ide.plugins.PluginManager;
import com.intellij.mcpserver.McpToolCallResult;
import com.intellij.openapi.extensions.PluginId;
import com.mortise.idea.MortisePlugin;
import com.mortise.idea.toolchain.CompilerRunner;
import kotlinx.serialization.json.JsonObject;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * 工具分发与编译器 JSON 工具
 *
 * 编译类工具一律 argv 直传（不经过 shell）
 * symbols / tokens 只做词法语法解析，不并入标准库；其余子命令按设置探测标准库
 */
final class MortiseMcpTools {

    private MortiseMcpTools() {
    }

    static @NotNull McpToolCallResult call(@NotNull String name, @NotNull McpContext context) throws Exception {
        return switch (name) {
            case MortiseMcpToolNames.VERSION -> version(context);
            case MortiseMcpToolNames.CHECK -> check(context);
            case MortiseMcpToolNames.SYMBOLS -> symbols(context);
            case MortiseMcpToolNames.TOKENS -> tokens(context);
            case MortiseMcpToolNames.DEPS -> deps(context);
            case MortiseMcpToolNames.REFS -> refs(context);
            case MortiseMcpToolNames.BUILD -> MortiseBuildTools.build(context);
            case MortiseMcpToolNames.RUN -> MortiseBuildTools.run(context);
            case MortiseMcpToolNames.FORMAT -> MortiseBuildTools.format(context);
            case MortiseMcpToolNames.HOVER -> MortiseWorkspaceTools.hover(context);
            case MortiseMcpToolNames.DEFINITION -> MortiseWorkspaceTools.definition(context);
            case MortiseMcpToolNames.WORKSPACE_CHECK -> MortiseWorkspaceTools.workspaceCheck(context);
            case MortiseMcpToolNames.WORKSPACE_SYMBOLS -> MortiseWorkspaceTools.workspaceSymbols(context);
            default -> throw new McpToolError("未知工具：" + name);
        };
    }

    // ---------- 单文件工具 ----------

    /** 版本与运行环境 */
    static @NotNull McpToolCallResult version(@NotNull McpContext context) throws Exception {
        Path compiler = context.requireCompiler();
        McpProcessRunner.Result result = McpProcessRunner.run(
                List.of(compiler.toString(), "version"), context.primaryRoot(), null, 5_000);
        List<String> roots = new ArrayList<>();
        for (Path root : context.roots()) roots.add(root.toString());
        Path node = context.nodeExecutable();
        Path stdlib = context.stdlibDir();

        java.util.Map<String, Object> value = McpJson.object();
        value.put("ok", result.succeeded());
        value.put("compiler", compiler.toString());
        value.put("root", context.primaryRoot().toString());
        value.put("output", firstNonBlank(result.stdout(), result.stderr()));
        value.put("node", node == null ? "" : node.toString());
        value.put("nodeVersion", nodeVersion(context));
        value.put("platform", System.getProperty("os.name", "") + "-" + System.getProperty("os.arch", ""));
        value.put("roots", roots);
        value.put("stdlib", McpJson.display(stdlib));
        value.put("plugin", pluginVersion());
        value.put("builtinServer", McpBuiltinServer.describe());
        return McpJson.result(value);
    }

    /** 语义检查：path 或 text 二选一，text 优先 */
    static @NotNull McpToolCallResult check(@NotNull McpContext context) throws Exception {
        boolean warnings = context.args().bool("warnings", true);
        String text = context.args().text("text");
        Path file;
        Path tempDir = null;
        try {
            if (text != null && !text.trim().isEmpty()) {
                tempDir = java.nio.file.Files.createTempDirectory("mortise-mcp-check-");
                file = tempDir.resolve("snippet.mortise");
                java.nio.file.Files.writeString(file, text, java.nio.charset.StandardCharsets.UTF_8);
            } else {
                file = context.mortiseFile("path");
            }
            List<String> flags = new ArrayList<>();
            flags.add("--check");
            flags.add("--diagnostics-json");
            if (warnings) flags.add("--warnings");
            flags.addAll(stdlibFlags(context));

            CompilerRunner.Result result = McpCompiler.run(context, file, flags, CompilerRunner.DEFAULT_TIMEOUT_MS);
            JsonObject report = McpJson.parseObject(result.stdout());
            List<Object> diagnostics = McpJson.toJavaList(McpJson.member(report, "diagnostics"));
            boolean warningsAsErrors = McpJson.boolMember(report, "warningsAsErrors", false);
            McpJson.Clip stderr = McpJson.clip(result.stderr(), 8_192);

            java.util.Map<String, Object> value = McpJson.object();
            value.put("ok", result.succeeded());
            value.put("exitCode", result.exitCode());
            value.put("diagnostics", diagnostics);
            value.put("diagnosticCount", diagnostics.size());
            value.put("warningsAsErrors", warningsAsErrors);
            value.put("stderr", stderr.text());
            value.put("stderrTruncated", stderr.truncated());
            value.put("durationMs", result.durationMs());
            return McpJson.result(value);
        } finally {
            deleteQuietly(tempDir);
        }
    }

    /** 声明级符号：只解析语法，结果即编译器 JSON */
    static @NotNull McpToolCallResult symbols(@NotNull McpContext context) throws Exception {
        Path file = context.mortiseFile("path");
        return McpJson.payload(compilerJson(context, file, List.of("--symbols-json"), "--symbols-json"));
    }

    /** 词法 token：只做词法 */
    static @NotNull McpToolCallResult tokens(@NotNull McpContext context) throws Exception {
        Path file = context.mortiseFile("path");
        return McpJson.payload(compilerJson(context, file, List.of("--tokens-json"), "--tokens-json"));
    }

    /** 依赖 JSON：并入标准库 */
    static @NotNull McpToolCallResult deps(@NotNull McpContext context) throws Exception {
        Path file = context.mortiseFile("path");
        List<String> flags = new ArrayList<>();
        flags.add("--deps-json");
        flags.addAll(stdlibFlags(context));
        return McpJson.payload(compilerJsonWithStdlib(context, file, flags, "--deps-json"));
    }

    /** 引用/调用 JSON：docOnly 默认 true */
    static @NotNull McpToolCallResult refs(@NotNull McpContext context) throws Exception {
        Path file = context.mortiseFile("path");
        boolean docOnly = context.args().bool("docOnly", true);
        List<String> flags = new ArrayList<>();
        flags.add("--refs-json");
        if (docOnly) flags.add("--refs-doc-only");
        flags.addAll(stdlibFlags(context));
        return McpJson.payload(compilerJsonWithStdlib(context, file, flags, "--refs-json"));
    }

    // ---------- 公共 ----------

    /** 不经 CompilerRunner 的编译器调用：symbols/tokens 不并入标准库 */
    static @NotNull McpProcessRunner.Result runCompiler(@NotNull McpContext context,
                                                       @NotNull Path file,
                                                       @NotNull List<String> flags) throws Exception {
        Path compiler = context.requireCompiler();
        List<String> command = new ArrayList<>();
        command.add(compiler.toString());
        command.addAll(flags);
        command.add(file.toString());
        command.addAll(context.extraArgs());
        return McpProcessRunner.run(command, file.getParent(), null, CompilerRunner.DEFAULT_TIMEOUT_MS);
    }

    static @NotNull JsonObject compilerJson(@NotNull McpContext context,
                                            @NotNull Path file,
                                            @NotNull List<String> flags,
                                            @NotNull String what) throws Exception {
        McpProcessRunner.Result result = runCompiler(context, file, flags);
        return requireJson(result.stdout(), result.stderr(), what);
    }

    /** 多输入文件调用：符号/词法类子命令允许一次编译多个文件（编译器上限 64） */
    static @NotNull JsonObject compilerJsonForFiles(@NotNull McpContext context,
                                                    @NotNull List<Path> files,
                                                    @NotNull List<String> flags,
                                                    @NotNull String what) throws Exception {
        Path compiler = context.requireCompiler();
        List<String> command = new ArrayList<>();
        command.add(compiler.toString());
        command.addAll(flags);
        for (Path file : files) command.add(file.toString());
        command.addAll(context.extraArgs());
        McpProcessRunner.Result result = McpProcessRunner.run(
                command, files.get(0).getParent(), null, CompilerRunner.DEFAULT_TIMEOUT_MS);
        return requireJson(result.stdout(), result.stderr(), what);
    }

    static @NotNull JsonObject compilerJsonWithStdlib(@NotNull McpContext context,
                                                      @NotNull Path file,
                                                      @NotNull List<String> flags,
                                                      @NotNull String what) throws Exception {
        CompilerRunner.Result result = McpCompiler.run(context, file, flags, CompilerRunner.DEFAULT_TIMEOUT_MS);
        return requireJson(result.stdout(), result.stderr(), what);
    }

    private static @NotNull JsonObject requireJson(@Nullable String stdout, @Nullable String stderr, @NotNull String what) {
        String text = stdout == null ? "" : stdout.trim();
        if (text.isEmpty()) {
            throw new McpToolError(what + " 失败：" + firstNonBlank(stderr, "编译器无输出"));
        }
        JsonObject output = McpJson.parseObject(text);
        if (output == null) {
            throw new McpToolError(what + " 输出不是合法 JSON：" + McpJson.clip(text, 512).text());
        }
        return output;
    }

    static @NotNull List<String> stdlibFlags(@NotNull McpContext context) {
        List<String> flags = new ArrayList<>();
        Path stdlib = context.optionalDirectory("stdlib", "stdlib 目录");
        if (stdlib != null) {
            flags.add("--stdlib");
            flags.add(stdlib.toString());
        }
        return flags;
    }

    static @NotNull List<String> compileFlags(@NotNull McpContext context) {
        List<String> flags = new ArrayList<>();
        if (context.args().bool("warnings", false)) flags.add("--warnings");
        if (context.args().bool("debug", false)) flags.add("-g");
        if (context.args().bool("noGc", false)) flags.add("--no-gc");
        if (context.args().bool("noIcf", false)) flags.add("--no-icf");
        if (context.args().bool("boundsCheck", false)) flags.add("--bounds-check");
        int heapSize = context.args().integer("heapSize", 0, 65_536, 1_073_741_824);
        if (heapSize > 0) {
            flags.add("--heap-size");
            flags.add(Integer.toString(heapSize));
        }
        flags.addAll(stdlibFlags(context));
        return flags;
    }

    static void deleteQuietly(@Nullable Path directory) {
        if (directory == null) return;
        try (var stream = java.nio.file.Files.walk(directory)) {
            stream.sorted(java.util.Comparator.reverseOrder()).forEach(path -> {
                try {
                    java.nio.file.Files.deleteIfExists(path);
                } catch (Exception ignored) {
                    // 临时目录残留不影响结果
                }
            });
        } catch (Exception ignored) {
            // 同上
        }
    }

    static @NotNull String firstNonBlank(@Nullable String first, @Nullable String second) {
        String value = first == null ? "" : first.trim();
        if (!value.isEmpty()) return value;
        String fallback = second == null ? "" : second.trim();
        return fallback;
    }

    static @NotNull String describe(@NotNull Throwable throwable) {
        String message = throwable.getMessage();
        if (message == null || message.isBlank()) return throwable.getClass().getSimpleName();
        return message;
    }

    private static @NotNull String nodeVersion(@NotNull McpContext context) {
        Path node = context.nodeExecutable();
        if (node == null) return "";
        try {
            McpProcessRunner.Result result = McpProcessRunner.run(
                    List.of(node.toString(), "--version"), context.primaryRoot(), null, 3_000);
            return firstNonBlank(result.stdout(), "");
        } catch (Exception exception) {
            return "";
        }
    }

    private static @NotNull String pluginVersion() {
        try {
            IdeaPluginDescriptor descriptor = PluginManager.getPlugin(PluginId.getId(MortisePlugin.PLUGIN_ID));
            if (descriptor != null && descriptor.getVersion() != null) return descriptor.getVersion();
        } catch (Throwable ignored) {
            // 非插件运行环境（单测/脚本）没有插件描述
        }
        return "dev";
    }
}
