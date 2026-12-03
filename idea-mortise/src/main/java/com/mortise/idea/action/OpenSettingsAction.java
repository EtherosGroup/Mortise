/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.openapi.actionSystem.ActionUpdateThread;
import com.intellij.openapi.actionSystem.AnActionEvent;
import com.intellij.openapi.project.DumbAwareAction;
import com.mortise.idea.settings.MortiseConfigurable;
import org.jetbrains.annotations.NotNull;

// 打开 Mortise 设置页，状态栏菜单入口
public final class OpenSettingsAction extends DumbAwareAction {

    public OpenSettingsAction() {
        super("打开设置");
    }

    @Override
    public void actionPerformed(@NotNull AnActionEvent event) {
        MortiseConfigurable.openSettings(event.getProject());
    }

    @Override
    public @NotNull ActionUpdateThread getActionUpdateThread() {
        return ActionUpdateThread.BGT;
    }

    @Override
    public void update(@NotNull AnActionEvent event) {
        event.getPresentation().setEnabledAndVisible(true);
    }
}
