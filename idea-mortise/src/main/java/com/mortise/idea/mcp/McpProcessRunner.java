/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.List;
import java.util.concurrent.TimeUnit;

/**
 * 子进程调用：argv 直传、UTF-8、可选 stdin、超时强制结束
 *
 * 不依赖平台进程基础设施：工具调用在后台协程里同步等待，超时直接 destroyForcibly
 * 与 CompilerRunner 的差异：本类不追加 --stdlib，供只做词法/语法解析的子命令使用
 */
final class McpProcessRunner {

    private McpProcessRunner() {
    }

    static @NotNull Result run(@NotNull List<String> command,
                               @Nullable Path workDir,
                               @Nullable String stdin,
                               int timeoutMs) throws Exception {
        ProcessBuilder builder = new ProcessBuilder(command);
        if (workDir != null) builder.directory(workDir.toFile());
        long started = System.currentTimeMillis();
        Process process = builder.start();
        StreamReader stdout = new StreamReader(process.getInputStream(), "mortise-mcp-stdout");
        StreamReader stderr = new StreamReader(process.getErrorStream(), "mortise-mcp-stderr");
        stdout.start();
        stderr.start();
        writeStdin(process, stdin);
        boolean finished = process.waitFor(Math.max(1, timeoutMs), TimeUnit.MILLISECONDS);
        if (!finished) process.destroyForcibly();
        if (!process.waitFor(2, TimeUnit.SECONDS)) process.destroyForcibly();
        stdout.finish();
        stderr.finish();
        int exitCode = finished ? process.exitValue() : -1;
        return new Result(exitCode, stdout.text(), stderr.text(), !finished, System.currentTimeMillis() - started);
    }

    /** stdin 写入放到独立线程：程序不读 stdin 时 EPIPE 不影响退出码 */
    private static void writeStdin(@NotNull Process process, @Nullable String stdin) {
        byte[] bytes = stdin == null ? new byte[0] : stdin.getBytes(StandardCharsets.UTF_8);
        Thread writer = new Thread(() -> {
            try (OutputStream stream = process.getOutputStream()) {
                stream.write(bytes);
                stream.flush();
            } catch (Exception ignored) {
                // 程序提前退出
            }
        }, "mortise-mcp-stdin");
        writer.setDaemon(true);
        writer.start();
    }

    /** 输出收集：读线程与进程并行，避免管道缓冲互等 */
    private static final class StreamReader extends Thread {

        private final InputStream stream;
        private final StringBuilder text = new StringBuilder();
        private final Object lock = new Object();

        StreamReader(@NotNull InputStream stream, @NotNull String name) {
            super(name);
            this.stream = stream;
            setDaemon(true);
        }

        @Override
        public void run() {
            byte[] buffer = new byte[8192];
            try (InputStream input = stream) {
                int read;
                while ((read = input.read(buffer)) >= 0) {
                    synchronized (lock) {
                        text.append(new String(buffer, 0, read, StandardCharsets.UTF_8));
                    }
                }
            } catch (Exception ignored) {
                // 进程被强杀时读取中断
            }
        }

        void finish() {
            try {
                join(500);
            } catch (InterruptedException exception) {
                Thread.currentThread().interrupt();
            }
        }

        @NotNull String text() {
            synchronized (lock) {
                return text.toString();
            }
        }
    }

    /** 调用结果 */
    record Result(int exitCode, @NotNull String stdout, @NotNull String stderr,
                  boolean timedOut, long durationMs) {
        boolean succeeded() {
            return exitCode == 0 && !timedOut;
        }
    }
}
