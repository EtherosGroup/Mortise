/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.execution.configurations.GeneralCommandLine;
import com.intellij.execution.process.CapturingProcessHandler;
import com.intellij.execution.process.ProcessOutput;
import com.intellij.openapi.actionSystem.ActionUpdateThread;
import com.intellij.openapi.actionSystem.AnActionEvent;
import com.intellij.openapi.actionSystem.CommonDataKeys;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.command.WriteCommandAction;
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
import com.mortise.idea.ui.MortiseLog;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.MortiseFiles;
import com.mortise.idea.toolchain.RuntimeInstaller;
import com.mortise.idea.toolchain.Toolchain;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * 用插件内置格式化器格式化当前文件
 *
 * LSP 关闭时 IDE 的「重新格式化代码」没有格式化模型可用；这条路给一个确定可用的入口，
 * 实现与 LSP 侧同一份格式化器（mortise-runtime/cli/format.mjs）
 */
public final class FormatFileAction extends DumbAwareAction {

    private static final int TIMEOUT_MS = 15_000;

    public FormatFileAction() {
        super("用 Mortise 格式化器格式化当前文件", "格式化结果与语言服务器一致", null);
    }

    @Override
    public void actionPerformed(@NotNull AnActionEvent event) {
        Project project = event.getProject();
        if (project == null) return;
        VirtualFile file = fileOf(event);
        if (file == null || !MortiseFiles.isMortiseFile(file)) {
            MortiseNotifications.warn(project, "Mortise 格式化", "当前文件不是 Mortise 源文件");
            return;
        }
        Path node = Toolchain.nodeExecutable();
        if (node == null) {
            MortiseNotifications.error(project, "Mortise 格式化", "找不到 Node：设置 → 工具 → Mortise → Node 路径");
            return;
        }
        Path formatter = RuntimeInstaller.formatEntry();
        if (!Files.isRegularFile(formatter)) {
            MortiseNotifications.error(project, "Mortise 格式化", "内置格式化器缺失：" + formatter);
            return;
        }

        ProgressManager.getInstance().run(new Task.Backgroundable(project, "格式化 Mortise 文件", false) {
            private String formatted;
            private String problem;

            @Override
            public void run(@NotNull ProgressIndicator indicator) {
                indicator.setIndeterminate(true);
                try {
                    formatted = runFormatter(node, formatter, file, indicator);
                } catch (Exception e) {
                    problem = e.getMessage() == null ? e.toString() : e.getMessage();
                }
            }

            @Override
            public void onFinished() {
                if (problem != null) {
                    com.mortise.idea.ui.MortiseLog.getInstance(project).error("格式化失败 · " + problem);
                    MortiseNotifications.error(project, "Mortise 格式化", problem);
                    return;
                }
                if (formatted == null) return;
                ApplicationManager.getApplication().invokeLater(() -> applyToDocument(project, file, formatted));
            }
        });
    }

    /** 把编辑器内容写成临时文件交给格式化器，未保存的改动也算进去 */
    private static @NotNull String runFormatter(@NotNull Path node,
                                                @NotNull Path formatter,
                                                @NotNull VirtualFile file,
                                                @NotNull ProgressIndicator indicator) throws IOException {
        String text = documentText(file);
        if (text == null) {
            text = new String(file.contentsToByteArray(), StandardCharsets.UTF_8);
        }
        Path temp = Files.createTempFile("mortise-format-", ".mortise");
        try {
            Files.writeString(temp, text, StandardCharsets.UTF_8);
            List<String> command = new ArrayList<>();
            command.add(node.toString());
            command.add(formatter.toString());
            command.add("--options");
            command.add(optionsJson());
            command.add(temp.toString());
            ProcessOutput output = runProcess(command);
            indicator.checkCanceled();
            if (output.getExitCode() != 0 || output.isTimeout()) {
                String detail = output.getStderr().isBlank() ? output.getStdout() : output.getStderr();
                throw new IOException("格式化失败：" + detail.strip());
            }
            return output.getStdout();
        } finally {
            try {
                Files.deleteIfExists(temp);
            } catch (IOException ignored) {
                // 临时文件残留不影响结果
            }
        }
    }

    private static @NotNull ProcessOutput runProcess(@NotNull List<String> command) throws IOException {
        GeneralCommandLine commandLine = new GeneralCommandLine(command);
        commandLine.setCharset(StandardCharsets.UTF_8);
        try {
            CapturingProcessHandler handler = new CapturingProcessHandler(commandLine);
            return handler.runProcess(TIMEOUT_MS);
        } catch (com.intellij.execution.ExecutionException e) {
            throw new IOException("无法启动格式化器：" + e.getMessage(), e);
        }
    }

    private static @NotNull String optionsJson() {
        MortiseSettings settings = MortiseSettings.getInstance();
        return String.format("{\"tabSize\":4,\"insertSpaces\":true,\"lineWidth\":%d,\"alignCaseValues\":%s}",
                settings.formatLineWidth(), settings.isAlignCaseValues());
    }

    private static void applyToDocument(@NotNull Project project,
                                        @NotNull VirtualFile file,
                                        @NotNull String formatted) {
        Document document = FileDocumentManager.getInstance().getDocument(file);
        if (document == null) return;
        if (document.getText().equals(formatted)) {
            MortiseLog.getInstance(project).info("格式化 · " + file.getName() + " · 已规范");
            MortiseNotifications.info(project, "Mortise 格式化", "已是规范格式");
            return;
        }
        WriteCommandAction.runWriteCommandAction(project, "Mortise 格式化", null, () -> {
            Editor editor = FileEditorManager.getInstance(project).getSelectedTextEditor();
            int caret = editor == null ? 0 : editor.getCaretModel().getOffset();
            document.setText(formatted);
            if (editor != null) {
                editor.getCaretModel().moveToOffset(Math.min(caret, document.getTextLength()));
            }
        });
        MortiseLog.getInstance(project).info("格式化 · " + file.getName() + " · 已写入");
    }

    private static @Nullable VirtualFile fileOf(@NotNull AnActionEvent event) {
        VirtualFile file = event.getData(CommonDataKeys.VIRTUAL_FILE);
        if (file != null) return file;
        Editor editor = event.getData(CommonDataKeys.EDITOR);
        return editor == null ? null : editor.getVirtualFile();
    }

    private static @Nullable String documentText(@NotNull VirtualFile file) {
        Document document = FileDocumentManager.getInstance().getDocument(file);
        return document == null ? null : document.getText();
    }

    @Override
    public @NotNull ActionUpdateThread getActionUpdateThread() {
        return ActionUpdateThread.BGT;
    }

    @Override
    public void update(@NotNull AnActionEvent event) {
        event.getPresentation().setEnabledAndVisible(
                event.getProject() != null && MortiseFiles.isMortiseFile(fileOf(event)));
    }
}
