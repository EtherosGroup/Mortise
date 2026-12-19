/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.project;

import com.intellij.openapi.vfs.LocalFileSystem;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.nio.file.Files;
import java.nio.file.Path;

// 平台新工程生成器：生成 src/main.mortise、校验目标目录
public final class MortiseDirectoryProjectGeneratorTest extends BasePlatformTestCase {

    public void testGenerateProject() throws Exception {
        Path dir = Files.createTempDirectory("mortise-generator-");
        try {
            VirtualFile base = LocalFileSystem.getInstance().refreshAndFindFileByIoFile(dir.toFile());
            assertNotNull(base);
            com.intellij.openapi.application.ApplicationManager.getApplication().runWriteAction(() ->
                    new MortiseDirectoryProjectGenerator().generateProject(getProject(), base, null, getModule()));
            Path main = dir.resolve("src").resolve("main.mortise");
            assertTrue("应生成 src/main.mortise", Files.isRegularFile(main));
            assertTrue("内容应含 main：" + Files.readString(main), Files.readString(main).contains("s32 main()"));
        } finally {
            deleteRecursively(dir);
        }
    }

    public void testValidateRejectsFile() throws Exception {
        Path file = Files.createTempFile("mortise-generator-file-", ".txt");
        try {
            var result = new MortiseDirectoryProjectGenerator().validate(file.toString());
            assertFalse("目标文件不是目录时应拒绝", result.isOk());
        } finally {
            Files.deleteIfExists(file);
        }
    }

    public void testValidateAcceptsDirectory() throws Exception {
        Path dir = Files.createTempDirectory("mortise-generator-dir-");
        try {
            assertTrue(new MortiseDirectoryProjectGenerator().validate(dir.toString()).isOk());
        } finally {
            deleteRecursively(dir);
        }
    }

    private static void deleteRecursively(Path root) throws java.io.IOException {
        if (!Files.exists(root)) return;
        try (var stream = Files.walk(root)) {
            stream.sorted(java.util.Comparator.reverseOrder()).forEach(path -> {
                try {
                    Files.deleteIfExists(path);
                } catch (java.io.IOException ignored) {
                    // 清理失败不影响断言
                }
            });
        }
    }
}
