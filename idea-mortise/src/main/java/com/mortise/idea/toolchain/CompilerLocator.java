/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.function.Predicate;

// mortisec 定位：设置 → MORTISE_COMPILER → PATH → 工作区 compiler/build
// 顺序与 vscode-mortise/src/compiler.js 的 locateCompiler 一致
public final class CompilerLocator {

    public static final String SOURCE_SETTING = "设置";
    public static final String SOURCE_ENV = "环境变量 MORTISE_COMPILER";
    public static final String SOURCE_PATH = "PATH";
    public static final String SOURCE_WORKSPACE = "工作区 compiler/build";

    private CompilerLocator() {
    }

    public static @Nullable Location locate(@Nullable String configured,
                                            @Nullable String env,
                                            @NotNull List<String> pathEntries,
                                            @NotNull List<Path> workspaceRoots) {
        return locate(configured, env, pathEntries, workspaceRoots, Files::isRegularFile);
    }

    // 存在性判断可注入：tools/check-integration.mjs 用它复核定位顺序
    public static @Nullable Location locate(@Nullable String configured,
                                            @Nullable String env,
                                            @NotNull List<String> pathEntries,
                                            @NotNull List<Path> workspaceRoots,
                                            @NotNull Predicate<Path> exists) {
        if (configured != null && !configured.isBlank()) {
            Path path = Path.of(configured.trim());
            if (exists.test(path)) return new Location(path, SOURCE_SETTING);
        }
        if (env != null && !env.isBlank()) {
            Path path = Path.of(env.trim());
            if (exists.test(path)) return new Location(path, SOURCE_ENV);
        }
        for (String dir : pathEntries) {
            if (dir == null || dir.isBlank()) continue;
            Path candidate = Path.of(dir).resolve(Toolchain.COMPILER_NAME);
            if (exists.test(candidate)) return new Location(candidate, SOURCE_PATH);
        }
        for (Path root : workspaceRoots) {
            Path candidate = root.resolve("compiler").resolve("build").resolve(Toolchain.COMPILER_NAME);
            if (exists.test(candidate)) return new Location(candidate, SOURCE_WORKSPACE);
        }
        return null;
    }
}
