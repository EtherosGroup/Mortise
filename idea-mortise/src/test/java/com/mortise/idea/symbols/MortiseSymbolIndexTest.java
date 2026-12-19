/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.settings.MortiseSettings;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

// 符号索引：工程库单元与标准库都要能扫到，只把可 import 的顶层声明放进候选
//
// 这是「输入 Ma 能搜到 Map」的数据层，补全只是把索引内容按前缀筛出来
public final class MortiseSymbolIndexTest extends BasePlatformTestCase {

    private Path stdlib;
    private String previousStdlib;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        stdlib = MortiseSymbolsTestSupport.createStdlib();
        MortiseSettings settings = MortiseSettings.getInstance();
        previousStdlib = settings.stdlibPath();
        settings.setStdlibPath(stdlib.toString());
        settings.notifyChanged();
    }

    @Override
    protected void tearDown() throws Exception {
        try {
            MortiseSettings settings = MortiseSettings.getInstance();
            settings.setStdlibPath(previousStdlib);
            settings.notifyChanged();
        } finally {
            MortiseSymbolsTestSupport.deleteRecursively(stdlib);
            super.tearDown();
        }
    }

    public void testStdlibSymbolsAreIndexed() {
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(getProject()).snapshot();
        assertTrue("标准库 Map 未进索引：" + names(snapshot.stdlibSymbols()),
                contains(snapshot.stdlibSymbols(), "Map"));
        assertTrue("标准库 IntHashMap 未进索引", contains(snapshot.stdlibSymbols(), "IntHashMap"));
        MortiseSymbol map = find(snapshot.stdlibSymbols(), "Map");
        assertNotNull(map);
        assertEquals(MortiseSymbol.Origin.STDLIB, map.origin());
        assertEquals("demo.util.map", map.unitPath());
        assertEquals(MortiseSymbol.Kind.CLASS, map.kind());
    }

    public void testProjectLibrarySymbolsAreIndexed() {
        myFixture.addFileToProject("lib/util.mortise", String.join("\n",
                "package demo.lib;",
                "",
                "library namespace util;",
                "",
                "public class Widget2 {",
                "    public s32 size() { return 1; }",
                "}",
                "",
                "public s32 twice(s32 x) { return x * 2; }",
                ""));
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(getProject()).snapshot();
        assertTrue("工程库单元的类型未进索引：" + names(snapshot.projectSymbols()),
                contains(snapshot.projectSymbols(), "Widget2"));
        assertTrue("工程库单元的函数未进索引", contains(snapshot.projectSymbols(), "twice"));
        MortiseSymbol widget = find(snapshot.projectSymbols(), "Widget2");
        assertNotNull(widget);
        assertEquals(MortiseSymbol.Origin.PROJECT, widget.origin());
        assertEquals("demo.lib.util", widget.unitPath());
    }

    public void testNonLibraryFileSymbolsAreNotCrossFileCandidates() {
        myFixture.addFileToProject("app/program.mortise", String.join("\n",
                "package demo.app;",
                "",
                "s32 helper(s32 x) { return x; }",
                ""));
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(getProject()).snapshot();
        assertFalse("非库单元（没有 library namespace）的顶层函数不应跨文件补全",
                contains(snapshot.projectSymbols(), "helper"));
    }

    public void testStdlibSettingChangeRebuildsIndex() throws IOException {
        MortiseSymbolIndex index = MortiseSymbolIndex.getInstance(getProject());
        assertTrue(contains(index.snapshot().stdlibSymbols(), "Map"));

        Path replacement = Files.createTempDirectory("mortise-test-stdlib2-");
        try {
            Files.writeString(replacement.resolve("unique.mortise"), String.join("\n",
                    "package demo.only;",
                    "",
                    "library namespace unique;",
                    "",
                    "public class UniqueThing {",
                    "}",
                    ""), StandardCharsets.UTF_8);
            MortiseSettings settings = MortiseSettings.getInstance();
            settings.setStdlibPath(replacement.toString());
            settings.notifyChanged();
            MortiseSymbolIndex.Snapshot rebuilt = index.snapshot();
            assertTrue("换标准库后新符号未出现：" + names(rebuilt.stdlibSymbols()),
                    contains(rebuilt.stdlibSymbols(), "UniqueThing"));
            assertFalse("换标准库后旧符号仍在", contains(rebuilt.stdlibSymbols(), "Map"));
        } finally {
            MortiseSymbolsTestSupport.deleteRecursively(replacement);
        }
    }

    // ---------- 断言辅助 ----------

    private static boolean contains(List<MortiseSymbol> symbols, String name) {
        return find(symbols, name) != null;
    }

    private static MortiseSymbol find(List<MortiseSymbol> symbols, String name) {
        for (MortiseSymbol symbol : symbols) {
            if (symbol.name().equals(name)) return symbol;
        }
        return null;
    }

    private static String names(List<MortiseSymbol> symbols) {
        StringBuilder builder = new StringBuilder();
        for (MortiseSymbol symbol : symbols) {
            if (builder.length() > 0) builder.append(", ");
            builder.append(symbol.name());
            if (builder.length() > 400) {
                builder.append(" …");
                break;
            }
        }
        return builder.toString();
    }
}
