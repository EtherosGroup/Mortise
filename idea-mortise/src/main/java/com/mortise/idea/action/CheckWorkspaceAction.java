/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.openapi.actionSystem.ActionUpdateThread;
import com.intellij.openapi.actionSystem.AnActionEvent;
import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.progress.ProgressIndicator;
import com.intellij.openapi.progress.ProgressManager;
import com.intellij.openapi.progress.Task;
import com.intellij.openapi.project.DumbAwareAction;
import com.intellij.openapi.project.Project;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.settings.MortiseConfigurable;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.CompilerRunner;
import com.mortise.idea.toolchain.Diagnostics;
import com.mortise.idea.toolchain.Toolchain;
import com.mortise.idea.toolchain.WorkspaceScan;
import com.mortise.idea.ui.MortiseCheckPresenter;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

// 检查工作区：枚举 .mortise/.mor（上限 50），逐个跑 checkFile 后合并通知
public final class CheckWorkspaceAction extends DumbAwareAction {

    public CheckWorkspaceAction() {
        super("检查工作区 Mortise 文件", "对工作区内所有 Mortise 源文件跑 mortisec --check", null);
    }

    @Override
    public void actionPerformed(@NotNull AnActionEvent event) {
        Project project = event.getProject();
        if (project == null) return;
        List<Path> roots = Toolchain.workspaceRoots(project);
        if (roots.isEmpty()) {
            MortiseNotifications.warn(project, "Mortise 工作区检查", "未找到工作区根目录");
            return;
        }
        boolean warnings = MortiseSettings.getInstance().isWarnings();

        ProgressManager.getInstance().run(new Task.Backgroundable(project, "检查 Mortise 工作区", true) {
            private WorkspaceScan.Result scan = new WorkspaceScan.Result(List.of(), false);
            private final List<String> summaries = new ArrayList<>();
            private int errors;
            private int warningsCount;
            private @Nullable Exception failure;

            @Override
            public void run(@NotNull ProgressIndicator indicator) {
                try {
                    scan = WorkspaceScan.scan(roots);
                    List<Path> files = scan.files();
                    indicator.setIndeterminate(false);
                    for (int index = 0; index < files.size(); index++) {
                        if (indicator.isCanceled()) return;
                        Path file = files.get(index);
                        indicator.setFraction((index + 1) / (double) Math.max(1, files.size()));
                        indicator.setText2(relativize(roots, file));
                        try {
                            CompilerRunner.Result result = CompilerRunner.checkFile(project, file, warnings);
                            Diagnostics.Parsed parsed = Diagnostics.parseStreams(result.stdout(), result.stderr());
                            if (parsed == null) {
                                if (!result.succeeded()) {
                                    errors++;
                                    summaries.add(relativize(roots, file) + " · 编译器失败 · "
                                            + firstLine(result.stderr(), result.stdout()));
                                }
                                continue;
                            }
                            long fileErrors = parsed.errorCount();
                            long fileWarnings = parsed.warningCount();
                            errors += (int) fileErrors;
                            warningsCount += (int) fileWarnings;
                            if (fileErrors > 0 || fileWarnings > 0) {
                                summaries.add(relativize(roots, file) + " · " + fileErrors + " 错误 · "
                                        + fileWarnings + " 警告");
                            }
                        } catch (CompilerRunner.MissingCompilerException error) {
                            failure = error;
                            return;
                        } catch (Exception error) {
                            failure = error;
                            return;
                        }
                    }
                } catch (Exception error) {
                    failure = error;
                }
            }

            @Override
            public void onFinished() {
                Application application = ApplicationManager.getApplication();
                application.invokeLater(() -> present(project, scan, errors, warningsCount, summaries, failure));
            }
        });
    }

    private static void present(@NotNull Project project,
                                @NotNull WorkspaceScan.Result scan,
                                int errors,
                                int warnings,
                                @NotNull List<String> summaries,
                                @Nullable Exception failure) {
        if (failure instanceof CompilerRunner.MissingCompilerException) {
            MortiseNotifications.error(project, "Mortise 工作区检查", failure.getMessage(),
                    notification -> notification.addAction(MortiseNotifications.action("打开设置",
                            () -> MortiseConfigurable.openSettings(project))));
            return;
        }
        if (failure != null) {
            MortiseNotifications.error(project, "Mortise 工作区检查", String.valueOf(failure.getMessage()));
            return;
        }
        MortiseCheckPresenter.presentWorkspace(project, scan.files().size(), scan.truncated(),
                errors, warnings, summaries, 0);
    }

    @Override
    public @NotNull ActionUpdateThread getActionUpdateThread() {
        return ActionUpdateThread.BGT;
    }

    @Override
    public void update(@NotNull AnActionEvent event) {
        event.getPresentation().setEnabled(event.getProject() != null);
    }

    private static @NotNull String relativize(@NotNull List<Path> roots, @NotNull Path file) {
        for (Path root : roots) {
            try {
                if (file.startsWith(root)) return root.relativize(file).toString();
            } catch (IllegalArgumentException ignored) {
                // 跨盘符时退化为文件名
            }
        }
        Path name = file.getFileName();
        return name == null ? file.toString() : name.toString();
    }

    private static @NotNull String firstLine(@Nullable String stderr, @Nullable String stdout) {
        for (String text : new String[]{stderr, stdout}) {
            if (text == null) continue;
            for (String line : text.split("\n")) {
                String trimmed = line.trim();
                if (!trimmed.isEmpty()) return trimmed;
            }
        }
        return "";
    }
}
