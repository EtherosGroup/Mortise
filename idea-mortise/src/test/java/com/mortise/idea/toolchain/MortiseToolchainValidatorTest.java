/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.nio.file.Files;
import java.nio.file.Path;

// 设置页路径校验：留空自动查找，填了必须是存在的文件/目录
public final class MortiseToolchainValidatorTest extends BasePlatformTestCase {

    public void testEmptyPathsAllowed() {
        assertNull(MortiseToolchainValidator.error("", "", ""));
        assertNull(MortiseToolchainValidator.error("  ", "  ", "  "));
    }

    public void testValidPathsPass() throws Exception {
        Path file = Files.createTempFile("mortise-validator-", ".bin");
        Path dir = Files.createTempDirectory("mortise-validator-dir-");
        try {
            assertNull(MortiseToolchainValidator.error(file.toString(), dir.toString(), file.toString()));
        } finally {
            Files.deleteIfExists(file);
            Files.deleteIfExists(dir);
        }
    }

    public void testMissingCompilerRejected() {
        String error = MortiseToolchainValidator.error("/definitely/not/here/mortisec", "", "");
        assertNotNull(error);
        assertTrue("错误应提到编译器：" + error, error.contains("编译器"));
    }

    public void testStdlibMustBeDirectory() throws Exception {
        Path file = Files.createTempFile("mortise-validator-file-", ".txt");
        try {
            String error = MortiseToolchainValidator.error("", file.toString(), "");
            assertNotNull(error);
            assertTrue("错误应提到标准库：" + error, error.contains("标准库"));
        } finally {
            Files.deleteIfExists(file);
        }
    }

    public void testNodeMissingRejected() {
        String error = MortiseToolchainValidator.error("", "", "/definitely/not/here/node");
        assertNotNull(error);
        assertTrue("错误应提到 Node：" + error, error.contains("Node"));
    }
}
