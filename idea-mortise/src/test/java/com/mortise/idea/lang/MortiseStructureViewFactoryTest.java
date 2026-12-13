/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.ide.structureView.StructureViewBuilder;
import com.intellij.ide.structureView.StructureViewTreeElement;
import com.intellij.ide.structureView.StructureViewModelBase;
import com.intellij.ide.structureView.TreeBasedStructureViewBuilder;
import com.intellij.ide.util.treeView.smartTree.TreeElement;
import com.intellij.lang.LanguageStructureViewBuilder;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.util.ArrayList;
import java.util.List;

// 结构视图：LSP 不在时用扫描结果生成大纲，类成员挂到类型下
public final class MortiseStructureViewFactoryTest extends BasePlatformTestCase {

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

    public void testFactoryRegisteredForLanguage() {
        Object factory = LanguageStructureViewBuilder.INSTANCE.forLanguage(MortiseLanguage.INSTANCE);
        assertTrue("结构视图工厂未注册：" + factory, factory instanceof MortiseStructureViewFactory);
    }

    public void testOutlineContainsTypesMembersAndFunctions() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, String.join("\n",
                "package demo;",
                "",
                "enum Color {",
                "    RED,",
                "    GREEN",
                "}",
                "",
                "class Widget {",
                "    s32 id;",
                "    s32 getId() { return id; }",
                "}",
                "",
                "s32 helper(s32 x) { return x + 1; }",
                ""));
        StructureViewBuilder builder = new MortiseStructureViewFactory().getStructureViewBuilder(file);
        assertNotNull(builder);
        assertTrue(builder instanceof TreeBasedStructureViewBuilder);
        StructureViewModelBase model = (StructureViewModelBase) ((TreeBasedStructureViewBuilder) builder)
                .createStructureViewModel(null);
        StructureViewTreeElement root = model.getRoot();
        List<String> top = names(root.getChildren());
        assertTrue("大纲应含 Color：" + top, top.contains("Color"));
        assertTrue("大纲应含 Widget：" + top, top.contains("Widget"));
        assertTrue("大纲应含 helper：" + top, top.contains("helper"));

        TreeElement widget = find(root.getChildren(), "Widget");
        assertNotNull(widget);
        List<String> members = names(widget.getChildren());
        assertTrue("Widget 下应有字段 id：" + members, members.contains("id"));
        assertTrue("Widget 下应有方法 getId：" + members, members.contains("getId"));

        TreeElement color = find(root.getChildren(), "Color");
        assertNotNull(color);
        List<String> constants = names(color.getChildren());
        assertTrue("枚举下应有 RED：" + constants, constants.contains("RED"));
        assertTrue("枚举下应有 GREEN：" + constants, constants.contains("GREEN"));
    }

    private static List<String> names(TreeElement[] elements) {
        List<String> names = new ArrayList<>();
        for (TreeElement element : elements) {
            if (element.getPresentation() != null) names.add(element.getPresentation().getPresentableText());
        }
        return names;
    }

    private static TreeElement find(TreeElement[] elements, String name) {
        for (TreeElement element : elements) {
            if (element.getPresentation() != null && name.equals(element.getPresentation().getPresentableText())) {
                return element;
            }
        }
        return null;
    }
}
