/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.util.List;

// 内建命名空间的编辑器补全：sys:: / memory:: 的成员列表与命名空间前缀
//
// LSP 关闭时由本地词表给（LSP 运行中由语言服务器给，服务端词表与本表同签名）
// 词表本身的三方对照见 MortiseBuiltinsTableTest
public final class MortiseBuiltinsTest extends BasePlatformTestCase {

    private boolean lspEnabled;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        MortiseSettings settings = MortiseSettings.getInstance();
        lspEnabled = settings.isLspEnabled();
        settings.setLspEnabled(false);
        MortiseLspProvider.invalidateAvailability();
    }

    @Override
    protected void tearDown() throws Exception {
        MortiseSettings.getInstance().setLspEnabled(lspEnabled);
        MortiseLspProvider.invalidateAvailability();
        super.tearDown();
    }

    public void testNamespaceCompletionInsertsScope() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() {\n    sy<caret>\n}\n");
        myFixture.completeBasic();
        List<String> lookups = myFixture.getLookupElementStrings();
        assertNotNull("应有补全结果", lookups);
        assertTrue("sy 应补出 sys::：" + lookups, lookups.contains("sys::"));
    }

    public void testSysMemberCompletion() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() {\n    sys::<caret>\n}\n");
        myFixture.completeBasic();
        List<String> lookups = myFixture.getLookupElementStrings();
        assertNotNull("sys:: 后应有补全结果", lookups);
        for (String name : List.of("write", "read", "out", "flush", "atomicAdd", "futexWait", "coCreate")) {
            assertTrue("sys:: 应补出 " + name + "：" + lookups, lookups.contains(name));
        }
        assertFalse("memory 的成员不应出现在 sys:: 下：" + lookups, lookups.contains("alloc"));
    }

    // 已输入成员名的一段后仍要按前缀给候选（只补候选数 > 1 的组：单候选时平台直接插入）
    public void testSysMemberCompletionWithPrefix() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() {\n    sys::atomic<caret>\n}\n");
        myFixture.completeBasic();
        List<String> lookups = myFixture.getLookupElementStrings();
        assertNotNull("sys::atomic 后应有补全结果", lookups);
        assertTrue("应补出 atomicAdd：" + lookups, lookups.contains("atomicAdd"));
        assertTrue("应补出 atomicFence：" + lookups, lookups.contains("atomicFence"));
        assertFalse("前缀 atomic 不应补出 write：" + lookups, lookups.contains("write"));
    }

    public void testMemoryMemberCompletion() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() {\n    memory::<caret>\n}\n");
        myFixture.completeBasic();
        List<String> lookups = myFixture.getLookupElementStrings();
        assertNotNull("memory:: 后应有补全结果", lookups);
        for (String name : List.of("alloc", "free", "realloc")) {
            assertTrue("memory:: 应补出 " + name + "：" + lookups, lookups.contains(name));
        }
        assertFalse("sys 的成员不应出现在 memory:: 下：" + lookups, lookups.contains("write"));
    }
}
