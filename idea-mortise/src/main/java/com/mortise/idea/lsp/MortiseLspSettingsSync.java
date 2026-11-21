/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.openapi.diagnostic.Logger;
import com.intellij.openapi.project.Project;
import com.intellij.platform.lsp.api.LspClient;
import com.intellij.platform.lsp.api.LspClientManager;
import com.mortise.idea.settings.MortiseSettings;
import org.eclipse.lsp4j.DidChangeConfigurationParams;
import org.jetbrains.annotations.NotNull;

import java.util.List;
import java.util.Map;

/**
 * 设置变更下发到运行中的语言服务器
 *
 * 服务端 applyConfiguration 两种形状都吃；这里发扁平的 mortise.* 段，
 * 与 VS Code 侧 workspace/didChangeConfiguration 的内容一致
 */
public final class MortiseLspSettingsSync {

    private static final Logger LOG = Logger.getInstance(MortiseLspSettingsSync.class);

    private MortiseLspSettingsSync() {
    }

    /** 把当前设置推给所有 Mortise LSP 客户端；没有运行中的客户端时静默返回 */
    public static void push(@NotNull Project project) {
        if (project.isDisposed()) return;
        List<LspClient> clients;
        try {
            clients = List.copyOf(LspClientManager.getInstance(project)
                    .getClients(MortiseLspProvider.class));
        } catch (Exception e) {
            LOG.debug("取 LSP 客户端失败", e);
            return;
        }
        if (clients.isEmpty()) return;
        Map<String, Object> settings = MortiseLspSettings.fromSettings(project);
        DidChangeConfigurationParams params = new DidChangeConfigurationParams(settings);
        for (LspClient client : clients) {
            try {
                client.sendNotification(server -> {
                    server.getWorkspaceService().didChangeConfiguration(params);
                    return kotlin.Unit.INSTANCE;
                });
            } catch (Exception e) {
                LOG.debug("下发 LSP 设置失败", e);
            }
        }
    }
}
