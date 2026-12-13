/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;

// 自动重启策略：退避、上限与稳定运行后的计数清零
public final class MortiseLspRestartPolicyTest extends BasePlatformTestCase {

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        MortiseLspRestartPolicy.reset(getProject());
    }

    @Override
    protected void tearDown() throws Exception {
        MortiseLspRestartPolicy.reset(getProject());
        super.tearDown();
    }

    public void testBackoffAndCap() {
        MortiseLspRestartPolicy.onInitialized(getProject(), 1_000);
        assertEquals(500, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 2_000));
        MortiseLspRestartPolicy.onInitialized(getProject(), 3_000);
        assertEquals(1_000, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 4_000));
        MortiseLspRestartPolicy.onInitialized(getProject(), 5_000);
        assertEquals(2_000, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 6_000));
        MortiseLspRestartPolicy.onInitialized(getProject(), 7_000);
        assertEquals(-1, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 8_000));
    }

    public void testStableRunClearsCount() {
        MortiseLspRestartPolicy.onInitialized(getProject(), 1_000);
        assertEquals(500, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 2_000));
        MortiseLspRestartPolicy.onInitialized(getProject(), 3_000);
        assertEquals(1_000, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 4_000));

        /* 稳定运行超过 60 秒后再次崩溃：从头退避 */
        MortiseLspRestartPolicy.onInitialized(getProject(), 10_000);
        assertEquals(500, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 70_000));
    }

    public void testResetClearsCount() {
        MortiseLspRestartPolicy.onInitialized(getProject(), 1_000);
        assertEquals(500, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 2_000));
        MortiseLspRestartPolicy.reset(getProject());
        MortiseLspRestartPolicy.onInitialized(getProject(), 3_000);
        assertEquals(500, MortiseLspRestartPolicy.onUnexpectedStop(getProject(), 4_000));
    }
}
