/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;

// 本地重命名的文本变换：当前文件、局部作用域过滤
public final class MortiseRenameTest extends BasePlatformTestCase {

    public void testRenamesTypeAndUsages() {
        String text = String.join("\n",
                "class Widget {",
                "}",
                "",
                "s32 main() {",
                "    Widget w = null;",
                "    return 0;",
                "}",
                "");
        int target = text.indexOf("class Widget") + "class ".length();
        String renamed = MortiseRename.rename(text, "App.mortise", "Widget", target, "Thing");
        assertTrue("声明应改名：\n" + renamed, renamed.contains("class Thing"));
        assertTrue("用法应改名：\n" + renamed, renamed.contains("Thing w"));
        assertFalse("不应残留 Widget：\n" + renamed, renamed.contains("Widget"));
    }

    public void testLibrarySymbolIsNotRenamedLocally() {
        String library = String.join("\n",
                "package lib;",
                "library namespace types;",
                "",
                "class Widget {",
                "}",
                "");
        int offset = library.indexOf("Widget");
        assertFalse("库单元类型跨文件引用，本地重命名应拒绝",
                MortiseRename.safe(library, "Types.mortise", "Widget", offset));
    }

    public void testLocalSymbolIsSafe() {
        String source = "class Widget {\n}\n";
        assertTrue("非库单元类型可在本文件安全重命名",
                MortiseRename.safe(source, "App.mortise", "Widget", source.indexOf("Widget")));
    }

    public void testLocalVariableScopeIsRespected() {
        String text = String.join("\n",
                "s32 one() {",
                "    s32 value = 1;",
                "    return value;",
                "}",
                "",
                "s32 two() {",
                "    s32 value = 2;",
                "    return value;",
                "}",
                "");
        int target = text.indexOf("s32 value = 1") + "s32 ".length();
        String renamed = MortiseRename.rename(text, "App.mortise", "value", target, "renamed");
        assertTrue("one 里应改名：\n" + renamed, renamed.contains("s32 renamed = 1;"));
        assertTrue("one 里的使用应改名：\n" + renamed, renamed.contains("return renamed;"));
        assertTrue("two 里的同名变量不应被改：\n" + renamed, renamed.contains("s32 value = 2;"));
    }
}
