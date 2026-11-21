/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.openapi.project.Project;
import com.intellij.openapi.project.ProjectUtil;
import com.intellij.openapi.roots.ProjectRootManager;
import com.intellij.openapi.vfs.VirtualFile;
import com.mortise.idea.settings.MortiseSettings;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.io.File;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/*
 * 工具链定位：mortisec、标准库目录、Node 可执行文件
 * 顺序与 vscode-mortise/src/compiler.js、stdlib.js 一致，同一台机器上两种编辑器拿到同一结果
 */
public final class Toolchain {

    public static final String COMPILER_NAME = "mortisec";
    private static final String[] STDLIB_SUFFIX = {"stdlib", "mortise", "lang"};

    private Toolchain() {
    }

    /** mortisec 路径；找不到返回 null */
    public static @Nullable Path compilerPath(@Nullable Project project) {
        Location location = locateCompiler(project);
        return location == null ? null : location.path();
    }

    /** mortisec 路径与来源 */
    public static @Nullable Location locateCompiler(@Nullable Project project) {
        return CompilerLocator.locate(
                MortiseSettings.getInstance().compilerPath(),
                System.getenv("MORTISE_COMPILER"),
                pathEntries(),
                workspaceRoots(project));
    }

    /** 标准库目录（含 *.mortise 的那一层）；找不到返回 null */
    public static @Nullable Path stdlibDir(@Nullable Project project) {
        Location location = locateStdlib(project);
        return location == null ? null : location.path();
    }

    /** 标准库目录与来源 */
    public static @Nullable Location locateStdlib(@Nullable Project project) {
        String configured = MortiseSettings.getInstance().stdlibPath();
        if (configured != null) {
            Path normalized = normalizeStdlib(Paths.get(configured));
            if (normalized != null) return new Location(normalized, "设置");
        }
        String env = System.getenv("MORTISE_STDLIB");
        if (env != null && !env.isBlank()) {
            Path normalized = normalizeStdlib(Paths.get(env.trim()));
            if (normalized != null) return new Location(normalized, "环境变量 MORTISE_STDLIB");
        }
        for (Path root : workspaceRoots(project)) {
            Path candidate = root.resolve("stdlib").resolve("mortise").resolve("lang");
            if (isStdlib(candidate)) return new Location(candidate, "工作区 stdlib/mortise/lang");
        }
        Path compiler = compilerPath(project);
        if (compiler != null) {
            Path dir = compiler.getParent();
            for (int level = 0; level < 6 && dir != null; level++) {
                Path candidate = dir.resolve("stdlib").resolve("mortise").resolve("lang");
                if (isStdlib(candidate)) return new Location(candidate, "编译器上级目录");
                dir = dir.getParent();
            }
        }
        return null;
    }

    /** Node 可执行文件；找不到返回 null */
    public static @Nullable Path nodeExecutable() {
        Location location = locateNode();
        return location == null ? null : location.path();
    }

    /** Node 可执行文件与来源 */
    public static @Nullable Location locateNode() {
        String configured = MortiseSettings.getInstance().nodePath();
        if (configured != null) {
            Path path = Paths.get(configured);
            if (Files.isRegularFile(path)) return new Location(path, "设置");
        }
        String env = System.getenv("MORTISE_NODE");
        if (env != null && !env.isBlank()) {
            Path path = Paths.get(env.trim());
            if (Files.isRegularFile(path)) return new Location(path, "环境变量 MORTISE_NODE");
        }
        boolean windows = System.getProperty("os.name", "").toLowerCase(Locale.ROOT).contains("win");
        for (String dir : pathEntries()) {
            Path candidate = Paths.get(dir, windows ? "node.exe" : "node");
            if (Files.isRegularFile(candidate)) return new Location(candidate, "PATH");
        }
        for (String candidate : new String[]{"/usr/bin/node", "/usr/local/bin/node", "/opt/homebrew/bin/node"}) {
            Path path = Paths.get(candidate);
            if (Files.isRegularFile(path)) return new Location(path, "常见安装位置");
        }
        /* 版本管理器安装：IDEA 从桌面启动时不继承 shell 的 PATH，nvm / volta / fnm 里的 node 找不到 */
        Location versionManager = locateVersionManagerNode(windows);
        if (versionManager != null) return versionManager;
        return null;
    }

    /** 版本管理器里的 node：nvm → volta → fnm → asdf，先命中先用 */
    private static @Nullable Location locateVersionManagerNode(boolean windows) {
        String home = System.getProperty("user.home", "");
        if (home.isEmpty()) return null;
        return locateVersionManagerNode(Paths.get(home), windows);
    }

