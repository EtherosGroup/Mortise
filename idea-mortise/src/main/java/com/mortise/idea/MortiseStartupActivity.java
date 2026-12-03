/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.application.ReadAction;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.startup.ProjectActivity;
import com.mortise.idea.symbols.MortiseSymbolIndex;
import com.mortise.idea.toolchain.ToolchainStatus;
import com.mortise.idea.ui.MortiseToolchainNotifier;
import kotlin.Unit;
import kotlin.coroutines.Continuation;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// 项目打开时探测工具链，缺失只提示一次
public final class MortiseStartupActivity implements ProjectActivity {

    @Override
    public @Nullable Object execute(@NotNull Project project, @NotNull Continuation<? super Unit> continuation) {
        // 启动线程非 EDT，只做定位与通知
        ToolchainStatus.Snapshot snapshot = ToolchainStatus.get(project);
        if (!snapshot.complete()) {
            MortiseToolchainNotifier.reportMissing(project, snapshot);
        }
        // 工具链结论写入「Mortise」面板
        com.mortise.idea.ui.MortiseLog log = com.mortise.idea.ui.MortiseLog.getInstance(project);
        log.info("项目打开 · 工具链探测");
        log.info("  mortisec · " + (snapshot.compiler() == null ? "未找到" : snapshot.compiler().path()));
        log.info("  标准库 · " + (snapshot.stdlib() == null ? "未找到" : snapshot.stdlib().path()));
        log.info("  Node · " + (snapshot.node() == null ? "未找到" : snapshot.node().path()));
        log.info("  LSP · " + (snapshot.lspEnabled() ? "启用" : "关闭")
                + " · 可用=" + com.mortise.idea.lsp.MortiseLspProvider.isAvailable());
        // 符号索引预热，后台扫描工程与标准库
        if (snapshot.complete()) {
            ApplicationManager.getApplication().executeOnPooledThread(() -> {
                if (project.isDisposed()) return;
                try {
                    ReadAction.run(() -> MortiseSymbolIndex.getInstance(project).snapshot());
                } catch (RuntimeException preheatFailed) {
                    // 预热失败由补全时的同步构建兜底
                }
            });
        }
        return Unit.INSTANCE;
    }
}