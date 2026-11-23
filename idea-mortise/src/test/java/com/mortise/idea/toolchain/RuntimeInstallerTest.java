/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

/**
 * 随插件分发的 Node 运行时解包
 *
 * 重点盯「改了运行时源码但 IDEA 仍跑旧副本」这个坑：缓存目录名必须带**内容指纹**，
 * 版本号不变（开发期常年 0.1.0）时 `.complete` 会让新代码永远不被解压
 * （实测：部署的 server.js 是两天前的副本，之后所有修复对它无效）
 */
public final class RuntimeInstallerTest extends BasePlatformTestCase {

    /** 解包目录存在且齐备（LSP / MCP / 格式化入口都在） */
    public void testRuntimeDirContainsEntries() {
        Path dir = RuntimeInstaller.runtimeDir();
        assertTrue("运行时目录应存在：" + dir, Files.isDirectory(dir));
        assertTrue("缺 LSP 入口", Files.isRegularFile(RuntimeInstaller.lspServerEntry()));
        assertTrue("缺 MCP 入口", Files.isRegularFile(RuntimeInstaller.mcpServerEntry()));
        assertTrue("缺格式化入口", Files.isRegularFile(RuntimeInstaller.formatEntry()));
    }

    /** 缓存目录名 = 插件版本 + '-' + 12 位十六进制内容指纹 */
    public void testCacheDirNameCarriesContentStamp() throws Exception {
        Path dir = RuntimeInstaller.runtimeDir();
        String name = dir.getFileName().toString();
        int dash = name.lastIndexOf('-');
        assertTrue("缓存目录名应含版本与指纹分隔符：" + name, dash > 0);
        String stamp = name.substring(dash + 1);
        assertEquals("指纹应为 12 位十六进制：" + stamp, 12, stamp.length());
        assertTrue("指纹应全为小写十六进制：" + stamp, stamp.matches("[0-9a-f]{12}"));
        /* 标记文件内容必须等于目录名里的指纹（不一致说明是旧格式缓存） */
        Path marker = dir.resolve(".complete");
        assertTrue("缺 .complete 标记", Files.isRegularFile(marker));
        assertEquals("标记内容应与目录名指纹一致",
                stamp, Files.readString(marker, StandardCharsets.UTF_8).trim());
    }

    /** 重复调用返回同一目录（解包结果被缓存，不重复解压） */
    public void testRuntimeDirIsStable() {
        assertEquals(RuntimeInstaller.runtimeDir(), RuntimeInstaller.runtimeDir());
    }
}
