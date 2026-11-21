/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.util.Key;
import com.mortise.idea.settings.MortiseSettings;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/*
 * 工具链探测快照：状态栏、编辑器顶部提示、工具链弹窗共用
 * 2 秒缓存，避免每次状态栏重绘都扫文件系统；设置变更后调用 invalidate()
 */
public final class ToolchainStatus {

    private static final long CACHE_TTL_MS = 2_000L;
    private static final Key<Cache> CACHE = Key.create("mortise.toolchain.cache");
    private static final Key<Boolean> REFRESHING = Key.create("mortise.toolchain.refreshing");
    private static volatile long generation = 0L;

    public record Snapshot(@Nullable Location compiler,
                           @Nullable Location stdlib,
                           @Nullable Location node,
                           boolean lspEnabled,
                           boolean compilerDiagnostics,
                           boolean warnings) {
        public boolean hasCompiler() {
            return compiler != null;
        }

        public boolean hasNode() {
            return node != null;
        }

        public boolean complete() {
            return compiler != null && node != null;
        }

        public @NotNull List<String> missing() {
            List<String> items = new ArrayList<>();
            if (compiler == null) items.add("mortisec");
            if (node == null) items.add("Node");
            return items;
        }
    }

    public record Runtime(@Nullable Path dir, @Nullable String problem) {
        public boolean available() {
            return dir != null;
        }

        public @Nullable Path lspServerEntry() {
            return dir == null ? null : dir.resolve("src").resolve("lsp").resolve("server.js");
        }

        public @Nullable Path mcpServerEntry() {
            return dir == null ? null : dir.resolve("src").resolve("mcp").resolve("server.mjs");
        }

        public @Nullable Path formatEntry() {
            return dir == null ? null : dir.resolve("cli").resolve("format.mjs");
        }
    }

    private record Cache(long generation, long timestamp, Snapshot snapshot) {
    }

    private ToolchainStatus() {
    }

    public static @NotNull Snapshot detect(@Nullable Project project) {
        MortiseSettings settings = MortiseSettings.getInstance();
        return new Snapshot(
                Toolchain.locateCompiler(project),
                Toolchain.locateStdlib(project),
                Toolchain.locateNode(),
                settings.isLspEnabled(),
                settings.isCompilerDiagnostics(),
                settings.isWarnings());
    }

    // 仅读缓存：EDT 侧（状态栏、编辑器提示）用它，避免在 UI 线程扫文件系统
    public static @Nullable Snapshot peek(@Nullable Project project) {
        Cache cache = project == null ? null : project.getUserData(CACHE);
        if (cache == null || cache.generation() != generation) return null;
        if (System.currentTimeMillis() - cache.timestamp() >= CACHE_TTL_MS) return null;
        return cache.snapshot();
    }

    // 后台探测后回调：回调在 EDT 执行；同一项目最多一个探测在跑
    public static void refreshAsync(@Nullable Project project, @NotNull Runnable onDone) {
        Application application = ApplicationManager.getApplication();
        if (application.isDispatchThread() && project != null) {
            // 已有探测在跑：它完成后会触发自己的回调，这里不重复排队
            if (Boolean.TRUE.equals(project.getUserData(REFRESHING))) return;
            project.putUserData(REFRESHING, Boolean.TRUE);
        }
        application.executeOnPooledThread(() -> {
            try {
                Snapshot snapshot = detect(project);
                if (project != null && !project.isDisposed()) {
                    project.putUserData(CACHE, new Cache(generation, System.currentTimeMillis(), snapshot));
                }
            } finally {
                if (project != null && !project.isDisposed()) project.putUserData(REFRESHING, null);
                application.invokeLater(onDone);
            }
        });
    }

    public static @NotNull Snapshot get(@Nullable Project project) {
        Cache cache = project == null ? null : project.getUserData(CACHE);
        long now = System.currentTimeMillis();
        if (cache != null && cache.generation() == generation && now - cache.timestamp() < CACHE_TTL_MS) {
            return cache.snapshot();
        }
        Snapshot snapshot = detect(project);
        if (project != null) project.putUserData(CACHE, new Cache(generation, now, snapshot));
        return snapshot;
    }

    public static void invalidate() {
        generation++;
    }

    // 解包随插件分发的 Node 运行时；失败时保留错误文案供弹窗展示
    public static @NotNull Runtime runtime() {
        try {
            return new Runtime(RuntimeInstaller.runtimeDir(), null);
        } catch (RuntimeException e) {
            return new Runtime(null, e.getMessage());
        }
    }
}
