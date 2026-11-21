/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.openapi.application.ApplicationManager;
import com.mortise.idea.toolchain.CompilerRunner;
import org.jetbrains.annotations.NotNull;

import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * 编译器调用入口
 *
 * IDE 内走 CompilerRunner（自动探测标准库、追加设置里的额外参数）
 * 无应用实例的脚本环境走等价命令行，便于脱离 IDE 跑工具自检
 */
final class McpCompiler {

    private McpCompiler() {
    }

    static @NotNull CompilerRunner.Result run(@NotNull McpContext context,
                                              @NotNull Path inputFile,
                                              @NotNull List<String> flags,
                                              int timeoutMs) throws Exception {
        if (ApplicationManager.getApplication() != null) {
            try {
                return CompilerRunner.run(context.project(), inputFile, flags, timeoutMs);
            } catch (CompilerRunner.MissingCompilerException exception) {
                throw new McpToolError(exception.getMessage());
            }
        }
        return runWithoutApplication(context, inputFile, flags, timeoutMs);
    }

    /** 与 CompilerRunner 相同的命令行形状：flags + 输入文件 + 标准库 + 额外参数 */
    private static @NotNull CompilerRunner.Result runWithoutApplication(@NotNull McpContext context,
                                                                        @NotNull Path inputFile,
                                                                        @NotNull List<String> flags,
                                                                        int timeoutMs) throws Exception {
        Path compiler = context.compilerPath();
        if (compiler == null) {
            throw new McpToolError("未找到 mortisec：在设置里填编译器路径，或设置 MORTISE_COMPILER，或把 mortisec 放进 PATH");
        }
        List<String> command = new ArrayList<>();
        command.add(compiler.toString());
        command.addAll(flags);
        command.add(inputFile.toString());
        Path stdlib = context.stdlibDir();
        if (stdlib != null && !flags.contains("--stdlib") && !flags.contains("--no-stdlib")) {
            command.add("--stdlib");
            command.add(stdlib.toString());
        }
        command.addAll(context.extraArgs());
        McpProcessRunner.Result result = McpProcessRunner.run(command, inputFile.getParent(), null, timeoutMs);
        return new CompilerRunner.Result(result.exitCode(), result.stdout(), result.stderr(), result.durationMs());
    }
}
