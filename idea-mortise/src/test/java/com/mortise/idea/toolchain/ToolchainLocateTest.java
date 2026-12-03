/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.settings.MortiseSettings;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

// 工具链定位：标准库目录容错、Node 多安装方式、版本目录排序
//
// 覆盖设置页填路径的常见情况：填仓库根、stdlib 还是 stdlib/mortise，
// Node 装在 nvm 里而 IDEA 从桌面启动时 PATH 里没有
public final class ToolchainLocateTest extends BasePlatformTestCase {

    // 标准库目录：三种写法都该落到 stdlib/mortise

    public void testStdlibAcceptsRepoRoot() throws IOException {
        Path root = fixtureRepo();
        assertEquals(root.resolve("stdlib/mortise").toString(),
                String.valueOf(ToolchainTestSupport.normalizeStdlib(root)));
    }

    public void testStdlibAcceptsStdlibDir() throws IOException {
        Path root = fixtureRepo();
        assertEquals(root.resolve("stdlib/mortise").toString(),
                String.valueOf(ToolchainTestSupport.normalizeStdlib(root.resolve("stdlib"))));
    }

    public void testStdlibAcceptsMortiseLevel() throws IOException {
        Path root = fixtureRepo();
        assertEquals(root.resolve("stdlib/mortise").toString(),
                String.valueOf(ToolchainTestSupport.normalizeStdlib(root.resolve("stdlib/mortise"))));
    }

    // 迁移前的 `.../mortise/lang` 现在只放核心库（lang/std 等 5 个），向上归一到根
    public void testStdlibUpgradesLegacyLangDir() throws IOException {
        Path root = fixtureRepo();
        assertEquals(root.resolve("stdlib/mortise").toString(),
                String.valueOf(ToolchainTestSupport.normalizeStdlib(root.resolve("stdlib").resolve("mortise").resolve("lang"))));
    }

    public void testStdlibRejectsEmptyDirectory() throws IOException {
        Path empty = Files.createTempDirectory("mortise-empty-stdlib-");
        assertNull("没有 .mortise 文件的目录不应被当成标准库",
                ToolchainTestSupport.normalizeStdlib(empty));
    }

    // 递归要有限深度：比 util/concurrent/ 还深的嵌套不把任意目录变成标准库
    public void testStdlibRejectsTooDeeplyNestedFiles() throws IOException {
        Path deep = Files.createTempDirectory("mortise-deep-stdlib-");
        Path nested = deep.resolve("a/b/c/d");
        Files.createDirectories(nested);
        Files.writeString(nested.resolve("deep.mortise"), "package a.b.c.d;\n");
        assertNull("4 层以下的 .mortise 不应让根判为标准库",
                ToolchainTestSupport.normalizeStdlib(deep));
    }

    public void testConfiguredStdlibWinsOverWorkspace() throws IOException {
        Path root = fixtureRepo();
        MortiseSettings settings = MortiseSettings.getInstance();
        String previous = settings.stdlibPath();
        try {
            // 设置里填迁移前的 lang 层，locateStdlib 也归一成新根
            settings.setStdlibPath(root.resolve("stdlib").resolve("mortise").resolve("lang").toString());
            assertEquals(root.resolve("stdlib/mortise").toString(),
                    String.valueOf(Toolchain.stdlibDir(getProject())));
        } finally {
            settings.setStdlibPath(previous);
        }
    }

    // Node：版本管理器兜底

    public void testNvmNodeFoundWithoutPathEntry() throws IOException {
        Path home = Files.createTempDirectory("mortise-nvm-home-");
        Path older = home.resolve(".nvm/versions/node/v9.11.2/bin");
        Path newer = home.resolve(".nvm/versions/node/v26.12.1/bin");
        Files.createDirectories(older);
        Files.createDirectories(newer);
        Files.createFile(older.resolve("node"));
        Files.createFile(newer.resolve("node"));

        Location location = ToolchainTestSupport.locateVersionManagerNode(home, false);
        assertNotNull("nvm 里的 node 应被发现", location);
        assertEquals("nvm", location.source());
        assertTrue("应选最新版本而非字典序最大的：v26.12.1 > v9.11.2，实际 " + location.path(),
                location.path().toString().contains("v26.12.1"));
    }

    public void testVoltaNodeFound() throws IOException {
        Path home = Files.createTempDirectory("mortise-volta-home-");
        Path bin = home.resolve(".volta/bin");
        Files.createDirectories(bin);
        Files.createFile(bin.resolve("node"));
        Location location = ToolchainTestSupport.locateVersionManagerNode(home, false);
        assertNotNull(location);
        assertEquals("volta", location.source());
    }

    public void testFnmNodeFound() throws IOException {
        Path home = Files.createTempDirectory("mortise-fnm-home-");
        Path bin = home.resolve(".fnm/node-versions/v20.11.0/installation/bin");
        Files.createDirectories(bin);
        Files.createFile(bin.resolve("node"));
        Location location = ToolchainTestSupport.locateVersionManagerNode(home, false);
        assertNotNull(location);
        assertEquals("fnm", location.source());
    }

    public void testAsdfNodeFound() throws IOException {
        Path home = Files.createTempDirectory("mortise-asdf-home-");
        Path shims = home.resolve(".asdf/shims");
        Files.createDirectories(shims);
        Files.createFile(shims.resolve("node"));
        Location location = ToolchainTestSupport.locateVersionManagerNode(home, false);
        assertNotNull(location);
        assertEquals("asdf", location.source());
    }

    public void testNoNodeInEmptyHome() throws IOException {
        Path home = Files.createTempDirectory("mortise-empty-home-");
        assertNull("空目录里不应臆造出 node", ToolchainTestSupport.locateVersionManagerNode(home, false));
    }

    public void testVersionComparisonIsNumeric() {
        assertTrue("v26.12.1 应比 v9.11.2 新",
                ToolchainTestSupport.compareVersion("v26.12.1", "v9.11.2") > 0);
        assertTrue("v24.22.1 应比 v24.9.0 新",
                ToolchainTestSupport.compareVersion("v24.22.1", "v24.9.0") > 0);
        assertEquals(0, ToolchainTestSupport.compareVersion("v26.12.1", "v26.12.1"));
        assertTrue("v20.0.0 应比 v20 新（段数不同）",
                ToolchainTestSupport.compareVersion("v20.0.0", "v20") > 0);
    }

    // ---------- 测试夹具 ----------

    // 造一个 mini 仓库：新布局 `<仓库>/stdlib/mortise/<层>/*.mortise`（标准库根下只有层目录）
    private static Path fixtureRepo() throws IOException {
        Path root = Files.createTempDirectory("mortise-repo-");
        Path lang = root.resolve("stdlib").resolve("mortise").resolve("lang");
        Files.createDirectories(lang);
        Files.writeString(lang.resolve("std.mortise"), "package mortise.lang;\nlibrary namespace std;\n");
        return root;
    }

    // 供测试直接调用的包可见入口（Toolchain 的私有方法不便暴露为 public API）
    static final class ToolchainTestSupport {
        private ToolchainTestSupport() {
        }

        static Path normalizeStdlib(Path base) {
            return Toolchain.normalizeStdlibForTest(base);
        }

        static List<String> versionManagerSources() {
            return List.of("nvm", "volta", "fnm", "asdf");
        }

        static Location locateVersionManagerNode(Path home, boolean windows) {
            return Toolchain.locateVersionManagerNodeForTest(home, windows);
        }

        static int compareVersion(String left, String right) {
            return Toolchain.compareVersionForTest(left, right);
        }
    }
}