    private static @Nullable Location locateVersionManagerNode(@NotNull Path homePath, boolean windows) {
        String exe = windows ? "node.exe" : "node";

        Location nvm = newestVersionedNode(
                homePath.resolve(".nvm").resolve("versions").resolve("node"), "bin", exe);
        if (nvm != null) return new Location(nvm.path(), "nvm");

        Path volta = homePath.resolve(".volta").resolve("bin").resolve(exe);
        if (Files.isRegularFile(volta)) return new Location(volta, "volta");

        Location fnm = newestVersionedNode(
                homePath.resolve(".fnm").resolve("node-versions"), Paths.get("installation", "bin"), exe);
        if (fnm != null) return new Location(fnm.path(), "fnm");

        Path asdf = homePath.resolve(".asdf").resolve("shims").resolve(exe);
        if (Files.isRegularFile(asdf)) return new Location(asdf, "asdf");
        return null;
    }

    /** 版本目录下取最新版本的 node：按版本号数值比较，v26 比 v9 新 */
    private static @Nullable Location newestVersionedNode(@NotNull Path versionsDir,
                                                          @NotNull String binDir,
                                                          @NotNull String exe) {
        return newestVersionedNode(versionsDir, Paths.get(binDir), exe);
    }

    private static @Nullable Location newestVersionedNode(@NotNull Path versionsDir,
                                                          @NotNull Path binDir,
                                                          @NotNull String exe) {
        if (!Files.isDirectory(versionsDir)) return null;
        try (java.util.stream.Stream<Path> stream = Files.list(versionsDir)) {
            java.util.List<Path> versions = stream
                    .filter(Files::isDirectory)
                    .sorted(Toolchain::compareVersionDesc)
                    .toList();
            for (Path version : versions) {
                Path candidate = version.resolve(binDir).resolve(exe);
                if (Files.isRegularFile(candidate)) return new Location(candidate, "");
            }
        } catch (java.io.IOException ignored) {
            // 目录读不了按未安装处理
        }
        return null;
    }

    /** 版本目录名倒序比较：v26.12.1 > v24.22.1 > v9.0.0 */
    private static int compareVersionDesc(@NotNull Path left, @NotNull Path right) {
        return -compareVersion(left.getFileName().toString(), right.getFileName().toString());
    }

    private static int compareVersion(@NotNull String left, @NotNull String right) {
        String[] leftParts = left.replaceFirst("^v", "").split("[.\\-+]");
        String[] rightParts = right.replaceFirst("^v", "").split("[.\\-+]");
        int length = Math.max(leftParts.length, rightParts.length);
        for (int index = 0; index < length; index++) {
            int leftValue = index < leftParts.length ? numberOrZero(leftParts[index]) : 0;
            int rightValue = index < rightParts.length ? numberOrZero(rightParts[index]) : 0;
            if (leftValue != rightValue) return Integer.compare(leftValue, rightValue);
        }
        return left.compareTo(right);
    }

    private static int numberOrZero(@NotNull String text) {
        try {
            return Integer.parseInt(text);
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    /** 项目工作区根（多根工作区返回多个） */
    public static @NotNull List<Path> workspaceRoots(@Nullable Project project) {
        List<Path> roots = new ArrayList<>();
        if (project == null || project.isDisposed()) return roots;
        VirtualFile base = ProjectUtil.guessProjectDir(project);
        if (base == null) return roots;
        for (VirtualFile contentRoot : ProjectRootManager.getInstance(project).getContentRoots()) {
            Path path = Paths.get(contentRoot.getPath());
            if (!roots.contains(path)) roots.add(path);
        }
        if (roots.isEmpty()) roots.add(Paths.get(base.getPath()));
        return roots;
    }

    /** 测试入口：标准库目录容错 */
    static @Nullable Path normalizeStdlibForTest(@NotNull Path base) {
        return normalizeStdlib(base);
    }

    /** 测试入口：版本管理器 node 探测 */
    static @Nullable Location locateVersionManagerNodeForTest(@NotNull Path home, boolean windows) {
        return locateVersionManagerNode(home, windows);
    }

    /** 测试入口：版本号比较 */
    static int compareVersionForTest(@NotNull String left, @NotNull String right) {
        return compareVersion(left, right);
    }

    private static @Nullable Path normalizeStdlib(@NotNull Path base) {
        if (isStdlib(base)) return base;
        Path nested = base.resolve("stdlib").resolve("mortise").resolve("lang");
        if (isStdlib(nested)) return nested;
        Path mortise = base.resolve("mortise").resolve("lang");
        if (isStdlib(mortise)) return mortise;
        Path lang = base.resolve("lang");
        if (isStdlib(lang)) return lang;
        return null;
    }

    private static boolean isStdlib(@Nullable Path dir) {
        if (dir == null || !Files.isDirectory(dir)) return false;
        File[] files = dir.toFile().listFiles((d, name) -> name.endsWith(".mortise"));
        return files != null && files.length > 0;
    }

    private static @NotNull List<String> pathEntries() {
        String path = System.getenv("PATH");
        if (path == null || path.isEmpty()) return List.of();
        List<String> entries = new ArrayList<>();
        for (String entry : path.split(File.pathSeparator)) {
            if (!entry.isBlank()) entries.add(entry);
        }
        return entries;
    }

    static boolean isStdlibPath(@NotNull Path path) {
        return isStdlib(path);
    }

    static String[] stdlibSuffix() {
        return STDLIB_SUFFIX.clone();
    }
}
