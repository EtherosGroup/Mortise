/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.openapi.project.Project;
import com.mortise.idea.toolchain.McpConfigJson;
import com.mortise.idea.toolchain.RuntimeInstaller;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * 随插件分发的 Node MCP 服务器：启动参数、外部客户端配置、进程管理
 *
 * 传输为 stdio JSON-RPC，由 MCP 客户端拉起；本类的配置生成与启动共用同一条命令行
 * 内置 MCP 服务器的端口与开关见 McpBuiltinServer
 */
public final class McpNodeServerLauncher {

    /** 配置里的服务器名 */
    public static final String SERVER_NAME = "mortise";

    private static final Map<String, Process> RUNNING = new ConcurrentHashMap<>();
    private static final Object LOCK = new Object();
    private static volatile Thread shutdownHook;

    private McpNodeServerLauncher() {
    }

    /** 运行时是否就绪：Node 与 MCP 服务器入口都存在 */
    public static boolean isAvailable(@Nullable Project project) {
        return McpContext.nodeExecutableOrNull() != null && entryOrNull() != null;
    }

    /** MCP 服务器入口；运行时未解包时返回 null */
    public static @Nullable Path serverEntry() {
        return entryOrNull();
    }

    /** 启动命令：node + 入口 + --root（可重复）+ --compiler */
    public static @NotNull List<String> command(@Nullable Project project) {
        List<String> command = new ArrayList<>();
        Path node = McpContext.nodeExecutableOrNull();
        command.add(node == null ? "node" : node.toString());
        Path entry = entryOrNull();
        if (entry == null) {
            throw new IllegalStateException("插件运行时缺少 src/mcp/server.mjs");
        }
        command.add(entry.toString());
        for (Path root : roots(project)) {
            command.add("--root");
            command.add(root.toString());
        }
        Path compiler = McpContext.compilerPathOrNull(project);
        if (compiler != null) {
            command.add("--compiler");
            command.add(compiler.toString());
        }
        return command;
    }

    /** Claude Desktop / Cursor 配置 JSON：与 toolchain/McpConfigJson 同一形状 */
    public static @NotNull String clientConfigJson(@Nullable Project project) {
        Path node = McpContext.nodeExecutableOrNull();
        Path entry = entryOrNull();
        if (entry == null) {
            throw new IllegalStateException("插件运行时缺少 src/mcp/server.mjs");
        }
        Path compiler = McpContext.compilerPathOrNull(project);
        return McpConfigJson.build(
                node == null ? "node" : node.toString(),
                entry.toString(),
                primaryRoot(project) == null ? null : primaryRoot(project).toString(),
                compiler == null ? null : compiler.toString());
    }

    /** 拉起服务器；stdio 由调用方接管 */
    public static @NotNull Process start(@Nullable Project project) throws IOException {
        List<String> command = command(project);
        ProcessBuilder builder = new ProcessBuilder(command);
        Path directory = primaryRoot(project);
        if (directory != null) builder.directory(directory.toFile());
        builder.redirectError(ProcessBuilder.Redirect.INHERIT);
        Process process = builder.start();
        synchronized (LOCK) {
            Process previous = RUNNING.put(key(project), process);
            if (previous != null && previous.isAlive()) previous.destroy();
            installShutdownHook();
        }
        return process;
    }

    public static boolean isRunning(@Nullable Project project) {
        Process process = RUNNING.get(key(project));
        return process != null && process.isAlive();
    }

    public static void stop(@Nullable Project project) {
        Process process;
        synchronized (LOCK) {
            process = RUNNING.remove(key(project));
        }
        if (process != null && process.isAlive()) process.destroy();
    }

    /** 运行时探测：node 入口 --version */
    public static @NotNull String probeJson(@Nullable Project project) {
        Path node = McpContext.nodeExecutableOrNull();
        Path entry = entryOrNull();
        Map<String, Object> value = McpJson.object();
        value.put("available", node != null && entry != null);
        value.put("node", node == null ? "" : node.toString());
        value.put("entry", entry == null ? "" : entry.toString());
        if (node == null || entry == null) return McpJson.stringify(value);
        try {
            McpProcessRunner.Result result = McpProcessRunner.run(
                    List.of(node.toString(), entry.toString(), "--version"), primaryRoot(project), null, 5_000);
            value.put("ok", result.succeeded());
            value.put("output", MortiseMcpTools.firstNonBlank(result.stdout(), result.stderr()));
        } catch (Exception exception) {
            value.put("ok", false);
            value.put("error", MortiseMcpTools.describe(exception));
        }
        return McpJson.stringify(value);
    }

    // ---------- 内部 ----------

    /** MCP 服务器入口：插件运行时目录；无应用实例时按 MORTISE_RUNTIME_DIR 定位 */
    private static @Nullable Path entryOrNull() {
        try {
            Path entry = RuntimeInstaller.mcpServerEntry();
            if (Files.isRegularFile(entry)) return entry;
        } catch (Throwable ignored) {
            // 无应用实例时路径管理器不可用
        }
        String env = System.getenv("MORTISE_RUNTIME_DIR");
        if (env != null && !env.isBlank()) {
            Path entry = Path.of(env.trim()).resolve("src").resolve("mcp").resolve("server.mjs");
            if (Files.isRegularFile(entry)) return entry;
        }
        return null;
    }

    private static @NotNull List<Path> roots(@Nullable Project project) {
        return new ArrayList<>(McpContext.workspaceRootsOf(project));
    }

    private static @Nullable Path primaryRoot(@Nullable Project project) {
        List<Path> roots = roots(project);
        return roots.isEmpty() ? null : roots.get(0);
    }

    private static @NotNull String key(@Nullable Project project) {
        if (project != null && !project.isDisposed() && project.getBasePath() != null) {
            return project.getBasePath();
        }
        return "default";
    }

    private static void installShutdownHook() {
        if (shutdownHook != null) return;
        Thread hook = new Thread(() -> {
            for (Process process : RUNNING.values()) {
                if (process.isAlive()) process.destroy();
            }
        }, "mortise-mcp-shutdown");
        shutdownHook = hook;
        try {
            Runtime.getRuntime().addShutdownHook(hook);
        } catch (IllegalStateException ignored) {
            // 关闭中注册钩子失败：进程随 IDE 退出
        }
    }
}
