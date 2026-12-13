/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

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
        assertFalse("文档不应出现章节标注：" + doc, doc.contains("§"));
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

    public void testImportPathDocListsUnitSymbols() throws Exception {
        Path repo = locateRepo();
        if (repo == null) return;
        Path stdlib = repo.resolve("stdlib/mortise");
        if (!Files.isDirectory(stdlib)) return;
        String previous = MortiseSettings.getInstance().stdlibPath();
        try {
            MortiseSettings.getInstance().setStdlibPath(stdlib.toString());
            MortiseSettings.getInstance().notifyChanged();
            String source = "import mortise.util.map;\n\ns32 main() { return 0; }\n";
            PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, source);
            PsiElement element = file.findElementAt(source.indexOf("map"));
            String doc = provider.generateDoc(element, null);
            assertNotNull("import 路径应有文档", doc);
            assertTrue("文档应含单元路径：" + doc, doc.contains("mortise.util.map"));
            assertTrue("文档应列 Map：" + doc, doc.contains("Map"));
        } finally {
            MortiseSettings.getInstance().setStdlibPath(previous);
            MortiseSettings.getInstance().notifyChanged();
        }
    }

    private static Path locateRepo() {
        Path path = Paths.get("").toAbsolutePath();
        while (path != null) {
            if (Files.isRegularFile(path.resolve("mortise-spec.md"))) return path;
            path = path.getParent();
        }
        return null;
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
