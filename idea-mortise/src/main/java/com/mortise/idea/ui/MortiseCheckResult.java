/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import org.jetbrains.annotations.NotNull;

import java.util.List;

// 一次检查的汇总：状态栏文案、工具提示与通知共用
public record MortiseCheckResult(@NotNull String scope,
                                 int fileCount,
                                 int errorCount,
                                 int warningCount,
                                 @NotNull List<String> details) {

    public @NotNull String badge() {
        if (errorCount > 0) return "⚠ " + errorCount + " 错误";
        if (warningCount > 0) return "⚠ " + warningCount + " 警告";
        return "✓";
    }

    public @NotNull String summary() {
        if (errorCount == 0 && warningCount == 0) {
            return "检查通过：" + scope + " · " + fileCount + " 个文件";
        }
        return "检查结果：" + scope + " · " + errorCount + " 错误 · " + warningCount + " 警告";
    }
}
