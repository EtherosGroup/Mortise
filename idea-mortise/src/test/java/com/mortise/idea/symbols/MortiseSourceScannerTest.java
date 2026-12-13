/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.util.List;

// 声明扫描：类型 / 成员 / 枚举常量 / 形参 / 局部变量 / 权限 / 作用域区间
//
// 这些事实决定补全列表里出现什么、以什么种类出现、是否只在本作用域出现
// 扫描是容错的（用户正在敲字），不完整输入也不抛异常
public final class MortiseSourceScannerTest extends BasePlatformTestCase {

    private static final String SAMPLE = String.join("\n",
            "package demo.app;",
            "",
            "import mortise.io.stdio::*;",
            "",
            "library namespace sample;",
            "",
            "public interface Shape {",
            "    s32 area();",
            "}",
            "",
            "public enum Color {",
            "    RED,",
            "    GREEN",
            "}",
            "",
            "public abstract class Widget {",
            "    public s32 id;",
            "    private char[] name;",
            "",
            "    public Widget(s32 id) {",
            "        this.id = id;",
            "    }",
            "",
            "    public s32 getId() {",
            "        return this.id;",
            "    }",
            "",
            "    public void resize(s32 width, char[] label) {",
            "        s32 count = width;",
            "        Map<s32, char[]> map = null;",
            "        foreach (char c in label) {",
            "            count = count + 1;",
            "        }",
            "    }",
            "}",
            "",
            "public s32 helper(s32 x) {",
            "    return x + 1;",
            "}",
            "");

    public void testHeaderAndUnitPath() {
        MortiseFileScan scan = MortiseSourceScanner.scan(SAMPLE, "sample.mortise", MortiseSymbol.Origin.PROJECT);
        assertEquals("demo.app", scan.packageName());
        assertEquals("sample", scan.namespaceName());
        assertTrue("library namespace 应标记为库单元", scan.library());
        assertEquals("demo.app.sample", scan.unitPath());
    }

    public void testDeclarationKinds() {
        MortiseFileScan scan = MortiseSourceScanner.scan(SAMPLE, "sample.mortise", MortiseSymbol.Origin.PROJECT);
        assertSymbol(scan.declarations(), "Shape", MortiseSymbol.Kind.INTERFACE);
        assertSymbol(scan.declarations(), "Color", MortiseSymbol.Kind.ENUM);
        assertSymbol(scan.declarations(), "Widget", MortiseSymbol.Kind.ABSTRACT_CLASS);
        assertSymbol(scan.declarations(), "helper", MortiseSymbol.Kind.FUNCTION);
        assertSymbol(scan.declarations(), "RED", MortiseSymbol.Kind.ENUM_CONSTANT);
        assertSymbol(scan.declarations(), "GREEN", MortiseSymbol.Kind.ENUM_CONSTANT);
        // 接口方法进 members，容器是接口名
        MortiseSymbol area = find(scan.members(), "area");
        assertNotNull("接口方法 area 未扫出", area);
        assertEquals(MortiseSymbol.Kind.METHOD, area.kind());
        assertEquals("Shape", area.container());
    }

    public void testMemberKindsAndVisibility() {
        MortiseFileScan scan = MortiseSourceScanner.scan(SAMPLE, "sample.mortise", MortiseSymbol.Origin.PROJECT);
        MortiseSymbol id = find(scan.members(), "id");
        assertNotNull(id);
        assertEquals(MortiseSymbol.Kind.FIELD, id.kind());
        assertEquals("Widget", id.container());
        assertEquals("s32", id.detail());
        assertEquals(MortiseSymbol.Visibility.PUBLIC, id.visibility());

        MortiseSymbol name = find(scan.members(), "name");
        assertNotNull(name);
        assertEquals(MortiseSymbol.Visibility.NAMESPACE, name.visibility());

        MortiseSymbol constructor = find(scan.members(), "Widget");
        assertNotNull("构造器未扫出", constructor);
        assertEquals(MortiseSymbol.Kind.CONSTRUCTOR, constructor.kind());

        MortiseSymbol getId = find(scan.members(), "getId");
        assertNotNull(getId);
        assertTrue("方法签名应含形参：实际 " + getId.detail(), getId.detail().contains("getId()"));
    }

    public void testLocalVariablesAndParametersScopedToFunctionBody() {
        MortiseFileScan scan = MortiseSourceScanner.scan(SAMPLE, "sample.mortise", MortiseSymbol.Origin.PROJECT);
        int caret = SAMPLE.indexOf("count = count + 1");
        assertTrue(caret > 0);
        MortiseFileScan.Scope scope = null;
        for (MortiseFileScan.Scope candidate : scan.localScopes()) {
            if (candidate.contains(caret)) scope = candidate;
        }
        assertNotNull("光标不在任何函数体作用域内", scope);
        assertEquals("resize", scope.name());
        assertNotNull("局部变量 count 未扫出", find(scope.symbols(), "count"));
        assertNotNull("局部变量 map 未扫出", find(scope.symbols(), "map"));
        assertNotNull("形参 width 未扫出", find(scope.symbols(), "width"));
        assertNotNull("形参 label 未扫出", find(scope.symbols(), "label"));
        assertNotNull("foreach 变量 c 未扫出", find(scope.symbols(), "c"));
    }

    public void testTypeScopesCarryOffsets() {
        MortiseFileScan scan = MortiseSourceScanner.scan(SAMPLE, "sample.mortise", MortiseSymbol.Origin.PROJECT);
        int caret = SAMPLE.indexOf("count = count + 1");
        MortiseFileScan.Scope widget = null;
        for (MortiseFileScan.Scope candidate : scan.typeScopes()) {
            if (candidate.contains(caret)) widget = candidate;
        }
        assertNotNull("光标不在类体内", widget);
        assertEquals("Widget", widget.name());
    }

