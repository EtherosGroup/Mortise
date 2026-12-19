/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.execution.configurations.GeneralCommandLine;
import com.intellij.execution.process.CapturingProcessHandler;
import com.intellij.execution.process.ProcessOutput;
import com.intellij.openapi.progress.ProgressIndicator;
import com.intellij.openapi.project.Project;
import com.mortise.idea.settings.MortiseSettings;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

// mortisec 调用封装
//
// 参数一律 argv 直传，不经过 shell；工作目录取源文件所在目录，
// 便于编译器按相对路径解析 import
public final class CompilerRunner {

    public static final int DEFAULT_TIMEOUT_MS = 30_000;

    /** --version 的等待上限：编译器自报标识是毫秒级操作 */
    public static final int VERSION_TIMEOUT_MS = 3_000;

    /** 调用结果 */
    public record Result(int exitCode, @NotNull String stdout, @NotNull String stderr, long durationMs) {
        public boolean succeeded() {
            return exitCode == 0;
        }
    }

    /** 编译器缺失 */
    public static final class MissingCompilerException extends RuntimeException {
        public MissingCompilerException(@NotNull String message) {
            super(message);
        }
    }

    private CompilerRunner() {
    }

    /** 语义检查当前文件内容（写入同目录临时快照后检查，行号与编辑器一致） */
    public static @NotNull Result checkText(@Nullable Project project,
                                            @NotNull Path sourceFile,
                                            @NotNull String text,
                                            boolean warnings) throws Exception {
        Path snapshot = null;
        try {
            snapshot = writeSnapshot(sourceFile, text);
            List<String> args = checkArgs(warnings);
            // 快照替代的是原文件：原文件若在标准库目录里，`--stdlib` 会把原文件也收录进来
            // 同一批声明进单元两次，报 duplicate declaration
            // 快照与被替代的原文件都从 `--stdlib` 收录里排除（快照路径与原文件路径不同）
            // （快照名 `.mortise-idea-*.mortise` 以点开头，当前扫描会跳过）
            return run(project, snapshot, args, DEFAULT_TIMEOUT_MS, sourceFile, snapshot);
        } finally {
            if (snapshot != null) {
                try {
                    Files.deleteIfExists(snapshot);
                } catch (Exception ignored) {
                    // 快照残留不影响结果
                }
            }
        }
    }

    // 编译器自报标识：mortisec <版本> · abi <数> · commit <哈希> · target <平台>
    //
    // 未配置编译器、执行失败或输出为空时返回 null；工具链信息面板据此给一行版本
    // 调用方须在后台线程：EDT 上同步等进程会被平台记为阻塞调用，这里直接跳过
    public static @Nullable String version(@Nullable Project project) {
        if (com.intellij.openapi.application.ApplicationManager.getApplication().isDispatchThread()) {
            return null;
        }
        Path compiler = Toolchain.compilerPath(project);
        if (compiler == null) return null;
        try {
            GeneralCommandLine command = new GeneralCommandLine(compiler.toString(), "--version");
            command.setCharset(StandardCharsets.UTF_8);
            ProcessOutput output = new CapturingProcessHandler(command).runProcess(VERSION_TIMEOUT_MS);
            return formatVersion(output.getStdout());
        } catch (Exception e) {
            return null;
        }
    }

    // 把 --version 的多行输出合成一行（键值行之间用分隔点连接）
    public static @Nullable String formatVersion(@Nullable String stdout) {
        if (stdout == null) return null;
        String text = stdout.strip();
        if (text.isEmpty()) return null;
        String[] lines = text.split("\\R");
        StringBuilder out = new StringBuilder();
        for (String line : lines) {
            String trimmed = line.trim();
            if (trimmed.isEmpty()) continue;
            if (out.length() > 0) out.append(" · ");
            out.append(trimmed);
        }
        return out.length() == 0 ? null : out.toString();
    }

    /** 检查磁盘上的文件 */
    public static @NotNull Result checkFile(@Nullable Project project, @NotNull Path file, boolean warnings) throws Exception {
        return run(project, file, checkArgs(warnings), DEFAULT_TIMEOUT_MS);
    }

    private static @NotNull List<String> checkArgs(boolean warnings) {
        List<String> args = new ArrayList<>();
        args.add("--check");
        args.add("--diagnostics-json");
        if (warnings) args.add("--warnings");
        return args;
    }

