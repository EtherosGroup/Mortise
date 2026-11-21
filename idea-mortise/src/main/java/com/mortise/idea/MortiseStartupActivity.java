/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.openapi.project.Project;
import com.intellij.openapi.startup.ProjectActivity;
import com.mortise.idea.toolchain.ToolchainStatus;
import com.mortise.idea.ui.MortiseToolchainNotifier;
import kotlin.Unit;
import kotlin.coroutines.Continuation;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// 项目打开时探测工具链：缺失只提示一次，不阻塞项目初始化
public final class MortiseStartupActivity implements ProjectActivity {

    @Override
    public @Nullable Object execute(@NotNull Project project, @NotNull Continuation<? super Unit> continuation) {
        // 启动线程不是 EDT：只做定位与通知，不碰 UI 组件
        ToolchainStatus.Snapshot snapshot = ToolchainStatus.get(project);
        if (!snapshot.complete()) {
            MortiseToolchainNotifier.reportMissing(project, snapshot);
        }
        /* 启动时把工具链结论写进「Mortise」面板，排障时用户有地方可看 */
        com.mortise.idea.ui.MortiseLog log = com.mortise.idea.ui.MortiseLog.getInstance(project);
        log.info("项目打开 · 工具链探测");
        log.info("  mortisec · " + (snapshot.compiler() == null ? "未找到" : snapshot.compiler().path()));
        log.info("  标准库 · " + (snapshot.stdlib() == null ? "未找到" : snapshot.stdlib().path()));
        log.info("  Node · " + (snapshot.node() == null ? "未找到" : snapshot.node().path()));
        log.info("  LSP · " + (snapshot.lspEnabled() ? "启用" : "关闭")
                + " · 可用=" + com.mortise.idea.lsp.MortiseLspProvider.isAvailable());
        return Unit.INSTANCE;
    }
}
