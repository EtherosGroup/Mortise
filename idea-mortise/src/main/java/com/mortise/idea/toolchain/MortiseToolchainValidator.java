/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.InvalidPathException;
import java.nio.file.Files;
import java.nio.file.Path;

// 设置页路径校验
//
// 留空表示自动查找；填了就必须是存在的文件/目录，避免保存后才在状态栏看到「未找到」
public final class MortiseToolchainValidator {

    private MortiseToolchainValidator() {
    }

    public static @Nullable String error(@NotNull String compilerPath,
                                        @NotNull String stdlibPath,
                                        @NotNull String nodePath) {
        String compiler = compilerPath.trim();
        if (!compiler.isEmpty()) {
            String problem = fileProblem(compiler, "编译器");
            if (problem != null) return problem;
        }
        String stdlib = stdlibPath.trim();
        if (!stdlib.isEmpty()) {
            Path path = pathOf(stdlib);
            if (path == null) return "标准库路径不合法：" + stdlib;
            if (!Files.isDirectory(path)) return "标准库路径不存在或不是目录：" + stdlib;
        }
        String node = nodePath.trim();
        if (!node.isEmpty()) {
            String problem = fileProblem(node, "Node");
            if (problem != null) return problem;
        }
        return null;
    }

    private static @Nullable String fileProblem(@NotNull String value, @NotNull String name) {
        Path path = pathOf(value);
        if (path == null) return name + "路径不合法：" + value;
        if (!Files.isRegularFile(path)) return name + "路径不存在或不是文件：" + value;
        return null;
    }

    private static @Nullable Path pathOf(@NotNull String value) {
        try {
            return Path.of(value);
        } catch (InvalidPathException e) {
            return null;
        }
    }
}
