/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.mcpserver.McpToolCallResult;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.CompilerRunner;
import com.mortise.idea.toolchain.RuntimeInstaller;
import kotlinx.serialization.json.JsonObject;
import org.jetbrains.annotations.NotNull;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/** 构建、运行与格式化工具 */
final class MortiseBuildTools {

    private static final int MAX_FORMAT_BYTES = 2 * 1024 * 1024;

    private MortiseBuildTools() {
    }

    /** 编译成 ELF；未指定 out 时写到系统临时目录 */
    static @NotNull McpToolCallResult build(@NotNull McpContext context) throws Exception {
        Path entry = context.mortiseFile("entry");
        Path out = context.optionalOutput("out", new String[]{".elf"}, "参数 'out'");
        Path tempDir = null;
        if (out == null) {
            tempDir = Files.createTempDirectory("mortise-mcp-build-");
            out = tempDir.resolve("prog.elf");
        } else if (out.getParent() != null) {
            Files.createDirectories(out.getParent());
        }
        List<String> flags = new ArrayList<>();
        flags.add("--elf");
        flags.add("-o");
        flags.add(out.toString());
        flags.addAll(MortiseMcpTools.compileFlags(context));

        CompilerRunner.Result result = compile(context, entry, flags);
        long sizeBytes = Files.isRegularFile(out) ? Files.size(out) : -1;
        Map<String, Object> value = McpJson.object();
        value.put("ok", result.succeeded());
        value.put("exitCode", result.exitCode());
        value.put("outputPath", result.succeeded() ? out.toString() : null);
        value.put("sizeBytes", sizeBytes);
        value.put("stdout", McpJson.clip(result.stdout(), 8_192).text());
        value.put("stderr", McpJson.clip(result.stderr(), 16_384).text());
        value.put("durationMs", result.durationMs());
        return McpJson.result(value);
    }

    /** 编译到临时 ELF 后执行；stdin/args/超时可控 */
    static @NotNull McpToolCallResult run(@NotNull McpContext context) throws Exception {
        Path entry = context.mortiseFile("entry");
        List<String> programArgs = context.args().stringArray("args");
        String stdin = context.args().optionalString("stdin");
        int timeoutMs = context.args().integer("timeoutMs", 5_000, 100, 30_000);

        Path tempDir = Files.createTempDirectory("mortise-mcp-run-");
        try {
            Path elf = tempDir.resolve("prog.elf");
            List<String> flags = new ArrayList<>();
            flags.add("--elf");
            flags.add("-o");
            flags.add(elf.toString());
            flags.addAll(MortiseMcpTools.compileFlags(context));
            CompilerRunner.Result build = compile(context, entry, flags);
            if (!build.succeeded()) {
                Map<String, Object> value = McpJson.object();
                value.put("ok", false);
                value.put("phase", "build");
                value.put("exitCode", build.exitCode());
                value.put("stdout", McpJson.clip(build.stdout(), 8_192).text());
                value.put("stderr", McpJson.clip(build.stderr(), 16_384).text());
                value.put("durationMs", build.durationMs());
                return McpJson.result(value);
            }

            List<String> command = new ArrayList<>();
            command.add(elf.toString());
            command.addAll(programArgs);
            McpProcessRunner.Result executed = McpProcessRunner.run(
                    command, context.primaryRoot(), stdin == null ? "" : stdin, timeoutMs);
            McpJson.Clip stdout = McpJson.clip(executed.stdout(), 256 * 1024);
            McpJson.Clip stderr = McpJson.clip(executed.stderr(), 64 * 1024);
            Map<String, Object> value = McpJson.object();
            value.put("ok", executed.succeeded());
            value.put("phase", "run");
            value.put("exitCode", executed.exitCode());
            value.put("signal", null);
            value.put("timedOut", executed.timedOut());
            value.put("stdout", stdout.text());
            value.put("stdoutTruncated", stdout.truncated());
            value.put("stderr", stderr.text());
            value.put("stderrTruncated", stderr.truncated());
            value.put("durationMs", executed.durationMs());
            return McpJson.result(value);
        } finally {
            MortiseMcpTools.deleteQuietly(tempDir);
        }
    }

