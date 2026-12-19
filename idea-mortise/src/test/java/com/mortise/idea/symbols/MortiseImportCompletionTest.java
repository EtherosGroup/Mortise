/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.List;

// import 补全：命名空间路径与 :: 成员
public final class MortiseImportCompletionTest extends BasePlatformTestCase {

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

    public void testContextParsing() {
        String pathText = "import mortise.util.";
        MortiseImportCompletion.Context path = MortiseImportCompletion.context(pathText, pathText.length());
        assertNotNull(path);
        assertNull("路径模式没有 unitPath", path.unitPath());
        assertEquals("mortise.util.", path.prefix());

        String memberText = "import mortise.util.map::Ma";
        MortiseImportCompletion.Context member = MortiseImportCompletion.context(memberText, memberText.length());
        assertNotNull(member);
        assertEquals("mortise.util.map", member.unitPath());
        assertEquals("Ma", member.prefix());
    }

    public void testNamespaceInsertAppendsScopeOperator() {
        assertEquals("mortise.util.map::", MortiseImportCompletion.namespaceInsertion("mortise.util.map"));
    }

    public void testNamespacePaths() {
        myFixture.configureByText("App.mortise", "s32 main() { return 0; }\n");
        List<String> namespaces = MortiseImportCompletion.namespaces(getProject());
        assertTrue("应含 mortise.util.map：" + namespaces, namespaces.contains("mortise.util.map"));
    }

    public void testUnitMembers() {
        myFixture.configureByText("App.mortise", "s32 main() { return 0; }\n");
        List<MortiseSymbol> members = MortiseImportCompletion.members(getProject(), "mortise.util.map", "Ma");
        assertTrue("应含 Map：" + members.stream().map(MortiseSymbol::name).toList(),
                members.stream().anyMatch(symbol -> symbol.name().equals("Map")));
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
