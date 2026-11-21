/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.notification.NotificationType;
import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.project.Project;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.toolchain.Diagnostics;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.List;

/*
 * 检查结果展示：编辑器标注 + 通知 + 状态栏文案
 * 三个通道共用同一份 Diagnostics 结果，避免各处口径不一致
 */
public final class MortiseCheckPresenter {

    private static final int MAX_MESSAGE_LINES = 8;
    private static final int MAX_WORKSPACE_LINES = 12;

    private MortiseCheckPresenter() {
    }

    public static void presentFile(@NotNull Project project,
                                   @Nullable Editor editor,
                                   @NotNull String label,
                                   @NotNull Diagnostics.Parsed parsed,
                                   long elapsedMs) {
        List<String> details = itemLines(parsed.items(), Integer.MAX_VALUE);
        MortiseCheckResult result = new MortiseCheckResult(label, 1,
                (int) parsed.errorCount(), (int) parsed.warningCount(), details);
        MortiseStatusService.getInstance(project).setLast(result);
        Application application = ApplicationManager.getApplication();
        application.invokeLater(() -> {
            if (editor == null || editor.isDisposed()) MortiseCheckAnnotations.clear();
            else MortiseCheckAnnotations.apply(project, editor, parsed.items());
        });
        showNotification(project, result, details, MAX_MESSAGE_LINES, elapsedMs);
    }

    public static void presentWorkspace(@NotNull Project project,
                                        int fileCount,
                                        boolean truncated,
                                        int errorCount,
                                        int warningCount,
                                        @NotNull List<String> fileSummaries,
                                        long elapsedMs) {
        MortiseCheckResult result = new MortiseCheckResult("工作区", fileCount, errorCount, warningCount,
                new ArrayList<>(fileSummaries));
        MortiseStatusService.getInstance(project).setLast(result);
        List<String> lines = new ArrayList<>(fileSummaries);
        if (truncated) lines.add("文件数上限 50，其余未检查");
        showNotification(project, result, lines, MAX_WORKSPACE_LINES, elapsedMs);
    }

    public static void presentFailure(@NotNull Project project, @NotNull String label, @NotNull String message) {
        MortiseNotifications.error(project, "编译器检查失败", label + "：" + message);
    }

    private static void showNotification(@NotNull Project project,
                                        @NotNull MortiseCheckResult result,
                                        @NotNull List<String> details,
                                        int maxLines,
                                        long elapsedMs) {
        NotificationType type = result.errorCount() > 0
                ? NotificationType.ERROR
                : result.warningCount() > 0 ? NotificationType.WARNING : NotificationType.INFORMATION;
        StringBuilder content = new StringBuilder(result.summary());
        if (elapsedMs > 0) content.append(" · ").append(elapsedMs).append(" ms");
        int shown = 0;
        for (String detail : details) {
            if (shown >= maxLines) break;
            content.append('\n').append(detail);
            shown++;
        }
        if (details.size() > shown) {
            content.append('\n').append("其余 ").append(details.size() - shown).append(" 行未展开");
        }
        String title = "Mortise 编译器检查";
        String text = content.toString();
        if (type == NotificationType.ERROR) {
            MortiseNotifications.error(project, title, text);
        } else if (type == NotificationType.WARNING) {
            MortiseNotifications.warn(project, title, text);
        } else {
            MortiseNotifications.info(project, title, text);
        }
    }

    private static @NotNull List<String> itemLines(@NotNull List<Diagnostics.Item> items, int limit) {
        List<String> lines = new ArrayList<>(Math.min(items.size(), limit));
        for (Diagnostics.Item item : items) {
            if (lines.size() >= limit) break;
            lines.add(describe(item));
        }
        return lines;
    }

    private static @NotNull String describe(@NotNull Diagnostics.Item item) {
        String kind = item.severity() == Diagnostics.Severity.ERROR ? "错误" : "警告";
        if (item.fileLevel()) return kind + " " + item.message();
        return "行 " + item.line() + " 列 " + (item.column() + 1) + " " + kind + " " + item.message();
    }
}
