/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.navigation.actions.GotoDeclarationHandler;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

// 本地跳转声明：类型、字段、方法调用都定位到当前文件声明；LSP 运行中让位
public final class MortiseGotoDeclarationHandlerTest extends BasePlatformTestCase {

    private static final String SOURCE = String.join("\n",
            "class Widget {",
            "    s32 id;",
            "    s32 getId() { return id; }",
            "}",
            "",
            "s32 main() {",
            "    Widget w = null;",
            "    return w.getId();",
            "}",
            "");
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

    public void testHandlerRegistered() {
        boolean found = false;
        for (GotoDeclarationHandler handler : GotoDeclarationHandler.EP_NAME.getExtensionList()) {
            if (handler instanceof MortiseGotoDeclarationHandler) {
                found = true;
                break;
            }
        }
        assertTrue("GotoDeclarationHandler 未注册", found);
    }

    public void testTypeUsageGoesToClass() {
        PsiElement target = targetAt("Widget w = null", SOURCE.indexOf("Widget w = null"));
        assertNotNull("Widget 用法应跳到类声明", target);
        assertEquals("Widget", target.getText());
        assertEquals(SOURCE.indexOf("Widget"), target.getTextOffset());
    }

    public void testMethodCallGoesToMethod() {
        PsiElement target = targetAt("w.getId()", SOURCE.lastIndexOf("getId()"));
        assertNotNull("getId 调用应跳到方法声明", target);
        assertEquals("getId", target.getText());
    }

    public void testFieldUseGoesToField() {
        PsiElement target = targetAt("return id;", SOURCE.indexOf("return id;") + "return ".length());
        assertNotNull("id 使用应跳到字段声明", target);
        assertEquals("id", target.getText());
    }

    public void testImportPathGoesToUnitDeclaration() throws Exception {
        Path repo = locateRepo();
        if (repo == null) return;
        Path stdlib = repo.resolve("stdlib/mortise");
        if (!Files.isDirectory(stdlib)) return;
        String previous = MortiseSettings.getInstance().stdlibPath();
        try {
            MortiseSettings.getInstance().setStdlibPath(stdlib.toString());
            MortiseSettings.getInstance().notifyChanged();
            String source = "import mortise.util.map::Map;\n\ns32 main() { return 0; }\n";
            PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, source);
            int offset = source.indexOf("Map;");
            PsiElement target = new MortiseGotoDeclarationHandler().getGotoDeclarationTargets(
                    file.findElementAt(offset), offset, myFixture.getEditor())[0];
            assertNotNull("import 成员应跳到声明", target);
            assertEquals("Map", target.getText());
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

    public void testUnknownWordHasNoTarget() {
        PsiElement source = elementAt("missing");
        assertNull(new MortiseGotoDeclarationHandler().getGotoDeclarationTargets(source,
                SOURCE.indexOf("missing"), myFixture.getEditor()));
    }

    public void testKeywordHasNoTarget() {
        PsiElement source = elementAt("return");
        assertNull(new MortiseGotoDeclarationHandler().getGotoDeclarationTargets(source,
                SOURCE.indexOf("return"), myFixture.getEditor()));
    }

    private PsiElement targetAt(String needle, int offset) {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, SOURCE);
        PsiElement source = file.findElementAt(offset);
        PsiElement[] targets = new MortiseGotoDeclarationHandler()
                .getGotoDeclarationTargets(source, offset, myFixture.getEditor());
        assertNotNull("应返回跳转目标", targets);
        return targets.length == 0 ? null : targets[0];
    }

    private PsiElement elementAt(String needle) {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, SOURCE + "\n" + needle + "\n");
        int offset = file.getText().lastIndexOf(needle);
        return file.findElementAt(offset);
    }
}
