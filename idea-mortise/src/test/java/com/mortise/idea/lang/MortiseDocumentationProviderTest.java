/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

// 快速文档：LSP 关闭时关键字与当前文件声明有内容；上下文关键字作标识符时不显示关键字文档
public final class MortiseDocumentationProviderTest extends BasePlatformTestCase {

    private boolean lspEnabled;
    private final MortiseDocumentationProvider provider = new MortiseDocumentationProvider();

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

    public void testKeywordDoc() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, "class Foo {\n}\n");
        PsiElement element = file.findElementAt(0);
        String doc = provider.generateDoc(element, null);
        assertNotNull("关键字 class 应有文档", doc);
        assertTrue("文档应含中文名「类」：" + doc, doc.contains("类"));
        assertTrue("文档应含规范出处：" + doc, doc.contains("§7"));
    }

    public void testClassSymbolDoc() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, "class Foo {\n}\n");
        PsiElement element = file.findElementAt(file.getText().indexOf("Foo"));
        String doc = provider.generateDoc(element, null);
        assertNotNull("类 Foo 应有文档", doc);
        assertTrue("文档应含 Foo：" + doc, doc.contains("Foo"));
        assertTrue("文档应标明类别：" + doc, doc.contains("类"));
    }

    public void testMethodSymbolDoc() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE,
                "class Foo {\n    public s32 add(s32 a, s32 b) { return a + b; }\n}\n");
        PsiElement element = file.findElementAt(file.getText().indexOf("add"));
        String doc = provider.generateDoc(element, null);
        assertNotNull("方法 add 应有文档", doc);
        assertTrue("文档应含方法名：" + doc, doc.contains("add"));
        assertTrue("文档应标明方法：" + doc, doc.contains("方法"));
    }

    public void testContextualWordAsIdentifierSkipsKeywordDoc() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, "s32 from = 1;\n");
        PsiElement element = file.findElementAt(file.getText().indexOf("from"));
        String doc = provider.generateDoc(element, null);
        if (doc != null) {
            assertFalse("from 作变量时不应显示上下文关键字文档：" + doc, doc.contains("来源转换"));
        }
    }

    public void testUnknownIdentifierHasNoDoc() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() {\n    return missing;\n}\n");
        PsiElement element = file.findElementAt(file.getText().indexOf("missing"));
        assertNull("未声明标识符不应生成文档", provider.generateDoc(element, null));
    }
}
