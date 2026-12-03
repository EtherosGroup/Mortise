/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;

// 自动 import 的文本变换：只在需要时插入，位置与换行符合仓库风格
//
// 断言的是 {@code MortiseImportInsertHandler.compute}（纯函数）：
// 返回值是「在哪个偏移插入什么」，写回文档是 handler 的事
public final class MortiseImportEditTest extends BasePlatformTestCase {

    public void testInsertAfterPackageWhenNoImports() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "s32 main() {",
                "    return 0;",
                "}",
                "");
        MortiseImportInsertHandler.Edit edit = compute(text, "demo.util.map", "Map");
        assertNotNull("应插入 import", edit);
        assertEquals("应插在 package 行之后", "package demo.app;\n".length(), edit.offset());
        String result = apply(text, edit);
        assertTrue("结果里应有 import：\n" + result,
                result.contains("package demo.app;\nimport demo.util.map::Map;\n"));
    }

    public void testInsertAfterLastImport() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "import mortise.io.stdio::*;",
                "import mortise.util.sort::*;",
                "",
                "s32 main() {",
                "    return 0;",
                "}",
                "");
        MortiseImportInsertHandler.Edit edit = compute(text, "demo.util.map", "Map");
        assertNotNull(edit);
        String result = apply(text, edit);
        assertTrue("新 import 应排在最后一条 import 之后：\n" + result,
                result.contains("import mortise.util.sort::*;\nimport demo.util.map::Map;\n"));
    }

    public void testNoEditWhenExactImportExists() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "import demo.util.map::Map;",
                "",
                "s32 main() {",
                "    return 0;",
                "}",
                "");
        assertNull("已有精确 import 时不应再插", compute(text, "demo.util.map", "Map"));
    }

    public void testNoEditWhenWildcardImportExists() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "import demo.util.map::*;",
                "",
                "s32 main() {",
                "    return 0;",
                "}",
                "");
        assertNull("已有通配 import 时不应再插", compute(text, "demo.util.map", "Map"));
    }

    public void testNoEditForSameUnit() {
        String text = String.join("\n",
                "package demo.util;",
                "",
                "library namespace map;",
                "",
                "s32 main() {",
                "    return 0;",
                "}",
                "");
        assertNull("同单元不需要 import", compute(text, "demo.util.map", "Map"));
    }

    // 注释里的 import 不是真语句，不挡住插入，也不作插入点
    public void testCommentImportsAreIgnored() {
        String blockComment = String.join("\n",
                "package demo.app;",
                "",
                "/*",
                "import demo.util.map::Map;",
                "*/",
                "",
                "s32 main() {",
                "    return 0;",
                "}",
                "");
        MortiseImportInsertHandler.Edit edit = compute(blockComment, "demo.util.map", "Map");
        assertNotNull("块注释里的 import 不算已导入", edit);
        String result = apply(blockComment, edit);
        assertTrue("import 应插在 package 之后：\n" + result,
                result.startsWith("package demo.app;\nimport demo.util.map::Map;\n"));

        String lineComment = String.join("\n",
                "package demo.app;",
                "",
                "// import demo.util.map::Map;",
                "",
                "s32 main() {",
                "    return 0;",
                "}",
                "");
        MortiseImportInsertHandler.Edit lineEdit = compute(lineComment, "demo.util.map", "Map");
        assertNotNull("行注释里的 import 不算已导入", lineEdit);
    }

    public void testNoEditForSymbolWithoutUnit() {
        String text = "package demo.app;\n\ns32 main() { return 0; }\n";
        assertNull("非库单元（没有 unitPath）不应插入 import", compute(text, "", "Map"));
    }

    public void testCrlfIsPreserved() {
        String text = "package demo.app;\r\n\r\ns32 main() {\r\n    return 0;\r\n}\r\n";
        MortiseImportInsertHandler.Edit edit = compute(text, "demo.util.map", "Map");
        assertNotNull(edit);
        assertTrue("CRLF 文档应插入 CRLF 换行，实际：" + edit.text(), edit.text().contains("\r\n"));
    }

    public void testInsertIntoFileWithoutPackage() {
        String text = "s32 main() {\n    return 0;\n}\n";
        MortiseImportInsertHandler.Edit edit = compute(text, "demo.util.map", "Map");
        assertNotNull(edit);
        assertEquals("没有 package 时应插在文件开头", 0, edit.offset());
        String result = apply(text, edit);
        assertTrue("import 应在文件首行：\n" + result, result.startsWith("import demo.util.map::Map;\n"));
    }

    // ---------- 辅助 ----------

    private static MortiseImportInsertHandler.Edit compute(String text, String unitPath, String name) {
        MortiseSymbol symbol = new MortiseSymbol(name, MortiseSymbol.Kind.CLASS, "", unitPath,
                packageOf(unitPath), "class " + name, MortiseSymbol.Visibility.PUBLIC,
                MortiseSymbol.Origin.STDLIB, "map.mortise", 1);
        return MortiseImportInsertHandler.compute(text, symbol);
    }

    private static String packageOf(String unitPath) {
        int dot = unitPath.lastIndexOf('.');
        return dot > 0 ? unitPath.substring(0, dot) : "";
    }

    private static String apply(String text, MortiseImportInsertHandler.Edit edit) {
        return text.substring(0, edit.offset()) + edit.text() + text.substring(edit.offset());
    }
}