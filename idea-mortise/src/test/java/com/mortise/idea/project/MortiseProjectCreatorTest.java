/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.project;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

// 新建项目脚手架：目录、文件内容、已存在时不覆盖
public final class MortiseProjectCreatorTest extends BasePlatformTestCase {

    public void testCreatesMainSource() throws Exception {
        Path dir = Files.createTempDirectory("mortise-project-");
        try {
            Path main = MortiseProjectCreator.create(dir);
            assertTrue("main.mortise 应存在", Files.isRegularFile(main));
            assertEquals(dir.resolve("src").resolve("main.mortise"), main);
            String text = Files.readString(main);
            assertTrue("应有 package：" + text, text.contains("package main;"));
            assertTrue("应有 stdio import：" + text, text.contains("import mortise.io.stdio::*;"));
            assertTrue("应有 main：" + text, text.contains("s32 main()"));
        } finally {
            deleteRecursively(dir);
        }
    }

    public void testDoesNotOverwriteExistingMain() throws Exception {
        Path dir = Files.createTempDirectory("mortise-project-");
        try {
            Files.createDirectories(dir.resolve("src"));
            Path main = dir.resolve("src").resolve("main.mortise");
            Files.writeString(main, "keep");
            assertThrows(IOException.class, () -> MortiseProjectCreator.create(dir));
            assertEquals("keep", Files.readString(main));
        } finally {
            deleteRecursively(dir);
        }
    }

    public void testRejectsMissingDirectory() {
        assertThrows(IOException.class, () -> MortiseProjectCreator.create(Path.of("/definitely/not/here")));
    }

    private static void deleteRecursively(Path root) throws IOException {
        if (!Files.exists(root)) return;
        try (var stream = Files.walk(root)) {
            stream.sorted(java.util.Comparator.reverseOrder()).forEach(path -> {
                try {
                    Files.deleteIfExists(path);
                } catch (IOException ignored) {
                    // 清理失败不影响断言
                }
            });
        }
    }
}
