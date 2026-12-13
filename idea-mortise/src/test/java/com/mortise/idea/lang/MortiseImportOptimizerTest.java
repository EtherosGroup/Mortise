/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.command.WriteCommandAction;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.util.Computable;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

// 原生优化导入：排序 / 去重 / 注释不参与 / CRLF 保持；LSP 关闭时注册到 IDE 的 optimizeImports
public final class MortiseImportOptimizerTest extends BasePlatformTestCase {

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

    public void testSortsAndDeduplicates() {
        String text = String.join("\n",
                "package demo;",
                "",
                "import zeta::Z;",
                "import alpha::A;",
                "import alpha::A;",
                "",
                "s32 main() { A a = null; B b = null; Z z = null; return 0; }",
                "");
        String out = MortiseImportOptimizer.compute(text);
        assertNotNull("乱序且重复的 import 应产生修改", out);
        int alpha = out.indexOf("import alpha::A;");
        int zeta = out.indexOf("import zeta::Z;");
        assertTrue("alpha 应排在 zeta 之前：\n" + out, alpha >= 0 && alpha < zeta);
        assertEquals("重复 import 应只保留一条：\n" + out, 1, count(out, "import alpha::A;"));
    }

    public void testAlreadySortedIsUnchanged() {
        String text = String.join("\n",
                "package demo;",
                "",
                "import alpha::A;",
                "import zeta::Z;",
                "",
                "s32 main() { A a = null; B b = null; Z z = null; return 0; }",
                "");
        assertNull("已排序且无重复时不应产生修改", MortiseImportOptimizer.compute(text));
    }

    public void testCommentsAreNotImports() {
        String text = String.join("\n",
                "package demo;",
                "",
                "/*",
                "import zeta::Z;",
                "*/",
                "import beta::B;",
                "import alpha::A;",
                "",
                "s32 main() { A a = null; B b = null; Z z = null; return 0; }",
                "");
        String out = MortiseImportOptimizer.compute(text);
        assertNotNull(out);
        assertTrue("注释里的 import 应原样保留：\n" + out, out.contains("import zeta::Z;"));
        assertTrue("alpha 应排在 beta 之前：\n" + out,
                out.indexOf("import alpha::A;") < out.indexOf("import beta::B;"));
    }

    public void testCrlfIsPreserved() {
        String text = "package demo;\r\n\r\nimport zeta::Z;\r\nimport alpha::A;\r\n\r\ns32 main() { A a = null; B b = null; Z z = null; return 0; }\r\n";
        String out = MortiseImportOptimizer.compute(text);
        assertNotNull(out);
        assertTrue("应保留 CRLF：\n" + out, out.contains("\r\n"));
        assertFalse("不应混入单独的 LF：\n" + out, out.replace("\r\n", "").contains("\n"));
    }

    public void testRemovesUnusedMemberImport() {
        String text = String.join("\n",
                "package demo;",
                "",
                "import alpha::A;",
                "import beta::B;",
                "",
                "s32 main() { A a = null; return 0; }",
                "");
        String out = MortiseImportOptimizer.compute(text);
        assertNotNull("应删除未使用的 B 导入", out);
        assertTrue("A 仍被使用，应保留：\n" + out, out.contains("import alpha::A;"));
        assertFalse("B 未使用，应删除：\n" + out, out.contains("import beta::B;"));
    }

    public void testKeepsWildcardAndPathImports() {
        String text = String.join("\n",
                "package demo;",
                "",
                "import alpha::*;",
                "import beta;",
                "import gamma::C;",
                "",
                "s32 main() { return 0; }",
                "");
        String out = MortiseImportOptimizer.compute(text);
        assertNotNull("应删除未使用的成员 C", out);
        assertTrue("通配导入应保留：\n" + out, out.contains("import alpha::*;"));
        assertTrue("路径导入应保留：\n" + out, out.contains("import beta;"));
        assertFalse("C 未使用，应删除：\n" + out, out.contains("import gamma::C;"));
    }

    public void testUnusedRanges() {
        String text = String.join("\n",
                "import alpha::A;",
                "import beta::B;",
                "",
                "s32 main() { A a = null; return 0; }",
                "");
        var unused = MortiseImportOptimizer.unused(text);
        assertEquals("只应标出 B：" + unused, 1, unused.size());
        assertEquals("B", unused.get(0).member());
    }

    public void testSupportsWhenLspDisabled() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, "package demo;\n");
        assertTrue("LSP 关闭时本地优化导入应生效", new MortiseImportOptimizer().supports(file));
    }

    public void testOptimizeImportsIntegration() {
        String text = String.join("\n",
                "package demo;",
                "",
                "import zeta::Z;",
                "import alpha::A;",
                "",
                "s32 main() { A a = null; B b = null; Z z = null; return 0; }",
                "");
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, text);
        Document document = myFixture.getDocument(file);
        WriteCommandAction.runWriteCommandAction(getProject(), (Computable<Void>) () -> {
            new MortiseImportOptimizer().processFile(file).run();
            return null;
        });
        String out = document.getText();
        assertTrue("IDE optimizeImports 应把 alpha 排到 zeta 之前：\n" + out,
                out.indexOf("import alpha::A;") >= 0
                        && out.indexOf("import alpha::A;") < out.indexOf("import zeta::Z;"));
    }

    private static int count(String text, String needle) {
        int count = 0;
        int index = 0;
        while ((index = text.indexOf(needle, index)) >= 0) {
            count++;
            index += needle.length();
        }
        return count;
    }
}
