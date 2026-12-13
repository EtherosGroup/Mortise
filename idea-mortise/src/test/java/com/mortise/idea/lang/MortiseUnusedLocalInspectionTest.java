/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.daemon.impl.HighlightInfo;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.util.List;

// 未使用局部变量 inspection：只标 VARIABLE，不标形参
public final class MortiseUnusedLocalInspectionTest extends BasePlatformTestCase {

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

    public void testUnusedLocalIsHighlighted() {
        myFixture.enableInspections(new MortiseUnusedLocalInspection());
        String text = String.join("\n",
                "s32 main() {",
                "    s32 unused = 1;",
                "    s32 used = 2;",
                "    return used;",
                "}",
                "");
        myFixture.configureByText(MortiseFileType.INSTANCE, text);
        List<HighlightInfo> highlights = myFixture.doHighlighting();
        assertTrue("应标出 unused：" + highlights,
                highlights.stream().anyMatch(info -> info.getDescription() != null
                        && info.getDescription().contains("未使用的局部变量")
                        && info.getDescription().contains("unused")));
        assertFalse("used 不应被标：" + highlights,
                highlights.stream().anyMatch(info -> info.getDescription() != null
                        && info.getDescription().contains("：used")));
    }

    public void testParameterIsNotHighlighted() {
        myFixture.enableInspections(new MortiseUnusedLocalInspection());
        String text = String.join("\n",
                "s32 helper(s32 p) {",
                "    return 0;",
                "}",
                "");
        myFixture.configureByText(MortiseFileType.INSTANCE, text);
        List<HighlightInfo> highlights = myFixture.doHighlighting();
        assertFalse("形参由签名决定，不应标未使用：" + highlights,
                highlights.stream().anyMatch(info -> info.getDescription() != null
                        && info.getDescription().contains("未使用的局部变量")));
    }
}
