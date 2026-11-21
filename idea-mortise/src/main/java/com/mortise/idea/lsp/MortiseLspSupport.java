/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.openapi.project.Project;
import com.intellij.platform.lsp.api.LspClientManager;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// LSP 客户端控制：重启 / 停止 / 启动与运行状态
// 旧 LspServerManager 已废弃，这里只走 com.intellij.platform.lsp.api.LspClientManager
public final class MortiseLspSupport {

    private MortiseLspSupport() {
    }

    public static @NotNull Class<MortiseLspProvider> providerClass() {
        return MortiseLspProvider.class;
    }

    public static int clientCount(@Nullable Project project) {
        if (project == null || project.isDisposed()) return 0;
        try {
            return LspClientManager.getInstance(project).getClients(providerClass()).size();
        } catch (RuntimeException e) {
            return 0;
        }
    }

    public static void restart(@NotNull Project project) {
        LspClientManager.getInstance(project).stopAndRestartClientsIfNeeded(providerClass());
    }

    public static void stop(@NotNull Project project) {
        LspClientManager.getInstance(project).stopClients(providerClass());
    }

    public static void start(@NotNull Project project) {
        LspClientManager.getInstance(project).startClientsIfNeeded(providerClass());
    }
}
