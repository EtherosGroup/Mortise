/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.openapi.project.Project;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.platform.lsp.api.LspIntegrationProvider;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.MortiseFiles;
import com.mortise.idea.toolchain.Toolchain;
import org.jetbrains.annotations.NotNull;

// LSP 接入点：打开 Mortise 文件时启动语言服务器
public final class MortiseLspProvider implements LspIntegrationProvider {

    @Override
    public void fileOpened(@NotNull Project project,
                           @NotNull VirtualFile file,
                           @NotNull LspClientStarter starter) {
        if (!MortiseSettings.getInstance().isLspEnabled()) return;
        if (!MortiseFiles.isMortiseFile(file)) return;
        // 启动前确认 Node：缺失时不起客户端，由工具链提示引导用户填写
        if (Toolchain.nodeExecutable() == null) return;
        starter.ensureClientStarted(new MortiseLspClientDescriptor(project));
    }
}