    // 行号从 1 起，且非行首偏移不能多加一行（方法名/字段名都不在行首）
    public void testSymbolLines() {
        MortiseFileScan scan = MortiseSourceScanner.scan(SAMPLE, "sample.mortise", MortiseSymbol.Origin.PROJECT);
        assertEquals("类声明行", lineOf(SAMPLE, "public abstract class Widget"), find(scan.declarations(), "Widget").line());
        assertEquals("方法声明行", lineOf(SAMPLE, "public s32 getId"), find(scan.members(), "getId").line());
        assertEquals("字段声明行", lineOf(SAMPLE, "public s32 id;"), find(scan.members(), "id").line());
        int caret = SAMPLE.indexOf("count = count + 1");
        MortiseFileScan.Scope scope = null;
        for (MortiseFileScan.Scope candidate : scan.localScopes()) {
            if (candidate.contains(caret)) scope = candidate;
        }
        assertNotNull(scope);
        assertEquals("局部变量声明行", lineOf(SAMPLE, "s32 count = width;"), find(scope.symbols(), "count").line());
    }

    private static int lineOf(@org.jetbrains.annotations.NotNull String text, @org.jetbrains.annotations.NotNull String needle) {
        int offset = text.indexOf(needle);
        assertTrue("测试样本缺少片段：" + needle, offset >= 0);
        return (int) text.substring(0, offset).chars().filter(ch -> ch == '\n').count() + 1;
    }

    // 回归：数组字面量初始化式里的花括号不让语句扫描提前结束
    public void testArrayLiteralInsideMethodKeepsFollowingMembersInType() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "library namespace arraylit;",
                "",
                "public class Calc {",
                "    public s32[] make() {",
                "        s32[] tmp = new s32[]{1, 2, 3};",
                "        return tmp;",
                "    }",
                "",
                "    public s32 after() {",
                "        return 7;",
                "    }",
                "}",
                "",
                "public s32 tail() { return 0; }",
                "");
        MortiseFileScan scan = MortiseSourceScanner.scan(text, "calc.mortise", MortiseSymbol.Origin.PROJECT);
        MortiseSymbol after = find(scan.members(), "after");
        assertNotNull("数组字面量之后的方法应仍是成员，实际声明：" + names(scan.declarations()), after);
        assertEquals("Calc", after.container());
        assertEquals(MortiseSymbol.Kind.METHOD, after.kind());
        assertNull("after 不应被当成顶层函数", find(scan.declarations(), "after"));
        assertNotNull("tail 应仍是顶层函数", find(scan.declarations(), "tail"));
    }

    // 嵌套块（if / while）里的局部变量只在块内可见（作用域带起止区间）
    public void testNestedBlockLocalsAreScopedToBlock() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "s32 main() {",
                "    s32 outer = 1;",
                "    if (outer > 0) {",
                "        s32 inner = 2;",
                "        outer = outer + inner;",
                "    }",
                "    return outer;",
                "}",
                "");
        MortiseFileScan scan = MortiseSourceScanner.scan(text, "main.mortise", MortiseSymbol.Origin.CURRENT_FILE);
        int insideBlock = text.indexOf("outer = outer + inner");
        MortiseFileScan.Scope blockScope = null;
        for (MortiseFileScan.Scope candidate : scan.localScopes()) {
            if (candidate.contains(insideBlock) && find(candidate.symbols(), "inner") != null) {
                blockScope = candidate;
            }
        }
        assertNotNull("块内应能查到 inner 所在作用域，实际作用域数：" + scan.localScopes().size(), blockScope);
        assertEquals("main", blockScope.name());

        int afterBlock = text.indexOf("return outer");
        for (MortiseFileScan.Scope candidate : scan.localScopes()) {
            if (!candidate.contains(afterBlock)) continue;
            assertNull("块外不应看到块内变量 inner，实际：" + names(candidate.symbols()),
                    find(candidate.symbols(), "inner"));
            assertNotNull("块外应仍能看到函数内变量 outer", find(candidate.symbols(), "outer"));
        }
    }

    public void testMalformedInputDoesNotThrow() {
        String broken = "package x;\n\nlibrary namespace y;\n\npublic class Broken {\n    public s32 open(s32 a\n";
        MortiseFileScan scan = MortiseSourceScanner.scan(broken, "broken.mortise", MortiseSymbol.Origin.CURRENT_FILE);
        assertEquals("x", scan.packageName());
        assertEquals("x.y", scan.unitPath());
        assertNotNull(find(scan.declarations(), "Broken"));
    }

    public void testNonLibraryUnitHasNoUnitPath() {
        MortiseFileScan scan = MortiseSourceScanner.scan("package demo;\n\ns32 main() { return 0; }\n",
                "main.mortise", MortiseSymbol.Origin.CURRENT_FILE);
        assertFalse(scan.library());
        assertEquals("", scan.unitPath());
        assertNull(MortiseSourceScanner.unitPathOf("package demo;\n\ns32 main() { return 0; }\n"));
    }

    // ---------- 断言辅助 ----------

    private static void assertSymbol(List<MortiseSymbol> symbols, String name, MortiseSymbol.Kind kind) {
        MortiseSymbol symbol = find(symbols, name);
        assertNotNull("未扫出符号 " + name + "（已扫出：" + names(symbols) + "）", symbol);
        assertEquals(name + " 的种类不对", kind, symbol.kind());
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
        }
        return builder.toString();
    }
}