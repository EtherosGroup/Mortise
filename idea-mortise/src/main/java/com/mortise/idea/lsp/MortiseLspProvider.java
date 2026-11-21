/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.util.Key;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.platform.lsp.api.LspIntegrationProvider;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.MortiseFiles;
import com.mortise.idea.toolchain.Toolchain;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;

// LSP 接入点：打开 Mortise 文件时启动语言服务器
public final class MortiseLspProvider implements LspIntegrationProvider {

    private static final Key<Availability> AVAILABILITY = Key.create("mortise.lsp.availability");
    private static final long AVAILABILITY_TTL_MS = 2_000L;

    private record Availability(boolean available, long checkedAt) {
    }

    /**
     * LSP 是否真的能起来：开关打开、Node 存在、运行时可用
     *
     * 编译器注解器用同一判据决定要不让位——LSP 起不来时不能让诊断一起消失
     * 结果缓存 2 秒：注解器每个文件都会问一次，不能每次都扫 PATH 与解包目录
     */
    public static boolean isAvailable() {
        if (!MortiseSettings.getInstance().isLspEnabled()) return false;
        Application application = ApplicationManager.getApplication();
        if (application == null) return false;
        Availability cached = application.getUserData(AVAILABILITY);
        long now = System.currentTimeMillis();
        if (cached != null && now - cached.checkedAt() < AVAILABILITY_TTL_MS) {
            return cached.available();
        }
        boolean available = Toolchain.nodeExecutable() != null
                && ToolchainStatus.runtime().lspServerEntry() != null;
        application.putUserData(AVAILABILITY, new Availability(available, now));
        return available;
    }

    /** 设置变更后清掉可用性缓存 */
    public static void invalidateAvailability() {
        Application application = ApplicationManager.getApplication();
        if (application != null) application.putUserData(AVAILABILITY, null);
    }

    @Override
    public void fileOpened(@NotNull Project project,
                           @NotNull VirtualFile file,
                           @NotNull LspClientStarter starter) {
        if (!isAvailable()) return;
        if (!MortiseFiles.isMortiseFile(file)) return;
        starter.ensureClientStarted(new MortiseLspClientDescriptor(project));
    }
}
