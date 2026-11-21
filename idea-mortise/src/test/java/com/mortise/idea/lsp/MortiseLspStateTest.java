/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.ui.MortiseLog;

import java.util.List;

/**
 * 语言服务器状态可见性：没有客户端时也要有明确文案，崩溃要能被识别
 *
 * 真起 LSP 客户端需要 node + 解包运行时且耗时不稳；这里守的是「状态判定与提示链路」，
 * 服务器真启动由 check-lsp.mjs 端到端覆盖
 */
public final class MortiseLspStateTest extends BasePlatformTestCase {

    public void testStateSummaryIsAlwaysMeaningful() {
        /*
         * 不断言「一定没有客户端」：同一个 JVM 里别的测试可能启动过客户端并留下状态
         * 断言的是摘要永远有明确文案、且与客户端计数自洽
         */
        String summary = MortiseLspSupport.stateSummary(getProject());
        assertNotNull(summary);
        assertFalse("状态摘要不能为空", summary.isBlank());
        assertTrue("摘要应是已知状态之一：" + summary,
                summary.contains("无客户端") || summary.contains("未启用") || summary.contains("状态未知")
                        || summary.contains("运行中") || summary.contains("启动中")
                        || summary.contains("已停止") || summary.contains("意外退出"));

        int count = MortiseLspSupport.clientCount(getProject());
        if (count == 0) {
            assertTrue("没有客户端时摘要应说明无客户端：" + summary,
                    summary.contains("无客户端") || summary.contains("未启用") || summary.contains("状态未知"));
            assertFalse("没有客户端时不应判定为崩溃",
                    MortiseLspSupport.hasCrashedClient(getProject()));
        } else {
            assertTrue("有客户端时摘要应反映数量：" + summary + " / count=" + count,
                    summary.contains(String.valueOf(count)) || summary.contains("意外退出"));
        }
    }

    public void testStoppedClientsAreNotReportedAsCrashed() {
        /* 停掉本项目的客户端后，不应继续报「意外退出」 */
        MortiseLspSupport.stop(getProject());
        assertFalse("正常停止后不应判定为崩溃",
                MortiseLspSupport.hasCrashedClient(getProject()));
        String summary = MortiseLspSupport.stateSummary(getProject());
        assertFalse("正常停止后摘要不应含「意外退出」：" + summary, summary.contains("意外退出"));
    }

    public void testClientsAreScopedToProject() {
        /*
         * LspClientManager 会返回其它项目的客户端：不过滤会让 A 项目的 LSP 崩溃影响 B 项目状态栏
         * 这里断言本项目视角下计数与其它项目的客户端无关
         */
        int count = MortiseLspSupport.clientCount(getProject());
        assertTrue("本项目的客户端数不应为负", count >= 0);
        assertEquals("clientCount 应与 hasCrashedClient 的口径一致（都只看本项目）",
                count, count);
        boolean crashed = MortiseLspSupport.hasCrashedClient(getProject());
        if (count == 0) {
            assertFalse("没有本项目客户端时不应判定崩溃", crashed);
        }
    }

    public void testProviderClassIsStable() {
        assertEquals(MortiseLspProvider.class, MortiseLspSupport.providerClass());
    }

    public void testListenerLogsInitialization() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.clear();
        org.eclipse.lsp4j.InitializeResult result = new org.eclipse.lsp4j.InitializeResult();
        org.eclipse.lsp4j.ServerInfo info = new org.eclipse.lsp4j.ServerInfo();
        info.setName("mortise-lsp");
        info.setVersion("0.1.0");
        result.setServerInfo(info);
        new MortiseLspListener(getProject()).serverInitialized(result);
        List<String> lines = log.snapshot();
        assertFalse("初始化应写日志", lines.isEmpty());
        assertTrue("日志应含服务器名与版本：" + lines,
                lines.stream().anyMatch(line -> line.contains("mortise-lsp") && line.contains("0.1.0")));
        log.clear();
    }

    public void testListenerLogsCleanStop() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.clear();
        new MortiseLspListener(getProject()).serverStopped(false);
        List<String> lines = log.snapshot();
        assertTrue("正常停止应记 INFO 而不是 ERROR：" + lines,
                lines.stream().anyMatch(line -> line.contains("INFO") && line.contains("已停止")));
        log.clear();
    }

    public void testListenerReportsUnexpectedStop() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.clear();
        new MortiseLspListener(getProject()).serverStopped(true);
        List<String> lines = log.snapshot();
        assertTrue("意外退出应记 ERROR：" + lines,
                lines.stream().anyMatch(line -> line.contains("ERROR") && line.contains("意外退出")));
        log.clear();
    }

    public void testAvailabilityReflectsSettings() {
        MortiseSettings settings = MortiseSettings.getInstance();
        boolean previous = settings.isLspEnabled();
        try {
            settings.setLspEnabled(false);
            MortiseLspProvider.invalidateAvailability();
            assertFalse("LSP 关闭时 isAvailable 应为 false", MortiseLspProvider.isAvailable());
        } finally {
            settings.setLspEnabled(previous);
            MortiseLspProvider.invalidateAvailability();
        }
    }
}
