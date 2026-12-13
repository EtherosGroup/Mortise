/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.platform.lsp.api.LspServerListener;
import com.intellij.util.concurrency.AppExecutorUtil;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.ui.MortiseLog;
import org.eclipse.lsp4j.InitializeResult;
import org.jetbrains.annotations.NotNull;

import java.util.concurrent.TimeUnit;

// 语言服务器生命周期日志与失败提示
//
// 服务器意外退出时状态栏切警示，诊断与跳转短暂不可用
// 启动与退出写进「Mortise」面板，意外退出按退避自动重启并弹带手动入口的通知
final class MortiseLspListener implements LspServerListener {

    private final com.intellij.openapi.project.Project project;

    MortiseLspListener(@NotNull com.intellij.openapi.project.Project project) {
        this.project = project;
    }

    @Override
    public void serverInitialized(InitializeResult result) {
        MortiseLspRestartPolicy.onInitialized(project, System.currentTimeMillis());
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
        if (!unexpectedly) {
            log().info("LSP 已停止");
            return;
        }
        long delay = MortiseLspRestartPolicy.onUnexpectedStop(project, System.currentTimeMillis());
        if (delay < 0) {
            log().error("LSP 意外退出 · 自动重启已达上限");
            MortiseNotifications.error(project, "Mortise 语言服务器已退出",
                    "诊断、跳转与补全不可用；自动重启已达上限",
                    notification -> notification.addAction(MortiseNotifications.action("重启语言服务器",
                            () -> MortiseLspSupport.restart(project))));
            return;
        }
        String delayText = delay < 1000 ? delay + " 毫秒" : (delay / 1000) + " 秒";
        log().error("LSP 意外退出 · " + delayText + "后自动重启");
        try {
            AppExecutorUtil.getAppScheduledExecutorService().schedule(() -> {
                if (project.isDisposed()) return;
                if (MortiseLspSupport.clientCount(project) == 0) return;
                MortiseLspSupport.restartForRecovery(project);
            }, delay, TimeUnit.MILLISECONDS);
        } catch (RuntimeException e) {
            /* 应用关闭中，调度器已停止 */
            log().error("LSP 自动重启调度失败 · " + e.getMessage());
        }
        MortiseNotifications.error(project, "Mortise 语言服务器已退出",
                "诊断、跳转与补全不可用；将在 " + delayText + "后自动重启",
                notification -> notification.addAction(MortiseNotifications.action("立即重启",
                        () -> MortiseLspSupport.restart(project))));
    }

    private @NotNull MortiseLog log() {
        return MortiseLog.getInstance(project);
    }
}
