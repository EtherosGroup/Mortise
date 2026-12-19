/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.format;

import com.intellij.execution.ExecutionException;
import com.intellij.execution.configurations.GeneralCommandLine;
import com.intellij.execution.process.CapturingProcessHandler;
import com.intellij.execution.process.ProcessOutput;
import com.mortise.idea.toolchain.RuntimeInstaller;
import com.mortise.idea.toolchain.Toolchain;
import org.jetbrains.annotations.NotNull;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

// 内置格式化器的 Java 入口
//
// 与 LSP 侧同一份 format.js；异步格式化服务与显式动作共用
// 进程在调用方线程运行，调用方负责放到后台线程
public final class MortiseFormatter {

    private static final int TIMEOUT_MS = 15_000;

    public record Options(int lineWidth, boolean alignCaseValues) {
    }

    private MortiseFormatter() {
    }

    public static @NotNull String format(@NotNull String text, @NotNull Options options) throws IOException {
        Path node = Toolchain.nodeExecutable();
        if (node == null) throw new IOException("未找到 Node（设置 → 工具 → Mortise → Node 路径）");
        Path formatter = RuntimeInstaller.formatEntry();
        if (!Files.isRegularFile(formatter)) throw new IOException("内置格式化器缺失：" + formatter);
        Path temp = Files.createTempFile("mortise-format-", ".mortise");
        try {
            Files.writeString(temp, text, StandardCharsets.UTF_8);
            List<String> command = new ArrayList<>();
            command.add(node.toString());
            command.add(formatter.toString());
            command.add("--options");
            command.add(optionsJson(options));
            command.add(temp.toString());
            ProcessOutput output = runProcess(command);
            if (output.getExitCode() != 0 || output.isTimeout()) {
                String detail = output.getStderr().isBlank() ? output.getStdout() : output.getStderr();
                throw new IOException("格式化失败：" + detail.strip());
            }
            return output.getStdout();
        } finally {
            try {
                Files.deleteIfExists(temp);
            } catch (IOException ignored) {
                // 临时文件残留不影响结果
            }
        }
    }

    private static @NotNull ProcessOutput runProcess(@NotNull List<String> command) throws IOException {
        GeneralCommandLine commandLine = new GeneralCommandLine(command);
        commandLine.setCharset(StandardCharsets.UTF_8);
        try {
            return new CapturingProcessHandler(commandLine).runProcess(TIMEOUT_MS);
        } catch (ExecutionException e) {
            throw new IOException("无法启动格式化器：" + e.getMessage(), e);
        }
    }

    static @NotNull String optionsJson(@NotNull Options options) {
        return String.format("{\"tabSize\":4,\"insertSpaces\":true,\"lineWidth\":%d,\"alignCaseValues\":%s}",
                options.lineWidth(), options.alignCaseValues());
    }
}
