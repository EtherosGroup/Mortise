/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.openapi.actionSystem.ActionUpdateThread;
import com.intellij.openapi.actionSystem.AnActionEvent;
import com.intellij.ide.plugins.PluginManager;
import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.extensions.PluginId;
import com.intellij.openapi.progress.ProgressIndicator;
import com.intellij.openapi.progress.ProgressManager;
import com.intellij.openapi.progress.Task;
import com.intellij.openapi.project.DumbAwareAction;
import com.intellij.openapi.project.Project;
import com.mortise.idea.ui.MortiseInfoDialog;
import com.mortise.idea.ui.MortiseToolchainReport;
import com.mortise.idea.toolchain.ToolchainStatus;
import com.mortise.idea.settings.MortiseConfigurable;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// 工具链信息：mortisec / 标准库 / Node / 运行时目录与开关状态
public final class ShowToolchainAction extends DumbAwareAction {

    private static final String BUILTIN_MCP_PLUGIN_ID = "com.intellij.mcpServer";

    public ShowToolchainAction() {
        super("显示工具链信息", "显示 mortisec、标准库、Node 与运行时的定位结果", null);
    }

    // 运行时解包与路径探测走后台任务，弹窗只呈现结果
    public static void showDialog(@Nullable Project project) {
        com.mortise.idea.ui.MortiseToolchainReport.writeToLog(project);
        if (project == null || project.isDisposed()) {
            present(project, ToolchainStatus.detect(null), ToolchainStatus.runtime(),
                    com.mortise.idea.toolchain.CompilerRunner.version(null));
            return;
        }
        ProgressManager.getInstance().run(new Task.Backgroundable(project, "探测 Mortise 工具链", false) {
            private ToolchainStatus.Snapshot snapshot;
            private ToolchainStatus.Runtime runtime;
            private String compilerVersion;

            @Override
            public void run(@NotNull ProgressIndicator indicator) {
                ToolchainStatus.invalidate();
                snapshot = ToolchainStatus.detect(project);
                runtime = ToolchainStatus.runtime();
                compilerVersion = com.mortise.idea.toolchain.CompilerRunner.version(project);
            }

            @Override
            public void onFinished() {
                Application application = ApplicationManager.getApplication();
                application.invokeLater(() -> present(project, snapshot, runtime, compilerVersion));
            }
        });
    }

    private static void present(@Nullable Project project,
                                @Nullable ToolchainStatus.Snapshot snapshot,
                                @Nullable ToolchainStatus.Runtime runtime,
                                @Nullable String compilerVersion) {
        if (snapshot == null || runtime == null) return;
        boolean builtinMcp = PluginManager.isPluginInstalled(PluginId.getId(BUILTIN_MCP_PLUGIN_ID));
        String text = MortiseToolchainReport.format(project, snapshot, runtime,
                MortiseConfigurable.pluginVersion(), compilerVersion, builtinMcp);
        MortiseInfoDialog.show(project, "Mortise 工具链", text);
    }

    @Override
    public void actionPerformed(@NotNull AnActionEvent event) {
        showDialog(event.getProject());
    }

    @Override
    public @NotNull ActionUpdateThread getActionUpdateThread() {
        return ActionUpdateThread.BGT;
    }
}
