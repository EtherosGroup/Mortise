/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.file.Files;
import java.nio.file.Path;

// 编译器版本：--version 输出合成一行、工具链面板里的版本行、真实 mortisec 的取值链路
public final class CompilerVersionTest extends BasePlatformTestCase {

    public void testFormatVersionJoinsLines() {
        assertEquals("mortisec 0.1.0 · abi 2 · commit abc1234 · target host x86_64 little-endian",
                CompilerRunner.formatVersion("mortisec 0.1.0\nabi 2\ncommit abc1234\n"
                        + "target host x86_64 little-endian\n"));
    }

    public void testFormatVersionToleratesBlankOutput() {
        assertNull("空输出应返回 null", CompilerRunner.formatVersion(""));
        assertNull("全是空白应返回 null", CompilerRunner.formatVersion("   \n\n  \n"));
        assertNull("null 应返回 null", CompilerRunner.formatVersion(null));
        assertEquals("单行输出不补分隔点", "mortisec 0.1.0", CompilerRunner.formatVersion("mortisec 0.1.0\n"));
    }

    public void testReportShowsCompilerVersion() {
        ToolchainStatus.Snapshot snapshot = new ToolchainStatus.Snapshot(
                new Location(Path.of("/opt/mortisec"), "设置"),
                null,
                null,
                false,
                true,
                false);
        ToolchainStatus.Runtime runtime = new ToolchainStatus.Runtime(null, "不可用");
        String report = com.mortise.idea.ui.MortiseToolchainReport.format(getProject(), snapshot, runtime,
                "0.2.0", "mortisec 0.1.0 · abi 2", false);
        assertTrue("应含编译器版本行：" + report, report.contains("编译器版本 · mortisec 0.1.0 · abi 2"));
        String unknown = com.mortise.idea.ui.MortiseToolchainReport.format(getProject(), snapshot, runtime,
                "0.2.0", null, false);
        assertTrue("无版本时标未知：" + unknown, unknown.contains("编译器版本 · 未知"));
    }

    public void testVersionFromRealCompiler() throws Exception {
        Path repo = locateRepoRoot();
        if (repo == null) {
            System.out.println("[compiler-version] 跳过：找不到仓库根");
            return;
        }
        Path compiler = repo.resolve("compiler/build/mortisec");
        if (!Files.isExecutable(compiler)) {
            System.out.println("[compiler-version] 跳过：找不到可执行的 mortisec（先 make -C compiler）");
            return;
        }
        MortiseSettings settings = MortiseSettings.getInstance();
        String previous = settings.compilerPath();
        try {
            settings.setCompilerPath(compiler.toString());
            // 版本探测在后台线程取（EDT 上同步等进程会被平台记为阻塞调用）
            String version = com.intellij.openapi.application.ApplicationManager.getApplication()
                    .executeOnPooledThread(() -> CompilerRunner.version(getProject()))
                    .get(30, java.util.concurrent.TimeUnit.SECONDS);
            assertNotNull("应取到真实编译器的版本", version);
            assertTrue("版本以 mortisec 开头：" + version, version.startsWith("mortisec "));
            assertTrue("版本应含 abi 行：" + version, version.contains("abi "));
            assertTrue("版本应含 target 行：" + version, version.contains("target "));
        } finally {
            settings.setCompilerPath(previous);
        }
    }

    private static Path locateRepoRoot() {
        Path dir = Path.of(System.getProperty("user.dir")).toAbsolutePath();
        for (int level = 0; level < 5 && dir != null; level++) {
            if (Files.isDirectory(dir.resolve("compiler"))
                    && Files.isDirectory(dir.resolve("stdlib"))
                    && Files.isDirectory(dir.resolve("idea-mortise"))) {
                return dir;
            }
            dir = dir.getParent();
        }
        return null;
    }
}
