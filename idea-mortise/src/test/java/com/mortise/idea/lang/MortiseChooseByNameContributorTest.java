/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.navigation.ChooseByNameContributor;
import com.intellij.navigation.NavigationItem;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.Arrays;
import java.util.List;

// 转到符号：打开文档的顶层类型/函数与标准库符号可被搜索
public final class MortiseChooseByNameContributorTest extends BasePlatformTestCase {

    private String previousStdlib;
    private boolean lspEnabled;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        lspEnabled = MortiseSettings.getInstance().isLspEnabled();
        MortiseSettings.getInstance().setLspEnabled(false);
        MortiseLspProvider.invalidateAvailability();
        previousStdlib = MortiseSettings.getInstance().stdlibPath();
        Path repo = locateRepo();
        if (repo != null) {
            Path stdlib = repo.resolve("stdlib/mortise");
            if (Files.isDirectory(stdlib)) {
                MortiseSettings.getInstance().setStdlibPath(stdlib.toString());
                MortiseSettings.getInstance().notifyChanged();
            }
        }
    }

    @Override
    protected void tearDown() throws Exception {
        try {
            MortiseSettings.getInstance().setStdlibPath(previousStdlib);
            MortiseSettings.getInstance().setLspEnabled(lspEnabled);
            MortiseSettings.getInstance().notifyChanged();
            MortiseLspProvider.invalidateAvailability();
        } finally {
            super.tearDown();
        }
    }

    public void testContributorRegistered() {
        boolean found = false;
        for (ChooseByNameContributor contributor : ChooseByNameContributor.SYMBOL_EP_NAME.getExtensionList()) {
            if (contributor instanceof MortiseChooseByNameContributor) {
                found = true;
                break;
            }
        }
        assertTrue("gotoSymbolContributor 未注册", found);
    }

    public void testOpenDocumentSymbolsAreSearchable() {
        myFixture.configureByText(MortiseFileType.INSTANCE, String.join("\n",
                "class Widget {",
                "    s32 getId() { return 0; }",
                "}",
                "",
                "s32 helper(s32 x) { return x; }",
                ""));
        MortiseChooseByNameContributor contributor = new MortiseChooseByNameContributor();
        List<String> names = Arrays.asList(contributor.getNames(getProject(), false));
        assertTrue("应能搜到 Widget：" + names, names.contains("Widget"));
        assertTrue("应能搜到 helper：" + names, names.contains("helper"));
        NavigationItem[] widgets = contributor.getItemsByName("Widget", "Widget", getProject(), false);
        assertTrue("Widget 应有导航项", widgets.length > 0);
        assertEquals("Widget", widgets[0].getName());
        assertNotNull(widgets[0].getPresentation());
    }

    public void testClassContributorOnlyListsTypes() {
        myFixture.configureByText(MortiseFileType.INSTANCE, String.join("\n",
                "class Widget {",
                "}",
                "",
                "s32 helper(s32 x) { return x; }",
                ""));
        MortiseClassContributor contributor = new MortiseClassContributor();
        List<String> names = Arrays.asList(contributor.getNames(getProject(), false));
        assertTrue("转到类应含 Widget：" + names, names.contains("Widget"));
        assertFalse("转到类不应含函数 helper：" + names, names.contains("helper"));
        NavigationItem[] items = contributor.getItemsByName("Widget", "Widget", getProject(), false);
        assertTrue("Widget 应有导航项", items.length > 0);
    }

    public void testStdlibSymbolsAreSearchable() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() { return 0; }\n");
        MortiseChooseByNameContributor contributor = new MortiseChooseByNameContributor();
        List<String> names = Arrays.asList(contributor.getNames(getProject(), false));
        assertTrue("标准库 Map 应可搜索：" + names, names.contains("Map"));
        NavigationItem[] maps = contributor.getItemsByName("Map", "Map", getProject(), false);
        assertTrue("标准库 Map 应有导航项", maps.length > 0);
    }

    private static Path locateRepo() {
        Path path = Paths.get("").toAbsolutePath();
        while (path != null) {
            if (Files.isRegularFile(path.resolve("mortise-spec.md"))) return path;
            path = path.getParent();
        }
        return null;
    }
}
