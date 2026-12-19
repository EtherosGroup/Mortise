/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.codeInsight.completion.CompletionContributor;
import com.intellij.codeInsight.completion.CompletionContributorEP;
import com.intellij.codeInsight.completion.InsertHandler;
import com.intellij.codeInsight.completion.LookupElementWithEffectiveInsertHandler;
import com.intellij.codeInsight.completion.PrioritizedLookupElement;
import com.intellij.codeInsight.lookup.LookupElement;
import com.intellij.codeInsight.lookup.LookupElementPresentation;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lang.MortiseCompletionContributor;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

// 补全候选：输入 Ma 能搜到标准库 Map，IM 能驼峰命中 IntHashMap，
// 局部变量与外层成员按光标作用域给出，跨单元符号带自动 import
//
// 断言的是 {@code MortiseSymbolCompletion.candidates}（纯函数），候选的内容与顺序
// 不依赖编辑器弹出列表；候选到 LookupElement 的映射另测
public final class MortiseCompletionCandidatesTest extends BasePlatformTestCase {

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

    // 用户故事：输入 Ma 命中标准库 Map / MapEntry / Matrix
    public void testStdlibTypesForPrefix() {
        String text = appWithTail("    Ma");
        List<MortiseSymbolCompletion.Candidate> candidates = candidates(text, "Ma");
        assertTrue("前缀 Ma 应含标准库 Map，实际：" + names(candidates), contains(candidates, "Map"));
        assertTrue("前缀 Ma 应含 Matrix，实际：" + names(candidates), contains(candidates, "Matrix"));
        MortiseSymbolCompletion.Candidate map = find(candidates, "Map");
        assertNotNull(map);
        assertEquals(MortiseSymbol.Origin.STDLIB, map.symbol().origin());
        assertEquals("demo.util.map", map.symbol().unitPath());
        assertTrue("标准库类型应附自动 import", map.autoImport());
    }

    // 驼峰：IM 命中 IntHashMap（字面前缀匹配做不到）
    public void testCamelHumpMatches() {
        String text = appWithTail("    IM");
        List<MortiseSymbolCompletion.Candidate> candidates = candidates(text, "IM");
        assertTrue("IM 应驼峰命中 IntHashMap，实际：" + names(candidates), contains(candidates, "IntHashMap"));
        assertTrue("IM 应驼峰命中 IntMap，实际：" + names(candidates), contains(candidates, "IntMap"));
    }

