/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.notification.Notification;
import com.intellij.notification.NotificationAction;
import com.intellij.notification.NotificationGroupManager;
import com.intellij.notification.NotificationType;
import com.intellij.notification.Notifications;
import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.project.Project;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.function.Consumer;

// 通知：统一走 Mortise 通知组
public final class MortiseNotifications {

    private MortiseNotifications() {
    }

    public static void info(@Nullable Project project, @NotNull String title, @NotNull String content) {
        notify(project, title, content, NotificationType.INFORMATION, null);
    }

    public static void info(@Nullable Project project, @NotNull String title, @NotNull String content,
                            @Nullable Consumer<Notification> actionCustomizer) {
        notify(project, title, content, NotificationType.INFORMATION, actionCustomizer);
    }

    public static void warn(@Nullable Project project, @NotNull String title, @NotNull String content) {
        notify(project, title, content, NotificationType.WARNING, null);
    }

    public static void warn(@Nullable Project project, @NotNull String title, @NotNull String content,
                            @Nullable Consumer<Notification> actionCustomizer) {
        notify(project, title, content, NotificationType.WARNING, actionCustomizer);
    }

    public static void error(@Nullable Project project, @NotNull String title, @NotNull String content) {
        notify(project, title, content, NotificationType.ERROR, null);
    }

    public static void error(@Nullable Project project, @NotNull String title, @NotNull String content,
                             @Nullable Consumer<Notification> actionCustomizer) {
        notify(project, title, content, NotificationType.ERROR, actionCustomizer);
    }

    public static @NotNull NotificationAction action(@NotNull String text, @NotNull Runnable runnable) {
        return NotificationAction.createSimple(text, runnable);
    }

    private static void notify(@Nullable Project project,
                               @NotNull String title,
                               @NotNull String content,
                               @NotNull NotificationType type,
                               @Nullable Consumer<Notification> actionCustomizer) {
        Notification notification = NotificationGroupManager.getInstance()
                .getNotificationGroup(MortisePlugin.NOTIFICATION_GROUP)
                .createNotification(title, content, type);
        if (actionCustomizer != null) actionCustomizer.accept(notification);
        Application application = ApplicationManager.getApplication();
        Runnable show = () -> Notifications.Bus.notify(notification, project);
        if (application.isDispatchThread()) show.run();
        else application.invokeLater(show);
    }
}
