/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.openapi.project.Project;
import com.intellij.platform.lsp.api.LspClient;
import com.intellij.platform.lsp.api.LspClientManager;
import com.intellij.platform.lsp.api.LspServerState;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// LSP 客户端控制：重启 / 停止 / 启动与运行状态
// 旧 LspServerManager 已废弃，只走 com.intellij.platform.lsp.api.LspClientManager
public final class MortiseLspSupport {

    private MortiseLspSupport() {
    }

    public static @NotNull Class<MortiseLspProvider> providerClass() {
        return MortiseLspProvider.class;
    }

    // 本项目的客户端
    //
    // LspClientManager.getClients 会连带返回其它项目的客户端
    // 不过滤会让 A 项目 LSP 崩溃影响 B 项目的状态栏
    private static @NotNull java.util.List<LspClient> clientsOf(@NotNull Project project) {
        try {
            java.util.List<LspClient> result = new java.util.ArrayList<>();
            for (LspClient client : LspClientManager.getInstance(project).getClients(providerClass())) {
                if (client.getProject() == project) result.add(client);
            }
            return result;
        } catch (RuntimeException e) {
            return java.util.List.of();
        }
    }

    public static int clientCount(@Nullable Project project) {
        if (project == null || project.isDisposed()) return 0;
        return clientsOf(project).size();
    }

    /** 运行状态摘要，状态栏与输出面板共用 */
    public static @NotNull String stateSummary(@Nullable Project project) {
        if (project == null || project.isDisposed()) return "未启用";
        java.util.List<LspClient> clients = clientsOf(project);
        if (clients.isEmpty()) return "无客户端";
        int running = 0;
        int initializing = 0;
        int crashed = 0;
        for (LspClient client : clients) {
            LspServerState state = client.getState();
            if (state == LspServerState.Running) running++;
            else if (state == LspServerState.Initializing) initializing++;
            else if (state == LspServerState.ShutdownUnexpectedly) crashed++;
        }
        if (crashed > 0) return "已意外退出（" + crashed + "/" + clients.size() + "）";
        if (initializing > 0) return "启动中（" + initializing + "/" + clients.size() + "）";
        if (running == clients.size()) return "运行中（" + running + "）";
        return "已停止（" + clients.size() + "）";
    }

    /** 是否有正在运行的客户端：文档、补全等原生兜底据此判断是否让位 */
    public static boolean hasRunningClient(@Nullable Project project) {
        if (project == null || project.isDisposed()) return false;
        for (LspClient client : clientsOf(project)) {
            if (client.getState() == LspServerState.Running) return true;
        }
        return false;
    }

    /** 是否有客户端意外退出，状态栏据此切到警示态 */
    public static boolean hasCrashedClient(@Nullable Project project) {
        if (project == null || project.isDisposed()) return false;
        for (LspClient client : clientsOf(project)) {
            if (client.getState() == LspServerState.ShutdownUnexpectedly) return true;
        }
        return false;
    }

    /** 用户主动重启：清空崩溃自动重启计数 */
    public static void restart(@NotNull Project project) {
        MortiseLspRestartPolicy.reset(project);
        restartForRecovery(project);
    }

    /** 崩溃恢复重启：保留计数，避免崩溃循环无限重启 */
    static void restartForRecovery(@NotNull Project project) {
        LspClientManager.getInstance(project).stopAndRestartClientsIfNeeded(providerClass());
    }

    public static void stop(@NotNull Project project) {
        LspClientManager.getInstance(project).stopClients(providerClass());
    }

    public static void start(@NotNull Project project) {
        LspClientManager.getInstance(project).startClientsIfNeeded(providerClass());
    }
}
