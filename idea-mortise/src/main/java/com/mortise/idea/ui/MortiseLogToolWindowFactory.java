/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.openapi.actionSystem.ActionManager;
import com.intellij.openapi.actionSystem.ActionPlaces;
import com.intellij.openapi.actionSystem.AnAction;
import com.intellij.openapi.actionSystem.DefaultActionGroup;
import com.intellij.openapi.ide.CopyPasteManager;
import com.intellij.openapi.project.DumbAware;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.wm.ToolWindow;
import com.intellij.openapi.wm.ToolWindowFactory;
import com.intellij.ui.components.JBScrollPane;
import com.intellij.ui.components.JBTextArea;
import com.intellij.ui.content.Content;
import com.intellij.ui.content.ContentFactory;
import com.intellij.util.ui.JBUI;
import org.jetbrains.annotations.NotNull;

import javax.swing.JPanel;
import java.awt.BorderLayout;
import java.awt.datatransfer.StringSelection;

/**
 * 「Mortise」工具窗口：工具链探测结果、LSP 与 MCP 状态、动作执行记录
 *
 * 只读文本 + 复制/清空两个按钮；面板关闭后缓冲保留，重开继续追加
 */
public final class MortiseLogToolWindowFactory implements ToolWindowFactory, DumbAware {

    @Override
    public void createToolWindowContent(@NotNull Project project, @NotNull ToolWindow toolWindow) {
        MortiseLog log = MortiseLog.getInstance(project);
        JBTextArea textArea = new JBTextArea();
        textArea.setEditable(false);
        textArea.setLineWrap(false);
        textArea.setFont(JBUI.Fonts.create(java.awt.Font.MONOSPACED, 12));
        for (String line : log.snapshot()) {
            textArea.append(line + "\n");
        }
        log.addListener(line -> com.intellij.openapi.application.ApplicationManager.getApplication()
                .invokeLater(() -> {
                    textArea.append(line + "\n");
                    textArea.setCaretPosition(textArea.getDocument().getLength());
                }));

        JPanel panel = new JPanel(new BorderLayout());
        panel.add(new JBScrollPane(textArea), BorderLayout.CENTER);

        DefaultActionGroup toolbar = new DefaultActionGroup();
        toolbar.add(new CopyAction(textArea));
        toolbar.add(new ClearAction(log, textArea));
        toolbar.addSeparator();
        toolbar.add(new RefreshAction(project));
        panel.add(ActionManager.getInstance().createActionToolbar(
                ActionPlaces.TOOLWINDOW_CONTENT, toolbar, true).getComponent(), BorderLayout.NORTH);

        Content content = ContentFactory.getInstance().createContent(panel, "Mortise", false);
        content.setDisposer(() -> log.removeListener(line -> {
        }));
        toolWindow.getContentManager().addContent(content);
    }

    /** 复制全部输出 */
    private static final class CopyAction extends AnAction {
        private final JBTextArea textArea;

        CopyAction(@NotNull JBTextArea textArea) {
            super("复制全部");
            this.textArea = textArea;
        }

        @Override
        public void actionPerformed(@NotNull com.intellij.openapi.actionSystem.AnActionEvent event) {
            CopyPasteManager.getInstance().setContents(new StringSelection(textArea.getText()));
        }

        @Override
        public @NotNull com.intellij.openapi.actionSystem.ActionUpdateThread getActionUpdateThread() {
            return com.intellij.openapi.actionSystem.ActionUpdateThread.BGT;
        }
    }

    /** 清空缓冲与面板 */
    private static final class ClearAction extends AnAction {
        private final MortiseLog log;
        private final JBTextArea textArea;

        ClearAction(@NotNull MortiseLog log, @NotNull JBTextArea textArea) {
            super("清空");
            this.log = log;
            this.textArea = textArea;
        }

        @Override
        public void actionPerformed(@NotNull com.intellij.openapi.actionSystem.AnActionEvent event) {
            log.clear();
            textArea.setText("");
        }

        @Override
        public @NotNull com.intellij.openapi.actionSystem.ActionUpdateThread getActionUpdateThread() {
            return com.intellij.openapi.actionSystem.ActionUpdateThread.BGT;
        }
    }

    /** 重新探测工具链并把结果写进面板 */
    private static final class RefreshAction extends AnAction {
        private final Project project;

        RefreshAction(@NotNull Project project) {
            super("重新探测工具链");
            this.project = project;
        }

        @Override
        public void actionPerformed(@NotNull com.intellij.openapi.actionSystem.AnActionEvent event) {
            MortiseToolchainReport.writeToLog(project);
        }

        @Override
        public @NotNull com.intellij.openapi.actionSystem.ActionUpdateThread getActionUpdateThread() {
            return com.intellij.openapi.actionSystem.ActionUpdateThread.BGT;
        }
    }
}
