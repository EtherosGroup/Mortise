/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import com.intellij.mcpserver.McpCallInfoKt;
import com.intellij.openapi.application.ReadAction;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.project.ProjectManager;
import com.mortise.idea.MortisePlugin;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.Toolchain;
import kotlin.coroutines.Continuation;
import kotlinx.serialization.json.JsonObject;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * 单次工具调用的上下文：工程、工作区根、入参
 *
 * 工程取自 MCP 调用信息；缺失时回退到唯一打开的工程
 * 路径参数以工作区根为边界，绝对路径与相对路径都接受
 */
final class McpContext {

    private static final String[] MORTISE_EXTENSIONS = MortisePlugin.EXTENSIONS;

    private final @Nullable Project project;
    private final @NotNull List<Path> roots;
    private final @NotNull McpArgs args;

    private McpContext(@Nullable Project project, @NotNull List<Path> roots, @NotNull McpArgs args) {
        this.project = project;
        this.roots = roots;
        this.args = args;
    }

    static @NotNull McpContext of(@Nullable JsonObject values, @Nullable Continuation<?> continuation) {
        Project project = projectOf(continuation);
        return new McpContext(project, rootsOf(project), McpArgs.of(values));
    }

    @NotNull McpArgs args() {
        return args;
    }

    @Nullable Project project() {
        return project;
    }

    @NotNull List<Path> roots() {
        return roots;
    }

    /** 主工作区根 */
    @NotNull Path primaryRoot() {
        return roots.get(0);
    }

    /** 相对路径输出用：落在根内时给相对形式 */
    @NotNull String display(@NotNull Path path) {
        for (Path root : roots) {
            if (path.startsWith(root)) {
                Path relative = root.relativize(path);
                return relative.toString().isEmpty() ? path.toString() : relative.toString();
            }
        }
        return path.toString();
    }

    // ---------- 工具链 ----------

    @Nullable Path compilerPath() {
        return compilerPathOrNull(project);
    }

    /** 编译器定位：IDE 内在 Toolchain 与设置页之后依次回退到环境变量、PATH、工作区内构建产物 */
    static @Nullable Path compilerPathOrNull(@Nullable Project project) {
        Path detected = read(() -> Toolchain.compilerPath(project));
        return detected != null ? detected : fallbackCompiler();
    }

    /** 无应用实例时的编译器定位：环境变量 → PATH → 工作区内构建产物 */
    private static @Nullable Path fallbackCompiler() {
        String env = System.getenv("MORTISE_COMPILER");
        if (env != null && !env.isBlank()) {
            Path path = Paths.get(env.trim());
            if (Files.isRegularFile(path)) return path;
        }
        String pathEnv = System.getenv("PATH");
        if (pathEnv != null) {
            boolean windows = System.getProperty("os.name", "").toLowerCase(Locale.ROOT).contains("win");
            for (String dir : pathEnv.split(java.io.File.pathSeparator)) {
                Path candidate = Paths.get(dir, windows ? "mortisec.exe" : "mortisec");
                if (Files.isRegularFile(candidate)) return candidate;
            }
        }
        for (Path root : workspaceRootsOf(null)) {
            Path candidate = root.resolve("compiler").resolve("build").resolve("mortisec");
            if (Files.isRegularFile(candidate)) return candidate;
        }
        return null;
    }

    @NotNull Path requireCompiler() {
        Path compiler = compilerPath();
        if (compiler == null) {
            throw new McpToolError("未找到 mortisec：在设置里填编译器路径，或设置 MORTISE_COMPILER，或把 mortisec 放进 PATH");
        }
        return compiler;
    }

    @Nullable Path stdlibDir() {
        Path detected = read(() -> Toolchain.stdlibDir(project));
        if (detected != null) return detected;
        String env = System.getenv("MORTISE_STDLIB");
        if (env != null && !env.isBlank()) {
            Path path = Paths.get(env.trim());
            if (Files.isDirectory(path)) return path;
        }
        for (Path root : roots) {
            Path candidate = root.resolve("stdlib").resolve("mortise").resolve("lang");
            if (Files.isDirectory(candidate)) return candidate;
        }
        return null;
    }

