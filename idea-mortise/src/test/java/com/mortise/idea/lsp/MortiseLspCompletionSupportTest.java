/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.symbols.MortiseSymbol;
import org.eclipse.lsp4j.CompletionItem;
import org.eclipse.lsp4j.CompletionItemKind;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

// LSP 补全项 → 自动 import 的符号匹配：只认顶层类型/函数，成员与未知名字不碰
public final class MortiseLspCompletionSupportTest extends BasePlatformTestCase {

    private String previousStdlib;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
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
            MortiseSettings.getInstance().notifyChanged();
        } finally {
            super.tearDown();
        }
    }

    public void testStdlibClassIsImportable() {
        MortiseSymbol symbol = MortiseLspCompletionSupport.importableSymbol(getProject(), item("Map", CompletionItemKind.Class));
        assertNotNull("标准库 Map 应能匹配到可 import 符号", symbol);
        assertEquals("mortise.util.map", symbol.unitPath());
        assertEquals(MortiseSymbol.Kind.CLASS, symbol.kind());
    }

    public void testMemberKindIsIgnored() {
        assertNull("方法项不应补 import",
                MortiseLspCompletionSupport.importableSymbol(getProject(), item("put", CompletionItemKind.Method)));
    }

    public void testUnknownNameIsIgnored() {
        assertNull("未知名字不应补 import",
                MortiseLspCompletionSupport.importableSymbol(getProject(), item("NotARealMortiseSymbol", CompletionItemKind.Class)));
    }

    private static CompletionItem item(String label, CompletionItemKind kind) {
        CompletionItem item = new CompletionItem();
        item.setLabel(label);
        item.setKind(kind);
        return item;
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
