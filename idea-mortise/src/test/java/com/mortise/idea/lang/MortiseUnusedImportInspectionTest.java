/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.daemon.impl.HighlightInfo;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.util.List;

// 未使用 import inspection：LSP 关闭时标出未使用的成员导入
public final class MortiseUnusedImportInspectionTest extends BasePlatformTestCase {

    private boolean lspEnabled;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        lspEnabled = MortiseSettings.getInstance().isLspEnabled();
        MortiseSettings.getInstance().setLspEnabled(false);
        MortiseLspProvider.invalidateAvailability();
    }

    @Override
    protected void tearDown() throws Exception {
        MortiseSettings.getInstance().setLspEnabled(lspEnabled);
        MortiseLspProvider.invalidateAvailability();
        super.tearDown();
    }

    public void testUnusedImportIsHighlighted() {
        myFixture.enableInspections(new MortiseUnusedImportInspection());
        String text = String.join("\n",
                "import alpha::A;",
                "import beta::B;",
                "",
                "s32 main() { A a = null; return 0; }",
                "");
        myFixture.configureByText(MortiseFileType.INSTANCE, text);
        List<HighlightInfo> highlights = myFixture.doHighlighting();
        assertTrue("应标出未使用的 B：" + highlights,
                highlights.stream().anyMatch(info -> info.getDescription() != null
                        && info.getDescription().contains("未使用的 import")
                        && info.getDescription().contains("B")));
    }

    public void testUsedImportIsNotHighlighted() {
        myFixture.enableInspections(new MortiseUnusedImportInspection());
        String text = String.join("\n",
                "import alpha::A;",
                "",
                "s32 main() { A a = null; return 0; }",
                "");
        myFixture.configureByText(MortiseFileType.INSTANCE, text);
        List<HighlightInfo> highlights = myFixture.doHighlighting();
        assertFalse("A 已被使用，不应标未使用：" + highlights,
                highlights.stream().anyMatch(info -> info.getDescription() != null
                        && info.getDescription().contains("未使用的 import")));
    }
}
