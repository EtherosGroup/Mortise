/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.openapi.project.Project;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.toolchain.Location;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;

// 工具链信息文本，与 VS Code 输出通道里的定位结论同形
public final class MortiseToolchainReport {

    private MortiseToolchainReport() {
    }

    // 把当前工具链结论写进「Mortise」面板
    //
    // 后台线程取快照（会扫文件系统），写面板是线程安全的
    public static void writeToLog(@Nullable Project project) {
        if (project == null || project.isDisposed()) return;
        com.intellij.openapi.application.ApplicationManager.getApplication().executeOnPooledThread(() -> {
            ToolchainStatus.Snapshot snapshot = ToolchainStatus.detect(project);
            ToolchainStatus.Runtime runtime = ToolchainStatus.runtime();
            String compilerVersion = com.mortise.idea.toolchain.CompilerRunner.version(project);
            boolean builtinMcpInstalled = com.intellij.ide.plugins.PluginManager.isPluginInstalled(
                    com.intellij.openapi.extensions.PluginId.getId("com.intellij.mcpServer"));
            String report = format(project, snapshot, runtime, pluginVersionText(), compilerVersion,
                    builtinMcpInstalled);
            MortiseLog log = MortiseLog.getInstance(project);
            log.info("工具链探测");
            log.block("INFO", report);
        });
    }

    // 内置 MCP 服务器的开关与实际端口，未装插件时返回「不可用」
    private static @NotNull String builtinMcpStatus() {
        java.util.Map<String, Object> state = com.mortise.idea.mcp.McpBuiltinServer.describe();
        if (state == null || state.isEmpty()) return "不可用";
        Object available = state.get("available");
        if (!Boolean.TRUE.equals(available)) return "不可用";
        StringBuilder text = new StringBuilder(Boolean.TRUE.equals(state.get("enabled")) ? "已开启" : "未开启");
        Object port = state.get("port");
        if (port == null) port = state.get("configuredPort");
        if (port != null) text.append(" · 端口 ").append(port);
        Object running = state.get("running");
        text.append(Boolean.TRUE.equals(running) ? " · 运行中" : " · 未运行");
        return text.toString();
    }

    private static @Nullable String pluginVersionText() {
        var descriptor = com.intellij.ide.plugins.PluginManager.getPlugin(
                com.intellij.openapi.extensions.PluginId.getId(com.mortise.idea.MortisePlugin.PLUGIN_ID));
        return descriptor == null ? null : descriptor.getVersion();
    }

    public static @NotNull String format(@Nullable Project project,
                                         @NotNull ToolchainStatus.Snapshot snapshot,
                                         @NotNull ToolchainStatus.Runtime runtime,
                                         @Nullable String pluginVersion,
                                         @Nullable String compilerVersion,
                                         boolean builtinMcpInstalled) {
        StringBuilder text = new StringBuilder();
        text.append("插件版本 · ").append(pluginVersion == null ? "未知" : pluginVersion).append('\n');
        text.append("编译器 · ").append(location(snapshot.compiler())).append('\n');
        text.append("编译器版本 · ").append(compilerVersion == null ? "未知" : compilerVersion).append('\n');
        text.append("标准库 · ").append(location(snapshot.stdlib())).append('\n');
        text.append("Node · ").append(location(snapshot.node())).append('\n');
        text.append("运行时 · ").append(entryText(runtime.dir(), runtime.problem())).append('\n');
        text.append("LSP 入口 · ").append(pathText(runtime.lspServerEntry())).append('\n');
        text.append("MCP 入口 · ").append(pathText(runtime.mcpServerEntry())).append('\n');
        text.append("格式化入口 · ").append(pathText(runtime.formatEntry())).append('\n');
        text.append("LSP · ").append(snapshot.lspEnabled()
                ? MortiseLspSupport.stateSummary(project)
                : "未启用").append('\n');
        text.append("编译器诊断 · ").append(snapshot.compilerDiagnostics() ? "已启用" : "未启用").append('\n');
        text.append("warning · ").append(snapshot.warnings() ? "显示" : "隐藏").append('\n');
        text.append("MCP 内置集成 · ").append(builtinMcpInstalled ? "已安装" : "未安装").append('\n');
        if (builtinMcpInstalled) {
            text.append("MCP 内置状态 · ").append(builtinMcpStatus()).append('\n');
        }
        text.append("MCP 客户端配置 · ").append(runtime.mcpServerEntry() != null && snapshot.node() != null
                ? "可生成" : "不可生成");
        return text.toString();
    }

    private static @NotNull String location(@Nullable Location location) {
        if (location == null) return "未找到";
        return location.path() + "（" + location.source() + "）";
    }

    private static @NotNull String entryText(@Nullable Path dir, @Nullable String problem) {
        if (dir != null) return dir.toString();
        return problem == null ? "不可用" : "不可用：" + problem;
    }

    private static @NotNull String pathText(@Nullable Path path) {
        return path == null ? "不可用" : path.toString();
    }
}
