/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lang.MortiseFileType;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.List;

// LSP 关闭时的成员补全：变量接收者、this、未知接收者、标准库类型
public final class MortiseMemberCompletionTest extends BasePlatformTestCase {

    private boolean lspEnabled;
    private String previousStdlib;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        lspEnabled = MortiseSettings.getInstance().isLspEnabled();
        previousStdlib = MortiseSettings.getInstance().stdlibPath();
        MortiseSettings.getInstance().setLspEnabled(false);
        Path repo = locateRepo();
        if (repo != null) {
            Path stdlib = repo.resolve("stdlib/mortise");
            if (Files.isDirectory(stdlib)) {
                MortiseSettings.getInstance().setStdlibPath(stdlib.toString());
                MortiseSettings.getInstance().notifyChanged();
            }
        }
        MortiseLspProvider.invalidateAvailability();
    }

    @Override
    protected void tearDown() throws Exception {
        MortiseSettings.getInstance().setStdlibPath(previousStdlib);
        MortiseSettings.getInstance().setLspEnabled(lspEnabled);
        MortiseSettings.getInstance().notifyChanged();
        MortiseLspProvider.invalidateAvailability();
        super.tearDown();
    }

    public void testVariableMembers() {
        String text = String.join("\n",
                "class Widget {",
                "    s32 id;",
                "    s32 getId() { return id; }",
                "}",
                "",
                "s32 main() {",
                "    Widget w = null;",
                "    w.",
                "    return 0;",
                "}",
                "");
        int caret = text.indexOf("w.") + 2;
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, text);
        List<MortiseSymbol> members = MortiseMemberCompletion.membersFor(
                getProject(), file, "w", text, caret);
        assertNotNull("w 应有成员", members);
        assertTrue("应含字段 id：" + names(members), contains(members, "id"));
        assertTrue("应含方法 getId：" + names(members), contains(members, "getId"));
        assertFalse("不应混入类型 Widget：" + names(members), contains(members, "Widget"));
    }

    public void testThisMembers() {
        String text = String.join("\n",
                "class Widget {",
                "    s32 id;",
                "    s32 getId() {",
                "        this.",
                "        return id;",
                "    }",
                "}",
                "");
        int caret = text.indexOf("this.") + 5;
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, text);
        List<MortiseSymbol> members = MortiseMemberCompletion.membersFor(
                getProject(), file, "this", text, caret);
        assertNotNull("this 应有成员", members);
        assertTrue("应含 id：" + names(members), contains(members, "id"));
        assertTrue("应含 getId：" + names(members), contains(members, "getId"));
    }

    public void testStdlibTypeMembers() {
        String text = String.join("\n",
                "import mortise.util.map::Map;",
                "",
                "s32 main() {",
                "    Map<s32, s32> m = null;",
                "    m.",
                "    return 0;",
                "}",
                "");
        int caret = text.indexOf("m.") + 2;
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, text);
        List<MortiseSymbol> members = MortiseMemberCompletion.membersFor(
                getProject(), file, "m", text, caret);
        assertNotNull("Map 应有成员", members);
        assertTrue("应含 size()：" + names(members), contains(members, "size"));
        assertTrue("应含 put()：" + names(members), contains(members, "put"));
        assertTrue("应含 containsKey()：" + names(members), contains(members, "containsKey"));
    }

    public void testUnknownReceiver() {
        String text = String.join("\n",
                "s32 main() {",
                "    missing.",
                "    return 0;",
                "}",
                "");
        int caret = text.indexOf("missing.") + "missing.".length();
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, text);
        assertNull("未知接收者不应有成员", MortiseMemberCompletion.membersFor(
                getProject(), file, "missing", text, caret));
    }

    private static Path locateRepo() {
        Path path = Paths.get("").toAbsolutePath();
        while (path != null) {
            if (Files.isRegularFile(path.resolve("mortise-spec.md"))) return path;
            path = path.getParent();
        }
        return null;
    }

    private static boolean contains(List<MortiseSymbol> symbols, String name) {
        return symbols.stream().anyMatch(symbol -> symbol.name().equals(name));
    }

    private static List<String> names(List<MortiseSymbol> symbols) {
        return symbols.stream().map(MortiseSymbol::name).toList();
    }
}