    @Nullable Path nodeExecutable() {
        return nodeExecutableOrNull();
    }

    /** Node 定位：IDE 内在 Toolchain 与设置页之后回退到环境变量、PATH */
    static @Nullable Path nodeExecutableOrNull() {
        Path detected = read(Toolchain::nodeExecutable);
        if (detected != null) return detected;
        String env = System.getenv("MORTISE_NODE");
        if (env != null && !env.isBlank()) {
            Path path = Paths.get(env.trim());
            if (Files.isRegularFile(path)) return path;
        }
        String pathEnv = System.getenv("PATH");
        if (pathEnv != null) {
            boolean windows = System.getProperty("os.name", "").toLowerCase(Locale.ROOT).contains("win");
            for (String dir : pathEnv.split(java.io.File.pathSeparator)) {
                Path candidate = Paths.get(dir, windows ? "node.exe" : "node");
                if (Files.isRegularFile(candidate)) return candidate;
            }
        }
        return null;
    }

    @NotNull Path requireNode() {
        Path node = nodeExecutable();
        if (node == null) {
            throw new McpToolError("未找到 Node：在设置里填 Node 路径，或设置 MORTISE_NODE，或把 node 放进 PATH");
        }
        return node;
    }

    @NotNull MortiseSettings settings() {
        return MortiseSettings.getInstance();
    }

    /** 设置页额外参数；无应用实例时为空 */
    @NotNull List<String> extraArgs() {
        try {
            return settings().extraArgs();
        } catch (Throwable throwable) {
            return List.of();
        }
    }

    // ---------- 路径 ----------

    /** 工作区内文件：必须存在，扩展名限 .mortise/.mor */
    @NotNull Path mortiseFile(@NotNull String key) {
        String raw = args.string(key);
        return resolve(raw, true, MORTISE_EXTENSIONS, "参数 '" + key + "'");
    }

    /** 可选的输出路径：允许尚不存在 */
    @Nullable Path optionalOutput(@NotNull String key, @NotNull String[] extensions, @NotNull String what) {
        String raw = args.optionalString(key);
        if (raw == null || raw.trim().isEmpty()) return null;
        return resolve(raw, false, extensions, what);
    }

    /** 可选目录（标准库、工作区路径等）：必须存在且是目录 */
    @Nullable Path optionalDirectory(@NotNull String key, @NotNull String what) {
        String raw = args.optionalString(key);
        if (raw == null || raw.trim().isEmpty()) return null;
        Path path = resolve(raw, true, null, what);
        if (!Files.isDirectory(path)) throw new McpToolError(what + " 不是目录：" + raw);
        return path;
    }

    /** 路径解析：绝对路径直接规范化，相对路径先按各工作区根解析 */
    @NotNull Path resolve(@NotNull String raw,
                          boolean mustExist,
                          @Nullable String[] extensions,
                          @NotNull String what) {
        String trimmed = raw.trim();
        if (trimmed.isEmpty()) throw new McpToolError(what + " 不能为空");
        Path requested = Paths.get(trimmed);
        Path candidate;
        if (requested.isAbsolute()) {
            candidate = requested.normalize();
        } else {
            candidate = resolveRelative(requested);
        }
        if (containingRoot(candidate) == null) {
            throw new McpToolError(what + " 必须是工作区内的路径：" + trimmed);
        }
        if (extensions != null && !hasExtension(candidate, extensions)) {
            throw new McpToolError(what + " 扩展名必须是 " + String.join(" / ", extensions) + "：" + trimmed);
        }
        if (mustExist && !Files.isRegularFile(candidate)) {
            throw new McpToolError(what + " 不存在或不是文件：" + trimmed);
        }
        return candidate;
    }

