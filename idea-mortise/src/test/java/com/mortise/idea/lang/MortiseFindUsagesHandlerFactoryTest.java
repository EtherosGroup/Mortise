/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.util.Collection;

// 查找引用：平台 Find Usages 能走到本地 handler，局部变量按函数体范围过滤
public final class MortiseFindUsagesHandlerFactoryTest extends BasePlatformTestCase {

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

    public void testClassUsages() {
        String source = String.join("\n",
                "class Widget {",
                "}",
                "",
                "s32 main() {",
                "    Widget w = null;",
                "    return 0;",
                "}",
                "");
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, source);
        PsiElement target = file.findElementAt(source.indexOf("class Widget") + "class ".length());
        Collection<com.intellij.usageView.UsageInfo> usages = myFixture.findUsages(target);
        assertEquals("声明 + 用法应各计一次", 2, usages.size());
    }

    public void testLibrarySymbolUsagesAcrossProject() {
        String libText = String.join("\n",
                "package lib;",
                "library namespace types;",
                "",
                "public class Widget {",
                "}",
                "");
        PsiFile lib = myFixture.addFileToProject("lib/Types.mortise", libText);
        String source = String.join("\n",
                "import lib.types::Widget;",
                "",
                "s32 main() {",
                "    Widget w = null;",
                "    return 0;",
                "}",
                "");
        myFixture.configureByText(MortiseFileType.INSTANCE, source);
        PsiElement target = lib.findElementAt(libText.indexOf("Widget"));
        Collection<com.intellij.usageView.UsageInfo> usages = myFixture.findUsages(target);
        assertTrue("库单元符号应找到工程内用法：" + usages, usages.size() >= 2);
        assertTrue("用法应来自主文件", usages.stream().anyMatch(usage ->
                usage.getFile() != null && !usage.getFile().getName().equals("Types.mortise")));
    }

    public void testLocalVariableScopeFilter() {
        String source = String.join("\n",
                "s32 one() {",
                "    s32 value = 1;",
                "    return value;",
                "}",
                "",
                "s32 two() {",
                "    s32 value = 2;",
                "    return value;",
                "}",
                "");
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, source);
        int targetOffset = source.indexOf("s32 value = 1") + "s32 ".length();
        PsiElement target = file.findElementAt(targetOffset);
        Collection<com.intellij.usageView.UsageInfo> usages = myFixture.findUsages(target);
        assertEquals("只应命中 one 里的声明与使用", 2, usages.size());
    }

    public void testCanFindUsages() {
        String source = "class Widget {\n}\n";
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, source);
        MortiseFindUsagesHandlerFactory factory = new MortiseFindUsagesHandlerFactory();
        assertTrue(factory.canFindUsages(file.findElementAt(source.indexOf("Widget"))));
        assertFalse(factory.canFindUsages(file.findElementAt(source.indexOf("class"))));
    }
}
