/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.openapi.project.Project;
import com.intellij.openapi.util.Key;
import org.jetbrains.annotations.NotNull;

// 语言服务器意外退出后的自动重启策略
//
// 崩溃后不自动恢复，用户只能看到状态栏警示；重启按 0.5 / 1 / 2 秒退避
// 5 分钟窗口内最多 3 次，服务器稳定运行 60 秒后清空计数
final class MortiseLspRestartPolicy {

    static final int MAX_RESTARTS = 3;
    static final long WINDOW_MS = 5 * 60 * 1000L;
    static final long STABLE_MS = 60 * 1000L;
    static final long FIRST_DELAY_MS = 500L;
    private static final Key<State> KEY = Key.create("mortise.lsp.restart");

    private static final class State {
        long initializedAt;
        long windowStart;
        int restarts;
    }

    private MortiseLspRestartPolicy() {
    }

    /** 服务器初始化：记录启动时刻 */
    static void onInitialized(@NotNull Project project, long now) {
        State state = state(project);
        state.initializedAt = now;
        project.putUserData(KEY, state);
    }

    /** 意外退出：返回重启延迟；-1 表示达到上限不重启 */
    static long onUnexpectedStop(@NotNull Project project, long now) {
        State state = state(project);
        /* 上一轮稳定运行过：清空本窗口的重启计数 */
        if (state.initializedAt != 0 && now - state.initializedAt >= STABLE_MS) {
            state.windowStart = 0;
            state.restarts = 0;
        }
        if (state.windowStart == 0 || now - state.windowStart > WINDOW_MS) {
            state.windowStart = now;
            state.restarts = 0;
        }
        if (state.restarts >= MAX_RESTARTS) {
            project.putUserData(KEY, state);
            return -1;
        }
        long delay = FIRST_DELAY_MS << state.restarts;
        state.restarts++;
        project.putUserData(KEY, state);
        return delay;
    }

    static void reset(@NotNull Project project) {
        project.putUserData(KEY, null);
    }

    private static @NotNull State state(@NotNull Project project) {
        State state = project.getUserData(KEY);
        return state == null ? new State() : state;
    }
}
