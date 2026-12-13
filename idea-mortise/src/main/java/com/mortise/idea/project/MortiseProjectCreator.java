/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.project;

import org.jetbrains.annotations.NotNull;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

// 新建 Mortise 项目的最小脚手架
//
// 插件没有平台级新建工程向导；这个动作在任意目录下建 src/main.mortise，再由调用方打开该目录
public final class MortiseProjectCreator {

    private MortiseProjectCreator() {
    }

    public static @NotNull String mainSource() {
        return String.join("\n",
                "package main;",
                "",
                "import mortise.io.stdio::*;",
                "",
                "s32 main() {",
                "    println(\"Hello, Mortise!\");",
                "    return 0;",
                "}",
                "");
    }

    /** 在目录下创建 src/main.mortise；已存在时抛 IOException，不覆盖 */
    public static @NotNull Path create(@NotNull Path directory) throws IOException {
        if (!Files.isDirectory(directory)) {
            throw new IOException("项目目录不存在：" + directory);
        }
        Path src = Files.createDirectories(directory.resolve("src"));
        Path main = src.resolve("main.mortise");
        if (Files.exists(main)) throw new IOException("文件已存在：" + main);
        Files.writeString(main, mainSource(), StandardCharsets.UTF_8);
        return main;
    }
}
