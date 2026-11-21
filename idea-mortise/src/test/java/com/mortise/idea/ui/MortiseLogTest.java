/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

/** 「Mortise」输出面板的行缓冲：追加、上限、监听、清空 */
public final class MortiseLogTest extends BasePlatformTestCase {

    public void testAppendAndSnapshot() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.clear();
        log.info("hello");
        log.warn("careful");
        log.error("boom");
        List<String> lines = log.snapshot();
        assertEquals(3, lines.size());
        assertTrue(lines.get(0).contains("INFO") && lines.get(0).contains("hello"));
        assertTrue(lines.get(1).contains("WARN"));
        assertTrue(lines.get(2).contains("ERROR"));
        /* 每行带时间前缀 */
        assertTrue("应有时间前缀：" + lines.get(0), lines.get(0).matches("^\\d{2}:\\d{2}:\\d{2}.*"));
    }

    public void testBlockWritesOneLinePerLine() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.clear();
        log.block("INFO", "a\nb\nc");
        assertEquals(3, log.snapshot().size());
    }

    public void testListenerReceivesLines() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.clear();
        List<String> received = new CopyOnWriteArrayList<>();
        MortiseLog.Listener listener = received::add;
        log.addListener(listener);
        try {
            log.info("one");
            log.info("two");
        } finally {
            log.removeListener(listener);
        }
        assertEquals(2, received.size());
        assertTrue(received.get(0).contains("one"));
    }

    public void testClearEmptiesBuffer() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.info("x");
        log.clear();
        assertTrue(log.snapshot().isEmpty());
    }

    public void testBufferIsBounded() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.clear();
        for (int index = 0; index < 620; index++) {
            log.info("line " + index);
        }
        List<String> lines = log.snapshot();
        assertEquals("缓冲应截断到 500 行", 500, lines.size());
        assertTrue("应保留最新的行：" + lines.get(499), lines.get(499).contains("line 619"));
        log.clear();
    }

    public void testToolchainReportWritesLog() {
        MortiseLog log = MortiseLog.getInstance(getProject());
        log.clear();
        MortiseToolchainReport.writeToLog(getProject());
        /* 报告在后台线程生成，等它落盘 */
        long deadline = System.currentTimeMillis() + 10_000;
        while (System.currentTimeMillis() < deadline && log.snapshot().isEmpty()) {
            try {
                Thread.sleep(50);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                break;
            }
        }
        List<String> lines = log.snapshot();
        assertFalse("工具链报告应写进面板", lines.isEmpty());
        assertTrue("报告应含编译器行：" + lines, lines.stream().anyMatch(line -> line.contains("编译器")));
        log.clear();
    }
}
