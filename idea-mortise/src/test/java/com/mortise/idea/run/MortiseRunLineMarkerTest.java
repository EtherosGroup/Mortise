/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.ide.fileTemplates.FileTemplate;
import com.intellij.ide.fileTemplates.FileTemplateManager;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lang.MortiseFileType;

import java.util.ArrayList;
import java.util.List;

/**
 * 入口标记与文件模板：用户实际能看到/用到的东西
 */
public final class MortiseRunLineMarkerTest extends BasePlatformTestCase {

    public void testMainFunctionHasRunMarker() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE,
                "package demo;\n\ns32 main() {\n    return 0;\n}\n");
        PsiElement mainToken = findIdentifier(file, "main");
        assertNotNull("没找到 main 标识符", mainToken);
        MortiseRunLineMarkerContributor contributor = new MortiseRunLineMarkerContributor();
        assertNotNull("main 旁应有运行标记", contributor.getInfo(mainToken));
    }

    public void testOrdinaryFunctionHasNoRunMarker() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE,
                "package demo;\n\ns32 compute() {\n    return 1;\n}\n");
        PsiElement token = findIdentifier(file, "compute");
        assertNotNull(token);
        assertNull("普通函数不应有运行标记", new MortiseRunLineMarkerContributor().getInfo(token));
    }

    public void testMainUsedAsCallHasNoRunMarker() {
        /* 调用 main() 的地方不是入口声明，不该出现运行标记 */
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE,
                "package demo;\n\ns32 entry() {\n    return main();\n}\n\ns32 main() {\n    return 0;\n}\n");
        List<PsiElement> mains = findIdentifiers(file, "main");
        assertEquals("测试用例应有两个 main 词", 2, mains.size());
        MortiseRunLineMarkerContributor contributor = new MortiseRunLineMarkerContributor();
        assertNull("调用处的 main 不应有运行标记", contributor.getInfo(mains.get(0)));
        assertNotNull("声明处的 main 应有运行标记", contributor.getInfo(mains.get(1)));
    }

    public void testFileTemplatesRegistered() {
        FileTemplateManager manager = FileTemplateManager.getInstance(getProject());
        FileTemplate program = manager.findInternalTemplate("Mortise Program");
        assertNotNull("缺少 Mortise Program 文件模板", program);
        assertTrue("程序模板应含 main", program.getText().contains("main"));
        assertTrue("模板扩展名应是 mortise", program.getExtension().contains("mortise"));

        FileTemplate plain = manager.findInternalTemplate("Mortise File");
        assertNotNull("缺少 Mortise File 文件模板", plain);
        assertTrue("文件模板应含 package", plain.getText().contains("package"));
    }

    private static PsiElement findIdentifier(PsiFile file, String text) {
        List<PsiElement> all = findIdentifiers(file, text);
        return all.isEmpty() ? null : all.get(0);
    }

    private static List<PsiElement> findIdentifiers(PsiFile file, String text) {
        List<PsiElement> found = new ArrayList<>();
        PsiElement element = file.getFirstChild();
        while (element != null) {
            if (element.getNode() != null
                    && element.getNode().getElementType() == com.mortise.idea.lang.MortiseTokenTypes.IDENTIFIER
                    && text.equals(element.getText())) {
                found.add(element);
            }
            if (element.getFirstChild() != null) {
                found.addAll(collectDeep(element, text));
            }
            element = element.getNextSibling();
        }
        return found;
    }

    private static List<PsiElement> collectDeep(PsiElement root, String text) {
        List<PsiElement> found = new ArrayList<>();
        PsiElement child = root.getFirstChild();
        while (child != null) {
            if (child.getNode() != null
                    && child.getNode().getElementType() == com.mortise.idea.lang.MortiseTokenTypes.IDENTIFIER
                    && text.equals(child.getText())) {
                found.add(child);
            }
            found.addAll(collectDeep(child, text));
            child = child.getNextSibling();
        }
        return found;
    }
}