    // 局部变量：当前函数体内的变量按前缀出现
    public void testLocalVariablesOfEnclosingFunction() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "s32 main() {",
                "    s32 count = 0;",
                "    s32 counter = 0;",
                "    cou",
                "    return count + counter;",
                "}",
                "");
        List<MortiseSymbolCompletion.Candidate> candidates = candidates(text, "cou");
        assertTrue("局部变量 count 应在候选里，实际：" + names(candidates), contains(candidates, "count"));
        assertTrue("局部变量 counter 应在候选里，实际：" + names(candidates), contains(candidates, "counter"));
        assertFalse("本文档局部变量不需要 import", find(candidates, "count").autoImport());
    }

    // 块级作用域：块内能补出块内变量，块外补不到
    public void testBlockScopedLocalVariables() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "s32 main() {",
                "    if (true) {",
                "        s32 innerCount = 1;",
                "        inn",
                "    }",
                "    inn",
                "    return 0;",
                "}",
                "");
        int inside = text.indexOf("        inn") + "        inn".length();
        List<MortiseSymbolCompletion.Candidate> insideCandidates = MortiseSymbolCompletion.candidates(
                getProject(), text, "App.mortise", inside, "inn");
        assertTrue("块内应补出 innerCount，实际：" + names(insideCandidates),
                contains(insideCandidates, "innerCount"));

        int outside = text.lastIndexOf("    inn") + "    inn".length();
        List<MortiseSymbolCompletion.Candidate> outsideCandidates = MortiseSymbolCompletion.candidates(
                getProject(), text, "App.mortise", outside, "inn");
        assertFalse("块外不应补出 innerCount，实际：" + names(outsideCandidates),
                contains(outsideCandidates, "innerCount"));
    }

    // 作用域：其它函数里的局部变量不出现
    public void testLocalsOfOtherFunctionsAreNotOffered() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "s32 first() {",
                "    s32 alpha = 1;",
                "    return alpha;",
                "}",
                "",
                "s32 second() {",
                "    al",
                "    return 0;",
                "}",
                "");
        int caret = text.lastIndexOf("    al") + "    al".length();
        List<MortiseSymbolCompletion.Candidate> candidates = MortiseSymbolCompletion.candidates(
                getProject(), text, "App.mortise", caret, "al");
        assertFalse("别的函数里的 alpha 不应出现，实际：" + names(candidates), contains(candidates, "alpha"));
    }

    // 外层类成员：光标在类体内时可见本类的字段与方法
    public void testMembersOfEnclosingType() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "class Widget {",
                "    public s32 sizeA;",
                "    public s32 sizeB() { return 1; }",
                "",
                "    public void run() {",
                "        si",
                "    }",
                "}",
                "");
        List<MortiseSymbolCompletion.Candidate> candidates = candidates(text, "si");
        assertTrue("字段 sizeA 应在候选里，实际：" + names(candidates), contains(candidates, "sizeA"));
        assertTrue("方法 sizeB 应在候选里，实际：" + names(candidates), contains(candidates, "sizeB"));
    }

    // 工程库单元：跨文件的 public 类型可见，self（仅本文件）不可见
    public void testProjectLibraryVisibility() {
        myFixture.addFileToProject("lib/exported.mortise", String.join("\n",
                "package demo.lib;",
                "",
                "library namespace api;",
                "",
                "public class Exported {",
                "}",
                "",
                "self class Hidden {",
                "}",
                ""));
        String text = appWithTail("    Ex");
        List<MortiseSymbolCompletion.Candidate> candidates = candidates(text, "Ex");
        assertTrue("工程库单元的 public 类型应可见，实际：" + names(candidates),
                contains(candidates, "Exported"));
        assertFalse("self（仅本文件）类型不应跨文件可见", contains(candidates, "Hidden"));
    }

    // 排序：同名时本文档局部符号优先于标准库
    public void testLocalSymbolShadowsStdlib() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "s32 main() {",
                "    s32 Map = 0;",
                "    Ma",
                "    return Map;",
                "}",
                "");
        List<MortiseSymbolCompletion.Candidate> candidates = candidates(text, "Ma");
        MortiseSymbolCompletion.Candidate first = find(candidates, "Map");
        assertNotNull(first);
        assertEquals("同名应优先本文档符号", MortiseSymbol.Origin.CURRENT_FILE, first.symbol().origin());
        assertFalse("本文档符号不需要自动 import", first.autoImport());
        assertEquals("优先级应最高", candidates.get(0).symbol().name(), first.symbol().name());
    }

    // 空前缀（Ctrl+Space）：非空、含标准库符号、数量受上限约束
    public void testEmptyPrefixReturnsCandidates() {
        String text = appWithTail("    ");
        List<MortiseSymbolCompletion.Candidate> candidates = candidates(text, "");
        assertFalse("空前缀也应给出候选", candidates.isEmpty());
        assertTrue("空前缀候选应含标准库 Map", contains(candidates, "Map"));
        assertTrue("候选数量应受上限约束，实际 " + candidates.size(), candidates.size() <= 600);
    }

    // 候选到 LookupElement：图标、种类文案与自动 import handler 都接上
    public void testCandidateMapsToLookupElement() {
        String text = appWithTail("    Ma");
        List<MortiseSymbolCompletion.Candidate> candidates = candidates(text, "Ma");
        MortiseSymbolCompletion.Candidate map = find(candidates, "Map");
        assertNotNull(map);
        LookupElement element = MortiseSymbolCompletion.toLookupElement(map);
        assertEquals("Map", element.getLookupString());
        assertSame(map.symbol(), element.getObject());
        LookupElementPresentation presentation = new LookupElementPresentation();
        element.renderElement(presentation);
        assertEquals("类", presentation.getTypeText());
        assertTrue("尾部应给出所在单元：" + presentation.getTailText(),
                presentation.getTailText().contains("demo.util.map"));
        assertTrue("应包一层 PrioritizedLookupElement 以便排序", element instanceof PrioritizedLookupElement);
        assertTrue("应挂自动 import handler", element instanceof LookupElementWithEffectiveInsertHandler);
        InsertHandler<?> handler = ((LookupElementWithEffectiveInsertHandler) element).getEffectiveInsertHandler();
        assertTrue("handler 类型不对：" + handler, handler instanceof MortiseImportInsertHandler);
    }

    // 枚举常量只能限定访问，不进裸名补全
    public void testEnumConstantsAreNotOfferedAsBareNames() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "enum Color {",
                "    Red = 0,",
                "    Green = 1,",
                "}",
                "",
                "s32 main() {",
                "    Re",
                "    return 0;",
                "}",
                "");
        int caret = text.indexOf("    Re") + "    Re".length();
        List<MortiseSymbolCompletion.Candidate> candidates = MortiseSymbolCompletion.candidates(
                getProject(), text, "App.mortise", caret, "Re");
        assertFalse("枚举常量不该以裸名候选出现：" + names(candidates), contains(candidates, "Red"));
    }

    // 驼峰匹配不跨词乱配：Ma 命中 Map / IntHashMap，不命中 MutexGuard / mkdirAll
    public void testHumpMatchingIsNotTooBroad() {
        assertTrue(MortiseSymbolCompletion.matches("Ma", "Map"));
        assertTrue(MortiseSymbolCompletion.matches("Ma", "IntHashMap"));
        assertTrue(MortiseSymbolCompletion.matches("IM", "IntHashMap"));
        assertTrue(MortiseSymbolCompletion.matches("IM", "IntMap"));
        assertTrue(MortiseSymbolCompletion.matches("HMap", "IntHashMap"));
        assertTrue(MortiseSymbolCompletion.matches("ma", "Map"));
        assertFalse(MortiseSymbolCompletion.matches("Ma", "MutexGuard"));
        assertFalse(MortiseSymbolCompletion.matches("Ma", "mkdirAll"));
    }

    // 成员访问与限定访问位置不给全局符号
    public void testQualifiedPositionDetection() {
        assertTrue(MortiseSymbolCompletion.isQualifiedPosition("x.", 2));
        assertTrue(MortiseSymbolCompletion.isQualifiedPosition("mortise.util.map::", 18));
        assertTrue(MortiseSymbolCompletion.isQualifiedPosition("x .  ", 5));
        assertTrue("已输入成员名的一段也算成员位置", MortiseSymbolCompletion.isQualifiedPosition("x.fi", 4));
        assertTrue("限定名后已输入成员名的一段也算限定位置",
                MortiseSymbolCompletion.isQualifiedPosition("a::b", 4));
        assertTrue(MortiseSymbolCompletion.isQualifiedPosition("sys::wr", 7));
        assertFalse(MortiseSymbolCompletion.isQualifiedPosition("Ma", 2));
        assertFalse(MortiseSymbolCompletion.isQualifiedPosition("return x;", 8));
    }

    // 补全 contributor 注册在 mortise 语言上（plugin.xml 到 EP 链路冒烟）
    public void testContributorRegisteredForLanguage() {
        List<String> languages = new ArrayList<>();
        boolean found = false;
        for (CompletionContributorEP point : CompletionContributor.EP.getExtensionList()) {
            languages.add(point.getKey() + "→" + point.implementationClass);
            if ("mortise".equals(point.getKey())
                    && point.getInstance() instanceof MortiseCompletionContributor) {
                found = true;
            }
        }
        assertTrue("MortiseCompletionContributor 未注册到 mortise 语言，实际：" + languages, found);
    }

    // LSP 运行时的本地补全只保留局部变量与形参；字段/方法/顶层/库符号都由 LSP 给
    public void testLocalCandidatesOnlyVariablesAndParameters() {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "class Widget {",
                "    s32 field;",
                "    s32 method() {",
                "        s32 inner = 1;",
                "        return inner;",
                "    }",
                "}",
                "",
                "s32 main(s32 param) {",
                "    s32 local = 1;",
                "    ",
                "    return local + param;",
                "}",
                "");
        int caret = text.indexOf("    \n") + 4;
        List<MortiseSymbolCompletion.Candidate> local = MortiseSymbolCompletion.localCandidates(
                getProject(), text, "App.mortise", caret, "");
        assertTrue("局部变量 local 应在候选里：" + names(local), contains(local, "local"));
        assertTrue("形参 param 应在候选里：" + names(local), contains(local, "param"));
        assertFalse("类字段不应由本地补全给：" + names(local), contains(local, "field"));
        assertFalse("类方法不应由本地补全给：" + names(local), contains(local, "method"));
        assertFalse("顶层类不应由本地补全给：" + names(local), contains(local, "Widget"));
        assertFalse("标准库符号不应由本地补全给：" + names(local), contains(local, "Map"));
        for (MortiseSymbolCompletion.Candidate candidate : local) {
            assertTrue("本地候选只能是局部变量/形参：" + candidate.symbol(),
                    candidate.symbol().origin() == MortiseSymbol.Origin.CURRENT_FILE
                            && (candidate.symbol().kind() == MortiseSymbol.Kind.VARIABLE
                            || candidate.symbol().kind() == MortiseSymbol.Kind.PARAMETER));
        }
    }

    // ---------- 辅助 ----------

    // 带 Ma / IM 尾巴的主函数模板
    private static String appWithTail(String tail) {
        return String.join("\n",
                "package demo.app;",
                "",
                "s32 main() {",
                tail,
                "    return 0;",
                "}",
                "");
    }

    private List<MortiseSymbolCompletion.Candidate> candidates(String text, String prefix) {
        int caret = text.indexOf(prefix) + prefix.length();
        return MortiseSymbolCompletion.candidates(getProject(), text, "App.mortise", caret, prefix);
    }

    private static boolean contains(List<MortiseSymbolCompletion.Candidate> candidates, String name) {
        return find(candidates, name) != null;
    }

    private static MortiseSymbolCompletion.Candidate find(List<MortiseSymbolCompletion.Candidate> candidates,
                                                          String name) {
        for (MortiseSymbolCompletion.Candidate candidate : candidates) {
            if (candidate.symbol().name().equals(name)) return candidate;
        }
        return null;
    }

    private static String names(List<MortiseSymbolCompletion.Candidate> candidates) {
        List<String> names = new ArrayList<>();
        for (MortiseSymbolCompletion.Candidate candidate : candidates) names.add(candidate.symbol().name());
        return names.toString();
    }
}