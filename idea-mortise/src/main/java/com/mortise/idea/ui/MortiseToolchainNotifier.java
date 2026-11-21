/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.notification.Notification;
import com.intellij.openapi.project.Project;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.action.ShowToolchainAction;
import com.mortise.idea.settings.MortiseConfigurable;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.LinkedHashSet;
import java.util.Set;

// 工具链缺失提示：按项目内存去重，同一次会话里同一种缺失只提示一次
public final class MortiseToolchainNotifier {

    private static final Set<String> NOTIFIED = new LinkedHashSet<>();

    private MortiseToolchainNotifier() {
    }

    public static void reportMissing(@Nullable Project project, @NotNull ToolchainStatus.Snapshot snapshot) {
        if (project == null || project.isDisposed()) return;
        String missing = String.join(", ", snapshot.missing());
        if (missing.isEmpty()) return;
        if (!markOnce(project, "missing:" + missing)) return;

        MortiseNotifications.warn(project, "Mortise 工具链未就绪",
                "缺失：" + missing + "\n编译器诊断与语言服务器需要 mortisec 与 Node",
                notification -> attachActions(project, notification));
    }

    public static void reportLspDisabled(@Nullable Project project) {
        if (project == null || project.isDisposed()) return;
        MortiseNotifications.info(project, "Mortise LSP 未启用", "设置 → 工具 → Mortise → 启用 LSP");
    }

    public static void reset() {
        synchronized (NOTIFIED) {
            NOTIFIED.clear();
        }
    }

    private static boolean markOnce(@NotNull Project project, @NotNull String key) {
        String scoped = project.getLocationHash() + "|" + key;
        synchronized (NOTIFIED) {
            return NOTIFIED.add(scoped);
        }
    }

    private static void attachActions(@NotNull Project project, @NotNull Notification notification) {
        notification.addAction(MortiseNotifications.action("打开设置",
                () -> MortiseConfigurable.openSettings(project)));
        notification.addAction(MortiseNotifications.action("工具链信息",
                () -> ShowToolchainAction.showDialog(project)));
    }
}
