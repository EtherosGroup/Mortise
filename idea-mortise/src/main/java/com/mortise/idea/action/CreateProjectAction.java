/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.openapi.actionSystem.ActionUpdateThread;
import com.intellij.openapi.actionSystem.AnActionEvent;
import com.intellij.openapi.fileChooser.FileChooser;
import com.intellij.openapi.fileChooser.FileChooserDescriptor;
import com.intellij.openapi.fileChooser.FileChooserDescriptorFactory;
import com.intellij.openapi.project.DumbAwareAction;
import com.intellij.openapi.vfs.VirtualFile;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.project.MortiseProjectCreator;
import org.jetbrains.annotations.NotNull;

import java.io.IOException;
import java.nio.file.Path;

// 新建 Mortise 项目脚手架：选目录 → src/main.mortise
//
// 不做平台级 New Project 向导；创建后用 File → Open 打开目录
public final class CreateProjectAction extends DumbAwareAction {

    public CreateProjectAction() {
        super("新建 Mortise 项目…", "选择目录并生成 src/main.mortise 骨架", null);
    }

    @Override
    public void actionPerformed(@NotNull AnActionEvent event) {
        FileChooserDescriptor descriptor = FileChooserDescriptorFactory.createSingleFolderDescriptor();
        descriptor.setTitle("选择 Mortise 项目目录");
        VirtualFile directory = FileChooser.chooseFile(descriptor, event.getProject(), null);
        if (directory == null) return;
        Path path = Path.of(directory.getPath());
        try {
            Path main = MortiseProjectCreator.create(path);
            directory.refresh(false, true);
            MortiseNotifications.info(event.getProject(), "Mortise 项目已创建",
                    "已生成 " + main + "；用 File → Open 打开 " + path);
        } catch (IOException e) {
            MortiseNotifications.error(event.getProject(), "创建 Mortise 项目失败",
                    e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    @Override
    public @NotNull ActionUpdateThread getActionUpdateThread() {
        return ActionUpdateThread.BGT;
    }
}