    /** 格式化：走随插件分发的 cli/format.mjs，与 LSP 同一套格式化器 */
    static @NotNull McpToolCallResult format(@NotNull McpContext context) throws Exception {
        String text = context.args().text("text");
        if (text == null) throw new McpToolError("参数 'text' 必须是字符串");
        if (text.length() > MAX_FORMAT_BYTES) throw new McpToolError("text 超过 2 MiB，拒绝格式化");
        Path node = context.requireNode();
        Path entry = formatEntry();
        Map<String, Object> options = formatOptions(context);

        Path tempFile = Files.createTempFile("mortise-mcp-format-", ".mortise");
        try {
            Files.writeString(tempFile, text, StandardCharsets.UTF_8);
            List<String> command = List.of(
                    node.toString(),
                    entry.toString(),
                    "--options",
                    McpJson.stringify(options),
                    tempFile.toString());
            McpProcessRunner.Result result = McpProcessRunner.run(
                    command, context.primaryRoot(), null, CompilerRunner.DEFAULT_TIMEOUT_MS);
            if (!result.succeeded()) {
                throw new McpToolError("格式化失败：" + MortiseMcpTools.firstNonBlank(result.stderr(), result.stdout()));
            }
            String formatted = result.stdout();
            Map<String, Object> value = McpJson.object();
            value.put("ok", true);
            value.put("changed", !formatted.equals(text));
            value.put("text", formatted);
            value.put("options", options);
            return McpJson.result(value);
        } finally {
            try {
                Files.deleteIfExists(tempFile);
            } catch (Exception ignored) {
                // 临时文件残留不影响结果
            }
        }
    }

    private static @NotNull CompilerRunner.Result compile(@NotNull McpContext context,
                                                          @NotNull Path entry,
                                                          @NotNull List<String> flags) {
        try {
            return McpCompiler.run(context, entry, flags, CompilerRunner.DEFAULT_TIMEOUT_MS);
        } catch (McpToolError error) {
            throw error;
        } catch (Exception exception) {
            throw new McpToolError("调用 mortisec 失败：" + MortiseMcpTools.describe(exception));
        }
    }

    /** 格式化入口：插件运行时目录；无应用实例时按 MORTISE_RUNTIME_DIR 定位 */
    private static @NotNull Path formatEntry() {
        try {
            Path entry = RuntimeInstaller.formatEntry();
            if (Files.isRegularFile(entry)) return entry;
        } catch (Throwable ignored) {
            // 无应用实例时路径管理器不可用
        }
        String env = System.getenv("MORTISE_RUNTIME_DIR");
        if (env != null && !env.isBlank()) {
            Path entry = Path.of(env.trim()).resolve("cli").resolve("format.mjs");
            if (Files.isRegularFile(entry)) return entry;
        }
        throw new McpToolError("插件运行时缺少 cli/format.mjs：解包未完成或插件安装不完整");
    }

    /** 格式化选项：入参优先，缺省取设置页；无应用实例时用内置缺省 */
    private static @NotNull Map<String, Object> formatOptions(@NotNull McpContext context) {
        JsonObject raw = context.args().object("options");
        int defaultLineWidth = 0;
        boolean defaultAlignCaseValues = false;
        try {
            MortiseSettings settings = context.settings();
            defaultLineWidth = settings.formatLineWidth();
            defaultAlignCaseValues = settings.isAlignCaseValues();
        } catch (Throwable ignored) {
            // 无应用实例的脚本环境没有设置页
        }
        Map<String, Object> options = McpJson.object();
        options.put("tabSize", member(raw, "tabSize", 4, 1, 16));
        options.put("insertSpaces", member(raw, "insertSpaces", true));
        options.put("lineWidth", member(raw, "lineWidth", defaultLineWidth, 0, 1_000));
        options.put("alignCaseValues", member(raw, "alignCaseValues", defaultAlignCaseValues));
        return options;
    }

    private static int member(JsonObject object, String key, int fallback, int min, int max) {
        String raw = McpJson.rawMember(object, key);
        if (raw == null) return fallback;
        long parsed;
        try {
            parsed = Long.parseLong(raw.trim());
        } catch (NumberFormatException exception) {
            return fallback;
        }
        if (parsed < min || parsed > max) return fallback;
        return (int) parsed;
    }

    private static boolean member(JsonObject object, String key, boolean fallback) {
        return McpJson.boolMember(object, key, fallback);
    }
}
