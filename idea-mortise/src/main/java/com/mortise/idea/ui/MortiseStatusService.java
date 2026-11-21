/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.components.Service;
import com.intellij.openapi.project.Project;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

// 项目级检查状态：最近一次编译器检查结果 + 变更通知（状态栏刷新用）
@Service(Service.Level.PROJECT)
public final class MortiseStatusService {

    public interface Listener {
        void statusChanged();
    }

    private final List<Listener> listeners = new CopyOnWriteArrayList<>();
    private volatile MortiseCheckResult last;

    public static @NotNull MortiseStatusService getInstance(@NotNull Project project) {
        return project.getService(MortiseStatusService.class);
    }

    public @Nullable MortiseCheckResult last() {
        return last;
    }

    public void setLast(@Nullable MortiseCheckResult result) {
        last = result;
        fire();
    }

    public void addListener(@NotNull Listener listener) {
        listeners.add(listener);
    }

    public void removeListener(@NotNull Listener listener) {
        listeners.remove(listener);
    }

    private void fire() {
        if (listeners.isEmpty()) return;
        Application application = ApplicationManager.getApplication();
        Runnable task = () -> {
            for (Listener listener : listeners) {
                listener.statusChanged();
            }
        };
        if (application.isDispatchThread()) task.run();
        else application.invokeLater(task);
    }
}
