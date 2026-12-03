/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.openapi.fileEditor.FileEditor;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.ui.EditorNotificationPanel;
import com.intellij.ui.EditorNotificationProvider;
import com.intellij.ui.EditorNotifications;
import com.mortise.idea.settings.MortiseConfigurable;
import com.mortise.idea.toolchain.MortiseFiles;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.JComponent;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Function;

// 编辑器顶部提示：Mortise 文件上 mortisec / Node 缺失时引导到设置
public final class MortiseToolchainNotificationProvider implements EditorNotificationProvider {

    @Override
    public @Nullable Function<FileEditor, JComponent> collectNotificationData(@NotNull Project project,
                                                                             @NotNull VirtualFile file) {
        if (!MortiseFiles.isMortiseFile(file)) return null;
        // 只读缓存，缓存缺失时后台探测并在完成后刷新编辑器提示
        ToolchainStatus.Snapshot snapshot = ToolchainStatus.peek(project);
        if (snapshot == null) {
            ToolchainStatus.refreshAsync(project,
                    () -> EditorNotifications.getInstance(project).updateAllNotifications());
            return null;
        }
        List<String> missing = new ArrayList<>();
        if (snapshot.compiler() == null) missing.add("mortisec");
        if (snapshot.lspEnabled() && snapshot.node() == null) missing.add("Node");
        if (missing.isEmpty()) return null;
        String text = "Mortise 工具链未就绪：缺少 " + String.join("、", missing);
        return editor -> createPanel(project, text);
    }

    @Override
    public boolean isDumbAware() {
        return true;
    }

    private static @NotNull JComponent createPanel(@NotNull Project project, @NotNull String text) {
        EditorNotificationPanel panel = new EditorNotificationPanel(EditorNotificationPanel.Status.Warning);
        panel.setText(text);
        panel.createActionLabel("打开设置", () -> MortiseConfigurable.openSettings(project));
        panel.createActionLabel("重新检测", () -> {
            ToolchainStatus.invalidate();
            EditorNotifications.getInstance(project).updateAllNotifications();
        });
        return panel;
    }
}
