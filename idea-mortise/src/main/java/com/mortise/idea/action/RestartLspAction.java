/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.openapi.actionSystem.ActionUpdateThread;
import com.intellij.openapi.actionSystem.AnActionEvent;
import com.intellij.openapi.project.DumbAwareAction;
import com.intellij.openapi.project.Project;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.settings.MortiseConfigurable;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.Toolchain;
import org.jetbrains.annotations.NotNull;

// 重启语言服务器：停掉再按当前设置重启；LSP 未启用或 Node 缺失时引导到设置
public final class RestartLspAction extends DumbAwareAction {

    public RestartLspAction() {
        super("重启语言服务器", "停止并重新启动 Mortise LSP 客户端", null);
    }

    @Override
    public void actionPerformed(@NotNull AnActionEvent event) {
        Project project = event.getProject();
        if (project == null) return;
        if (!MortiseSettings.getInstance().isLspEnabled()) {
            MortiseNotifications.warn(project, "Mortise LSP 未启用",
                    "设置 → 工具 → Mortise → 启用语言服务器（LSP）",
                    notification -> notification.addAction(MortiseNotifications.action("打开设置",
                            () -> MortiseConfigurable.openSettings(project))));
            return;
        }
        if (Toolchain.nodeExecutable() == null) {
            MortiseNotifications.error(project, "Language server 启动失败",
                    "未找到 Node：设置 → 工具 → Mortise → Node 路径",
                    notification -> notification.addAction(MortiseNotifications.action("打开设置",
                            () -> MortiseConfigurable.openSettings(project))));
            return;
        }
        int before = MortiseLspSupport.clientCount(project);
        MortiseLspSupport.restart(project);
        MortiseNotifications.info(project, "Mortise 语言服务器", before > 0
                ? "已重启 · 原有 " + before + " 个客户端"
                : "已启动 · 打开 Mortise 文件后生效");
    }

    @Override
    public @NotNull ActionUpdateThread getActionUpdateThread() {
        return ActionUpdateThread.BGT;
    }

    @Override
    public void update(@NotNull AnActionEvent event) {
        event.getPresentation().setEnabled(event.getProject() != null);
    }
}
