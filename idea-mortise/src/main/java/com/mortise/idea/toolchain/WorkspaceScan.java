/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import org.jetbrains.annotations.NotNull;

import java.io.IOException;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.Set;

// 工作区 Mortise 源文件枚举：跳过构建目录、依赖目录与隐藏目录，最多 50 个
public final class WorkspaceScan {

    public static final int DEFAULT_LIMIT = 50;
    private static final Set<String> SKIPPED_DIRS = Set.of(
            "build", "node_modules", "dist", "out", "target", ".git", ".gradle", ".idea", ".vscode", "venv", ".venv");
    private static final Set<String> EXTENSIONS = Set.of("mortise", "mor");

    public record Result(@NotNull List<Path> files, boolean truncated) {
    }

    private WorkspaceScan() {
    }

    public static @NotNull Result scan(@NotNull List<Path> roots) {
        return scan(roots, DEFAULT_LIMIT);
    }

    public static @NotNull Result scan(@NotNull List<Path> roots, int limit) {
        List<Path> files = new ArrayList<>();
        boolean[] truncated = {false};
        for (Path root : roots) {
            if (root == null || !Files.isDirectory(root)) continue;
            try {
                Files.walkFileTree(root, new SimpleFileVisitor<>() {
                    @Override
                    public FileVisitResult preVisitDirectory(Path dir, BasicFileAttributes attrs) {
                        if (!dir.equals(root) && isSkippedDirectory(dir)) return FileVisitResult.SKIP_SUBTREE;
                        return FileVisitResult.CONTINUE;
                    }

                    @Override
                    public FileVisitResult visitFile(Path file, BasicFileAttributes attrs) {
                        if (!attrs.isRegularFile() || !isMortiseFile(file)) return FileVisitResult.CONTINUE;
                        if (files.size() >= limit) {
                            truncated[0] = true;
                            return FileVisitResult.TERMINATE;
                        }
                        files.add(file);
                        return FileVisitResult.CONTINUE;
                    }

                    @Override
                    public FileVisitResult visitFileFailed(Path file, IOException exc) {
                        return FileVisitResult.CONTINUE;
                    }
                });
            } catch (IOException ignored) {
                // 单个根不可读不影响其它根
            }
            if (truncated[0]) break;
        }
        files.sort(Comparator.comparing(Path::toString));
        return new Result(List.copyOf(files), truncated[0]);
    }

    private static boolean isSkippedDirectory(Path dir) {
        Path name = dir.getFileName();
        if (name == null) return false;
        String text = name.toString();
        if (text.startsWith(".")) return true;
        return SKIPPED_DIRS.contains(text.toLowerCase(Locale.ROOT));
    }

    private static boolean isMortiseFile(Path file) {
        Path name = file.getFileName();
        if (name == null) return false;
        String text = name.toString();
        int dot = text.lastIndexOf('.');
        if (dot < 0 || dot + 1 >= text.length()) return false;
        return EXTENSIONS.contains(text.substring(dot + 1).toLowerCase(Locale.ROOT));
    }
}
