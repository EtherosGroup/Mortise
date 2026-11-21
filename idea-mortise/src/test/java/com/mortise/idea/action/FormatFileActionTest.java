/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

/**
 * 本地格式化入口：内置格式化器在测试环境里能跑出规范格式
 *
 * 这条路径与 LSP 关闭时的「用 Mortise 格式化器」动作一致，只差 IDE 里的文档回写
 */
public final class FormatFileActionTest extends BasePlatformTestCase {

    public void testBundledFormatterNormalizesIndent() throws Exception {
        Path formatter = com.mortise.idea.toolchain.RuntimeInstaller.formatEntry();
        assertNotNull(formatter);
        assertTrue("内置格式化器缺失：" + formatter, Files.isRegularFile(formatter));
        Path node = com.mortise.idea.toolchain.Toolchain.nodeExecutable();
        assertNotNull("测试机应能找到 node", node);

        String unformatted = "package demo;\ns32 main() {\nreturn 0;\n}\n";
        Path temp = Files.createTempFile("mortise-format-test-", ".mortise");
        try {
            Files.writeString(temp, unformatted, StandardCharsets.UTF_8);
            String output = runFormatter(node, formatter, temp);
            assertTrue("应把 return 缩进 4 格：\n" + output, output.contains("    return 0;"));
            assertFalse("不应保留顶格的 return", output.contains("\nreturn 0;"));
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    public void testFormatterKeepsCommentsAndStrings() throws Exception {
        Path formatter = com.mortise.idea.toolchain.RuntimeInstaller.formatEntry();
        Path node = com.mortise.idea.toolchain.Toolchain.nodeExecutable();
        assertNotNull(node);
        String source = String.join("\n",
                "package demo;",
                "// 顶格行注释",
                "s32 main() {",
                "    sys::write(1, \"  字符串里的空格  \");",
                "    return 0;",
                "}",
                "");
        Path temp = Files.createTempFile("mortise-format-test-", ".mortise");
        try {
            Files.writeString(temp, source, StandardCharsets.UTF_8);
            String output = runFormatter(node, formatter, temp);
            assertTrue("行注释应保留原文：" + output, output.contains("// 顶格行注释"));
            assertTrue("字符串内容不应被改写：" + output, output.contains("\"  字符串里的空格  \""));
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    public void testFormatterHonorsLineWidthOption() throws Exception {
        Path formatter = com.mortise.idea.toolchain.RuntimeInstaller.formatEntry();
        Path node = com.mortise.idea.toolchain.Toolchain.nodeExecutable();
        assertNotNull(node);
        String source = "package demo;\n\ns32 add(s32 a, s32 b, s32 c, s32 d, s32 e) {\n    return a + b + c + d + e;\n}\n";
        Path temp = Files.createTempFile("mortise-format-test-", ".mortise");
        try {
            Files.writeString(temp, source, StandardCharsets.UTF_8);
            String wide = runFormatter(node, formatter, temp, 0);
            String narrow = runFormatter(node, formatter, temp, 40);
            assertEquals("宽度 0 时不应折行", countLines(wide), countLines(source));
            assertTrue("窄宽度应折行：" + narrow, countLines(narrow) > countLines(wide));
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    private String runFormatter(Path node, Path formatter, Path file) throws Exception {
        return runFormatter(node, formatter, file, 0);
    }

    /** 进程调用放到后台线程：平台测试禁止在 EDT 上同步执行外部进程 */
    private String runFormatter(Path node, Path formatter, Path file, int lineWidth) throws Exception {
        java.util.concurrent.atomic.AtomicReference<String> stdout = new java.util.concurrent.atomic.AtomicReference<>();
        java.util.concurrent.atomic.AtomicReference<Exception> failure = new java.util.concurrent.atomic.AtomicReference<>();
        var commandLine = new com.intellij.execution.configurations.GeneralCommandLine(
                node.toString(), formatter.toString(), "--options",
                String.format("{\"tabSize\":4,\"insertSpaces\":true,\"lineWidth\":%d,\"alignCaseValues\":false}", lineWidth),
                file.toString());
        commandLine.setCharset(StandardCharsets.UTF_8);
        com.intellij.openapi.application.ApplicationManager.getApplication()
                .executeOnPooledThread(() -> {
                    try {
                        var handler = new com.intellij.execution.process.CapturingProcessHandler(commandLine);
                        var output = handler.runProcess(20_000);
                        assertEquals("格式化器退出码：" + output.getStderr(), 0, output.getExitCode());
                        stdout.set(output.getStdout());
                    } catch (Exception e) {
                        failure.set(e);
                    }
                }).get(30, java.util.concurrent.TimeUnit.SECONDS);
        if (failure.get() != null) throw failure.get();
        return stdout.get();
    }

    private static int countLines(String text) {
        return text.split("\n").length;
    }
}
