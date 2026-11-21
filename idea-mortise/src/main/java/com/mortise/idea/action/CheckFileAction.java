/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.openapi.actionSystem.ActionUpdateThread;
import com.intellij.openapi.actionSystem.AnActionEvent;
import com.intellij.openapi.actionSystem.CommonDataKeys;
import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.application.ReadAction;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.fileEditor.FileDocumentManager;
import com.intellij.openapi.fileEditor.FileEditorManager;
import com.intellij.openapi.progress.ProgressIndicator;
import com.intellij.openapi.progress.ProgressManager;
import com.intellij.openapi.progress.Task;
import com.intellij.openapi.project.DumbAwareAction;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.vfs.VirtualFile;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.settings.MortiseConfigurable;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.CompilerRunner;
import com.mortise.idea.toolchain.Diagnostics;
import com.mortise.idea.toolchain.MortiseFiles;
import com.mortise.idea.toolchain.Toolchain;
import com.mortise.idea.ui.MortiseCheckPresenter;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.nio.file.Paths;

// 检查当前文件：未保存内容写同目录快照后跑 mortisec --check --diagnostics-json
public final class CheckFileAction extends DumbAwareAction {

    public CheckFileAction() {
        super("用编译器检查当前文件", "对当前 Mortise 文件跑 mortisec --check", null);
    }

    @Override
    public void actionPerformed(@NotNull AnActionEvent event) {
        Project project = event.getProject();
        if (project == null) return;
        Editor editor = editorOf(event);
        VirtualFile file = fileOf(event, editor);
        if (!MortiseFiles.isMortiseFile(file)) {
            MortiseNotifications.warn(project, "Mortise 编译器检查", "当前编辑器不是 Mortise 文件");
            return;
        }
        Path path = Paths.get(file.getPath());
        String text = documentText(file);
        boolean warnings = MortiseSettings.getInstance().isWarnings();

        ProgressManager.getInstance().run(new Task.Backgroundable(project, "检查 Mortise 文件", true) {
            private @Nullable CompilerRunner.Result result;
            private @Nullable Diagnostics.Parsed parsed;
            private @Nullable Exception failure;

            @Override
            public void run(@NotNull ProgressIndicator indicator) {
                try {
                    result = text != null
                            ? CompilerRunner.checkText(project, path, text, warnings)
                            : CompilerRunner.checkFile(project, path, warnings);
                    parsed = Diagnostics.parseStreams(result.stdout(), result.stderr());
                } catch (Exception error) {
                    failure = error;
                }
            }

            @Override
            public void onFinished() {
                Application application = ApplicationManager.getApplication();
                application.invokeLater(() -> present(project, editor, file, path, result, parsed, failure));
            }
        });
    }

    private static void present(@NotNull Project project,
                                @Nullable Editor editor,
                                @NotNull VirtualFile file,
                                @NotNull Path path,
                                @Nullable CompilerRunner.Result result,
                                @Nullable Diagnostics.Parsed parsed,
                                @Nullable Exception failure) {
        if (failure instanceof CompilerRunner.MissingCompilerException) {
            MortiseNotifications.error(project, "Mortise 编译器检查", failure.getMessage(),
                    notification -> notification.addAction(MortiseNotifications.action("打开设置",
                            () -> MortiseConfigurable.openSettings(project))));
            return;
        }
        if (failure != null) {
            MortiseNotifications.error(project, "Mortise 编译器检查", String.valueOf(failure.getMessage()));
            return;
        }
        if (parsed == null) {
            String raw = result == null ? "" : firstNonBlankLine(result.stderr(), result.stdout());
            MortiseNotifications.warn(project, "Mortise 编译器检查",
                    raw.isEmpty() ? "编译器没有返回诊断 JSON" : raw);
            return;
        }
        MortiseCheckPresenter.presentFile(project, editor, path.getFileName().toString(), parsed,
                result == null ? 0 : result.durationMs());
    }

    @Override
    public @NotNull ActionUpdateThread getActionUpdateThread() {
        return ActionUpdateThread.BGT;
    }

    @Override
    public void update(@NotNull AnActionEvent event) {
        Project project = event.getProject();
        VirtualFile file = event.getData(CommonDataKeys.VIRTUAL_FILE);
        event.getPresentation().setEnabled(project != null && MortiseFiles.isMortiseFile(file));
    }

    private static @Nullable Editor editorOf(@NotNull AnActionEvent event) {
        Editor editor = event.getData(CommonDataKeys.EDITOR);
        if (editor != null) return editor;
        Project project = event.getProject();
        return project == null ? null : FileEditorManager.getInstance(project).getSelectedTextEditor();
    }

    private static @Nullable VirtualFile fileOf(@NotNull AnActionEvent event, @Nullable Editor editor) {
        VirtualFile file = event.getData(CommonDataKeys.VIRTUAL_FILE);
        if (file != null) return file;
        return editor == null ? null : editor.getVirtualFile();
    }

    // 未保存内容取文档文本；没有文档时返回 null，退化为检查磁盘文件
    private static @Nullable String documentText(@NotNull VirtualFile file) {
        Document document = FileDocumentManager.getInstance().getDocument(file);
        if (document == null) return null;
        return ReadAction.compute(document::getText);
    }

    private static @NotNull String firstNonBlankLine(@Nullable String stderr, @Nullable String stdout) {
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