    private @NotNull Path resolveRelative(@NotNull Path requested) {
        for (Path root : roots) {
            Path candidate = root.resolve(requested).normalize();
            if (Files.exists(candidate)) return candidate;
        }
        return roots.get(0).resolve(requested).normalize();
    }

    private @Nullable Path containingRoot(@NotNull Path candidate) {
        for (Path root : roots) {
            if (candidate.startsWith(root)) return root;
        }
        return null;
    }

    private static boolean hasExtension(@NotNull Path path, @NotNull String[] extensions) {
        Path name = path.getFileName();
        if (name == null) return false;
        String text = name.toString().toLowerCase(Locale.ROOT);
        for (String extension : extensions) {
            if (text.endsWith(extension.toLowerCase(Locale.ROOT))) return true;
        }
        return false;
    }

    /** 工作区内全部 Mortise 源文件，按路径排序 */
    @NotNull List<Path> workspaceMortiseFiles(int cap) throws Exception {
        List<Path> files = new ArrayList<>();
        for (Path root : roots) {
            if (!Files.isDirectory(root)) continue;
            List<Path> found = new ArrayList<>();
            try (var stream = Files.walk(root, 24)) {
                stream.filter(Files::isRegularFile)
                        .filter(McpContext::isMortiseSource)
                        .filter(path -> !isSkipped(path))
                        .forEach(found::add);
            }
            Collections.sort(found);
            for (Path path : found) {
                if (files.size() >= cap) return files;
                if (!files.contains(path)) files.add(path);
            }
            if (files.size() >= cap) return files;
        }
        return files;
    }

    private static boolean isMortiseSource(@NotNull Path path) {
        return hasExtension(path, MORTISE_EXTENSIONS);
    }

    /** 跳过构建产物与隐藏目录 */
    private static boolean isSkipped(@NotNull Path path) {
        for (Path part : path) {
            String name = part.toString();
            if (name.isEmpty()) continue;
            if (name.startsWith(".")) return true;
            switch (name) {
                case "build", "out", "target", "dist", "node_modules", "generated" -> {
                    return true;
                }
                default -> {
                }
            }
        }
        Path fileName = path.getFileName();
        return fileName != null && fileName.toString().startsWith(".mortise-idea-");
    }

    // ---------- 内部 ----------

    private static @Nullable Project projectOf(@Nullable Continuation<?> continuation) {
        if (continuation != null) {
            try {
                Object value = McpCallInfoKt.getProjectOrNull(continuation.getContext());
                if (value instanceof Project found && !found.isDisposed()) return found;
            } catch (Throwable ignored) {
                // 非 MCP 调用上下文时没有调用信息
            }
        }
        try {
            Project[] open = ProjectManager.getInstance().getOpenProjects();
            if (open.length == 1 && !open[0].isDisposed()) return open[0];
        } catch (Throwable ignored) {
            // 无应用实例的脚本环境没有工程管理器
        }
        return null;
    }

    /** 工作区根；无工程时退回进程工作目录 */
    static @NotNull List<Path> workspaceRootsOf(@Nullable Project project) {
        return rootsOf(project);
    }

    private static @NotNull List<Path> rootsOf(@Nullable Project project) {
        List<Path> detected = new ArrayList<>();
        if (project != null && !project.isDisposed()) {
            try {
                detected.addAll(ReadAction.compute(() -> new ArrayList<>(Toolchain.workspaceRoots(project))));
            } catch (Throwable ignored) {
                // 工程模型不可用时退回进程工作目录
            }
        }
        if (detected.isEmpty()) {
            String userDir = System.getProperty("user.dir", ".");
            detected.add(Paths.get(userDir).toAbsolutePath().normalize());
        }
        return List.copyOf(detected);
    }

    private static <T> T read(@NotNull java.util.function.Supplier<T> supplier) {
        if (com.intellij.openapi.application.ApplicationManager.getApplication() == null) return null;
        try {
            return ReadAction.compute(supplier::get);
        } catch (Throwable throwable) {
            return null;
        }
    }
}
