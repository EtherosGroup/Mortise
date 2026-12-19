/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.parameterInfo.CreateParameterInfoContext;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.project.Project;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.util.List;

// 参数提示：调用识别、嵌套实参序号、签名参数解析与 IDE 内 Ctrl+P 链路
public final class MortiseParameterInfoHandlerTest extends BasePlatformTestCase {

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

    public void testCallAtFindsFunctionAndParameterIndex() {
        String text = "s32 main() { twice(1, 2); }";
        int open = text.indexOf("twice(") + 5;
        MortiseParameterInfoHandler.Call first = MortiseParameterInfoHandler.callAt(text, text.indexOf("1,") + 1);
        assertNotNull(first);
        assertEquals("twice", first.name());
        assertEquals(0, first.currentIndex());
        MortiseParameterInfoHandler.Call second = MortiseParameterInfoHandler.callAt(text, text.lastIndexOf("2") + 1);
        assertNotNull(second);
        assertEquals(1, second.currentIndex());
        assertEquals(open, second.openParen());
    }

    public void testNestedCallUsesInnermostParen() {
        String text = "s32 main() { outer(inner(1, 2), 3); }";
        MortiseParameterInfoHandler.Call inner = MortiseParameterInfoHandler.callAt(text, text.lastIndexOf("2") + 1);
        assertNotNull(inner);
        assertEquals("inner", inner.name());
        assertEquals(1, inner.currentIndex());
        MortiseParameterInfoHandler.Call outer = MortiseParameterInfoHandler.callAt(text, text.lastIndexOf("3") + 1);
        assertNotNull(outer);
        assertEquals("outer", outer.name());
        assertEquals(1, outer.currentIndex());
    }

    public void testStatementBoundaryStopsLookup() {
        String text = "s32 main() {\n    s32 x = 1;\n    return x;\n}";
        assertNull(MortiseParameterInfoHandler.callAt(text, text.indexOf("return x") + 4));
    }

    public void testControlKeywordsDoNotShowParameterInfo() {
        String text = "s32 main() { if (true) return 0; }";
        assertNull(MortiseParameterInfoHandler.callAt(text, text.indexOf("true") + 1));
    }

    public void testParseParameters() {
        assertEquals(List.of("s32 x", "s32 y"),
                MortiseParameterInfoHandler.parameters("s32 twice(s32 x, s32 y)"));
        assertEquals(List.of("Map<s32, char[]> m"),
                MortiseParameterInfoHandler.parameters("void use(Map<s32, char[]> m)"));
        assertEquals(List.of(), MortiseParameterInfoHandler.parameters("s32 zero()"));
    }

    public void testCurrentParameterIndexSkipsNestedCommas() {
        String text = "call(a, b(c, d), e)";
        int open = text.indexOf('(');
        assertEquals(0, MortiseParameterInfoHandler.currentParameterIndex(text, open, text.indexOf("a,") + 1));
        assertEquals(1, MortiseParameterInfoHandler.currentParameterIndex(text, open, text.indexOf("b(") + 2));
        assertEquals(2, MortiseParameterInfoHandler.currentParameterIndex(text, open, text.indexOf("e") + 1));
    }

    public void testHandlerRegisteredForLanguage() {
        java.util.List<com.intellij.lang.parameterInfo.ParameterInfoHandler> handlers =
                com.intellij.lang.parameterInfo.LanguageParameterInfo.INSTANCE.allForLanguageOrAny(MortiseLanguage.INSTANCE);
        boolean found = handlers.stream().anyMatch(handler -> handler instanceof MortiseParameterInfoHandler);
        assertTrue("ParameterInfoHandler 未注册到 mortise 语言：" + handlers, found);
    }

    public void testFindElementProvidesSignatures() {
        String text = "s32 twice(s32 x, s32 y) { return x + y; }\n"
                + "s32 main() { return twice(1, 2); }\n";
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, text);
        int offset = text.indexOf("1") + 1;
        FakeCreateContext context = new FakeCreateContext(getProject(), file, offset);
        MortiseParameterInfoHandler handler = new MortiseParameterInfoHandler();
        PsiElement owner = handler.findElementForParameterInfo(context);
        assertNotNull("在 twice(1 处应识别调用", owner);
        assertNotNull("应向平台提供签名", context.items);
        assertEquals(1, context.items.length);
        MortiseParameterInfoHandler.Signature signature = (MortiseParameterInfoHandler.Signature) context.items[0];
        assertEquals("s32 twice(s32 x, s32 y)", signature.text());
        assertEquals(List.of("s32 x", "s32 y"), signature.parameters());

        handler.showParameterInfo(owner, context);
        assertNotNull("应请求平台显示参数提示", context.hint);
        assertEquals("twice 当前应在第一个参数", 0, MortiseParameterInfoHandler.callAt(text, offset).currentIndex());
    }

    public void testBuiltinSignatureProvided() {
        String text = String.join("\n",
                "s32 main() {",
                "    sys::write(1, \"x\");",
                "    return 0;",
                "}",
                "");
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, text);
        int offset = text.indexOf("1, ") + 1;
        FakeCreateContext context = new FakeCreateContext(getProject(), file, offset);
        MortiseParameterInfoHandler handler = new MortiseParameterInfoHandler();
        PsiElement owner = handler.findElementForParameterInfo(context);
        assertNotNull("sys::write( 处应识别调用", owner);
        assertNotNull("应向平台提供内建签名", context.items);
        assertEquals(1, context.items.length);
        MortiseParameterInfoHandler.Signature signature = (MortiseParameterInfoHandler.Signature) context.items[0];
        assertEquals("write(s32 fd, char[] data[, s32 n]) → ssize", signature.text());
        assertTrue("首个参数应是 s32 fd：" + signature.parameters(),
                signature.parameters().get(0).startsWith("s32 fd"));
        MortiseParameterInfoHandler.Call call = MortiseParameterInfoHandler.callAt(text, offset);
        assertEquals("sys", call.namespace());
        assertEquals("write", call.name());
        assertEquals(0, call.currentIndex());
    }

    public void testBuiltinCallAtKeepsNamespace() {
        String text = "s32 main() { memory::alloc(8); }";
        MortiseParameterInfoHandler.Call call = MortiseParameterInfoHandler.callAt(text, text.indexOf("8") + 1);
        assertNotNull(call);
        assertEquals("memory", call.namespace());
        assertEquals("alloc", call.name());
        MortiseParameterInfoHandler.Call plain = MortiseParameterInfoHandler.callAt(
                "s32 main() { twice(1); }", "s32 main() { twice(1); }".indexOf("1") + 1);
        assertEquals("", plain.namespace());
    }

    private static final class FakeCreateContext implements CreateParameterInfoContext {
        private final Project project;
        private final PsiFile file;
        private final int offset;
        private Object[] items;
        private PsiElement hint;

        FakeCreateContext(Project project, PsiFile file, int offset) {
            this.project = project;
            this.file = file;
            this.offset = offset;
        }

        @Override public Project getProject() { return project; }
        @Override public PsiFile getFile() { return file; }
        @Override public int getOffset() { return offset; }
        @Override public Editor getEditor() { return null; }
        @Override public Object[] getItemsToShow() { return items; }
        @Override public void setItemsToShow(Object[] items) { this.items = items; }
        @Override public void showHint(PsiElement element, int offset, com.intellij.lang.parameterInfo.ParameterInfoHandler handler) {
            this.hint = element;
        }
        @Override public int getParameterListStart() { return 0; }
        @Override public PsiElement getHighlightedElement() { return null; }
        @Override public void setHighlightedElement(PsiElement element) { }
    }
}
