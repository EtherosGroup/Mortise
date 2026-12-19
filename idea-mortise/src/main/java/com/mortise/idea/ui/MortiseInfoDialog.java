/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.openapi.project.Project;
import com.intellij.openapi.ui.DialogWrapper;
import com.intellij.ui.components.JBScrollPane;
import com.intellij.ui.components.JBTextArea;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.Action;
import javax.swing.JComponent;
import java.awt.Dimension;
import java.awt.Font;

// 只读文本弹窗：工具链信息与检查详情共用
public final class MortiseInfoDialog extends DialogWrapper {

    private final String content;

    private MortiseInfoDialog(@Nullable Project project, @NotNull String title, @NotNull String content) {
        super(project, false);
        this.content = content;
        setTitle(title);
        init();
    }

    public static void show(@Nullable Project project, @NotNull String title, @NotNull String content) {
        new MortiseInfoDialog(project, title, content).show();
    }

    @Override
    protected @NotNull JComponent createCenterPanel() {
        JBTextArea area = new JBTextArea(content);
        area.setEditable(false);
        area.setLineWrap(false);
        area.setFont(new Font(Font.MONOSPACED, Font.PLAIN, area.getFont().getSize()));
        JBScrollPane scroll = new JBScrollPane(area);
        scroll.setPreferredSize(new Dimension(760, 400));
        return scroll;
    }

    @Override
    protected Action @NotNull [] createActions() {
        return new Action[]{getOKAction()};
    }
}
