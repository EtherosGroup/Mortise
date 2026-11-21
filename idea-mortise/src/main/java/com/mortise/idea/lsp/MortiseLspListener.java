/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.platform.lsp.api.LspServerListener;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.settings.MortiseConfigurable;
import com.mortise.idea.ui.MortiseLog;
import org.eclipse.lsp4j.InitializeResult;
import org.jetbrains.annotations.NotNull;

/**
 * 语言服务器生命周期日志与失败提示
 *
 * 服务器意外退出时用户此前没有任何信号：状态栏照旧、诊断静默消失
 * 这里把启动/退出写进「Mortise」面板，意外退出再弹一条带重启入口的通知
 */
final class MortiseLspListener implements LspServerListener {

    private final com.intellij.openapi.project.Project project;

    MortiseLspListener(@NotNull com.intellij.openapi.project.Project project) {
        this.project = project;
    }

    @Override
    public void serverInitialized(InitializeResult result) {
        String name = "mortise-lsp";
        String version = "";
        if (result != null && result.getServerInfo() != null) {
            if (result.getServerInfo().getName() != null) name = result.getServerInfo().getName();
            if (result.getServerInfo().getVersion() != null) version = result.getServerInfo().getVersion();
        }
        String text = "LSP 已启动 · " + name + (version.isEmpty() ? "" : " " + version);
        log().info(text);
    }

    @Override
    public void serverStopped(boolean unexpectedly) {
        if (unexpectedly) {
            log().error("LSP 意外退出 · 诊断与跳转已不可用");
            MortiseNotifications.error(project, "Mortise 语言服务器已退出",
                    "诊断、跳转与补全会失效；点「重启语言服务器」恢复",
                    notification -> notification.addAction(MortiseNotifications.action("重启语言服务器",
                            () -> MortiseLspSupport.restart(project))));
        } else {
            log().info("LSP 已停止");
        }
    }

    private @NotNull MortiseLog log() {
        return MortiseLog.getInstance(project);
    }
}