    /** 任意子命令，args 里不含输入文件路径 */
    public static @NotNull Result run(@Nullable Project project,
                                      @NotNull Path inputFile,
                                      @NotNull List<String> args,
                                      int timeoutMs) throws Exception {
        return run(project, inputFile, args, timeoutMs, null);
    }

    // 任意子命令，args 里不含输入文件路径
    //
    // @param excludeFromStdlib 需要从 `--stdlib` 收录结果里排除的文件（编辑器快照场景传被替代的原文件），null 表示不排除
    public static @NotNull Result run(@Nullable Project project,
                                      @NotNull Path inputFile,
                                      @NotNull List<String> args,
                                      int timeoutMs,
                                      @Nullable Path excludeFromStdlib) throws Exception {
        return run(project, inputFile, args, timeoutMs, excludeFromStdlib, null);
    }

    // 同上，另加一个需要排除的文件（编辑器快照本身）
    public static @NotNull Result run(@Nullable Project project,
                                      @NotNull Path inputFile,
                                      @NotNull List<String> args,
                                      int timeoutMs,
                                      @Nullable Path excludeFromStdlib,
                                      @Nullable Path excludeExtra) throws Exception {
        Path compiler = Toolchain.compilerPath(project);
        if (compiler == null) {
            throw new MissingCompilerException("找不到 mortisec：设置 → 工具 → Mortise → 编译器路径");
        }
        List<String> command = new ArrayList<>();
        command.add(compiler.toString());
        command.addAll(args);
        command.add(inputFile.toString());
        Path stdlib = Toolchain.stdlibDir(project);
        if (stdlib != null && !args.contains("--stdlib") && !args.contains("--no-stdlib")) {
            command.add("--stdlib");
            command.add(stdlib.toString());
            if (excludeFromStdlib != null) {
                command.add("--stdlib-exclude");
                command.add(excludeFromStdlib.toString());
            }
            if (excludeExtra != null) {
                command.add("--stdlib-exclude");
                command.add(excludeExtra.toString());
            }
        }
        command.addAll(MortiseSettings.getInstance().extraArgs());

        // 诊断开关：`MORTISE_DEBUG_ARGS=1` 时把完整命令行追加到 `~/.mortise-idea-args.log`
        // 用于排查「编辑器里报了但手工复现不出来」的编译诊断，默认关闭
        if (System.getenv("MORTISE_DEBUG_ARGS") != null) {
            try {
                java.nio.file.Path log = Path.of(System.getProperty("user.home"), ".mortise-idea-args.log");
                String line = java.time.LocalTime.now() + " " + String.join(" ", command) + System.lineSeparator();
                Files.writeString(log, line,
                        java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (Exception ignored) {
                // 诊断日志写失败不影响编译
            }
        }
        GeneralCommandLine cmd = new GeneralCommandLine(command);
        cmd.setCharset(StandardCharsets.UTF_8);
        Path parent = inputFile.toAbsolutePath().getParent();
        if (parent != null) cmd.withWorkingDirectory(parent);

        long started = System.currentTimeMillis();
        CapturingProcessHandler handler = new CapturingProcessHandler(cmd);
        ProcessOutput output = handler.runProcess(timeoutMs);
        long elapsed = System.currentTimeMillis() - started;
        return new Result(output.getExitCode(), output.getStdout(), output.getStderr(), elapsed);
    }

    /** 把编辑器内容写到同目录快照，返回快照路径 */
    public static @NotNull Path writeSnapshot(@NotNull Path sourceFile, @NotNull String text) throws Exception {
        Path dir = sourceFile.toAbsolutePath().getParent();
        if (dir == null) throw new IllegalStateException("源文件没有上级目录：" + sourceFile);
        String name = sourceFile.getFileName().toString();
        String prefix = ".mortise-idea-" + name + "-";
        Path snapshot = Files.createTempFile(dir, prefix, ".mortise");
        Files.writeString(snapshot, text, StandardCharsets.UTF_8);
        return snapshot;
    }

    /** 超时判定：ProcessOutput 是否超时 */
    public static boolean timedOut(@NotNull ProcessOutput output) {
        return output.isTimeout();
    }

    /** 检查进度指示器是否已取消 */
    public static void checkCanceled(@Nullable ProgressIndicator indicator) {
        if (indicator != null && indicator.isCanceled()) {
            throw new com.intellij.openapi.progress.ProcessCanceledException();
        }
    }
}
