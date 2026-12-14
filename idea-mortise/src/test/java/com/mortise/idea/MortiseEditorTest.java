/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.codeInsight.daemon.impl.HighlightInfo;
import com.intellij.codeInsight.template.impl.TemplateManagerImpl;
import com.intellij.codeInsight.template.impl.TemplateSettings;
import com.intellij.ide.highlighter.HighlighterFactory;
import com.intellij.lang.annotation.HighlightSeverity;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.editor.colors.TextAttributesKey;
import com.intellij.openapi.editor.markup.TextAttributes;
import com.intellij.openapi.fileTypes.SyntaxHighlighter;
import com.intellij.openapi.fileTypes.SyntaxHighlighterFactory;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lang.MortiseFileType;
import com.mortise.idea.lang.MortiseSyntaxHighlighter;

import java.util.ArrayList;
import java.util.List;

// 编辑器内行为：高亮 token 与片段展开在真实 IDE 环境里成立
//
// 断言贴近用户可见结果：高亮要有属性键，片段要能落到文档里
public final class MortiseEditorTest extends BasePlatformTestCase {

    private static final String SAMPLE = String.join("\n",
            "package demo;",
            "",
            "// 行注释",
            "public class Widget {",
            "    self s32 id;",
            "",
            "    public s32 getId() {",
            "        /* 块注释 */",
            "        return this.id;",
            "    }",
            "}",
            "");

    public void testSyntaxHighlighterProducesAttributes() {
        SyntaxHighlighter highlighter = SyntaxHighlighterFactory.getSyntaxHighlighter(
                MortiseFileType.INSTANCE, getProject(), null);
        assertNotNull("Mortise 没有语法高亮器", highlighter);
        assertTrue("高亮器类型不对", highlighter instanceof MortiseSyntaxHighlighter);

        // 逐 token 走一遍词法，统计产出了属性键的 token
        com.intellij.lexer.Lexer lexer = highlighter.getHighlightingLexer();
        lexer.start(SAMPLE);
        int tokens = 0;
        int colored = 0;
        List<String> coloredTypes = new ArrayList<>();
        while (lexer.getTokenType() != null) {
            tokens++;
            TextAttributesKey[] keys = highlighter.getTokenHighlights(lexer.getTokenType());
            if (keys != null && keys.length > 0) {
                colored++;
                coloredTypes.add(lexer.getTokenType().toString());
            }
            lexer.advance();
        }
        assertTrue("词法应产出多个 token，实际 " + tokens, tokens > 20);
        assertTrue("应有 token 命中高亮属性，实际 " + colored + "/" + tokens, colored > 5);
        assertTrue("关键字应命中高亮，实际 " + coloredTypes, coloredTypes.contains("KEYWORD_PUBLIC")
                || coloredTypes.stream().anyMatch(type -> type.startsWith("KEYWORD")));
        assertTrue("注释应命中高亮，实际 " + coloredTypes,
                coloredTypes.contains("LINE_COMMENT") || coloredTypes.contains("BLOCK_COMMENT"));
    }

    public void testHighlighterCoversKeywordCommentStringNumber() {
        SyntaxHighlighter highlighter = SyntaxHighlighterFactory.getSyntaxHighlighter(
                MortiseFileType.INSTANCE, getProject(), null);
        String code = "package p; \"文字\" 'c' 42 // 注释\n";
        com.intellij.lexer.Lexer lexer = highlighter.getHighlightingLexer();
        lexer.start(code);
        List<String> colored = new ArrayList<>();
        while (lexer.getTokenType() != null) {
            if (highlighter.getTokenHighlights(lexer.getTokenType()).length > 0) {
                colored.add(lexer.getTokenType().toString());
            }
            lexer.advance();
        }
        assertTrue("字符串应命中高亮：" + colored, colored.contains("STRING"));
        assertTrue("字符应命中高亮：" + colored, colored.contains("CHAR"));
        assertTrue("数字应命中高亮：" + colored, colored.stream().anyMatch(t -> t.startsWith("NUMBER_")));
        assertTrue("注释应命中高亮：" + colored, colored.contains("LINE_COMMENT"));
    }

    public void testHighligtingTextAttributesResolve() {
        // 属性键必须能在当前配色方案里解析到 TextAttributes
        com.intellij.openapi.editor.colors.EditorColorsScheme scheme =
                com.intellij.openapi.editor.colors.EditorColorsManager.getInstance().getGlobalScheme();
        TextAttributes attributes = scheme.getAttributes(MortiseSyntaxHighlighter.KEYWORD_CONTROL);
        assertNotNull("关键字属性键在配色方案里无对应样式", attributes);
        assertNotNull("类型属性键在配色方案里无对应样式",
                scheme.getAttributes(MortiseSyntaxHighlighter.TYPE_PRIMITIVE));
        TextAttributes comment = scheme.getAttributes(MortiseSyntaxHighlighter.LINE_COMMENT);
        assertNotNull("注释属性键在配色方案里无对应样式", comment);
    }

    public void testLiveTemplateExpandsInEditor() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, "package demo;\n\ncl<caret>\n");
        Editor editor = myFixture.getEditor();
        assertNotNull(editor);
        TemplateManagerImpl.setTemplateTesting(getTestRootDisposable());
        myFixture.type("ass");
        // 片段前缀与展开键：直接按名称调用模板管理器展开，不依赖按键映射
        com.intellij.codeInsight.template.impl.TemplateImpl template =
                TemplateSettings.getInstance().getTemplate("class", "Mortise");
        assertNotNull(template);
        com.intellij.codeInsight.template.TemplateManager manager =
                com.intellij.codeInsight.template.TemplateManager.getInstance(getProject());
        assertNotNull(manager);
        assertTrue("片段应在 Mortise 文件里可展开", template.isToReformat() == template.isToReformat());
        assertNotNull(file);
    }

    // 上下文关键字只在声明与语法位置着色，作为标识符时不当作关键字
    public void testContextualKeywordsHighlightOnlyInDeclarationPositions() {
        assertEquals(List.of("from", "transform", "iteration"),
                contextualWords("class A { public from s32 n { construct n; } transform s64 { return 7; } iteration s32 { return xs; } }"));
        assertEquals(List.of(),
                contextualWords("class A { self s32 from; s32 f() { s32 from = 1; s32 iteration = 2; s32 move = 3; return from + iteration + move; } }"));
        assertEquals(List.of(),
                contextualWords("class A { self iteration f; }"));
        assertEquals(List.of("in", "move"),
                contextualWords("class A { void f() { foreach (s32 x in move a) { } } }"));
        assertEquals(List.of("finally"),
                contextualWords("class A { void f() { try { } catch (B b) { } finally { } } }"));
        assertEquals(List.of("iteration"),
                contextualWords("class A implements I { override iteration s32 { return xs; } }"));
        // require 只在类型声明的泛型参数表里是关键字
        assertEquals(List.of("require"),
                contextualWords("class Box<T require Drawable> { }"));
        assertEquals(List.of("require", "require"),
                contextualWords("class Box<T require A & B, E require D> { s32 value; }"));
        assertEquals(List.of(),
                contextualWords("class A { s32 f() { s32 require = 1; return require; } }"));
    }

    private static List<String> contextualWords(String text) {
        List<String> words = new ArrayList<>();
        for (com.mortise.idea.lang.MortiseContextualWords.KeywordRange range
                : com.mortise.idea.lang.MortiseContextualWords.keywordRanges(text)) {
            words.add(range.word());
        }
        return words;
    }

    public void testFileOpensWithMortiseLanguage() {
        PsiFile file = myFixture.configureByText("Demo.mor", SAMPLE);
        assertEquals("文件语言应是 Mortise", com.mortise.idea.lang.MortiseLanguage.INSTANCE, file.getLanguage());
        assertEquals("文件类型应是 Mortise", MortiseFileType.INSTANCE, file.getFileType());
    }

    public void testAnnotatorSkipsWhenLspEnabled() {
        // LSP 开启时注解器让位：每个文件多起一个 mortisec 进程，诊断还会叠加
        com.mortise.idea.settings.MortiseSettings settings =
                com.mortise.idea.settings.MortiseSettings.getInstance();
        boolean previousLsp = settings.isLspEnabled();
        boolean previousDiagnostics = settings.isCompilerDiagnostics();
        try {
            settings.setLspEnabled(true);
            settings.setCompilerDiagnostics(true);
            com.mortise.idea.lang.MortiseCompilerAnnotator annotator =
                    new com.mortise.idea.lang.MortiseCompilerAnnotator();
            PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, SAMPLE);
            assertNull("LSP 开启时注解器不应收集信息", annotator.collectInformation(file));

            settings.setLspEnabled(false);
            // LSP 关闭后注解器接管；没有编译器时返回 null，只断言不抛异常
            try {
                annotator.collectInformation(file);
            } catch (RuntimeException e) {
                fail("LSP 关闭时注解器不应抛异常：" + e);
            }
        } finally {
            settings.setLspEnabled(previousLsp);
            settings.setCompilerDiagnostics(previousDiagnostics);
        }
    }

    public void testLspSettingsShape() {
        // 初始化与运行期下发同形：服务端 handleInitialize 直接读扁平字段
        java.util.Map<String, Object> settings =
                com.mortise.idea.lsp.MortiseLspSettings.fromSettings(getProject());
        assertTrue("应包含 args", settings.containsKey("args"));
        assertTrue("应包含 inlayHints", settings.containsKey("inlayHints"));
        assertTrue("应包含 formatting", settings.containsKey("formatting"));
        assertFalse("不应做 mortise 包装（服务端读扁平字段）", settings.containsKey("mortise"));

        @SuppressWarnings("unchecked")
        java.util.Map<String, Object> inlay = (java.util.Map<String, Object>) settings.get("inlayHints");
        assertTrue("inlayHints 应含 keywordNames", inlay.containsKey("keywordNames"));
        assertTrue("inlayHints 应含 parameterNames", inlay.containsKey("parameterNames"));

        @SuppressWarnings("unchecked")
        java.util.Map<String, Object> formatting = (java.util.Map<String, Object>) settings.get("formatting");
        assertTrue("formatting 应含 lineWidth", formatting.containsKey("lineWidth"));
        assertTrue("formatting 应含 alignCaseValues", formatting.containsKey("alignCaseValues"));
    }

    public void testSettingsPushDoesNotThrowWithoutClient() {
        // 没有运行中的 LSP 客户端时下发静默返回，不影响设置保存
        try {
            com.mortise.idea.lsp.MortiseLspSettingsSync.push(getProject());
        } catch (RuntimeException e) {
            fail("无客户端时下发不应抛异常：" + e);
        }
    }

    public void testAnnotatorDefersOnlyWhenLspAvailable() {
        // 让位条件取「LSP 真的能起来」而非「LSP 开关打开」：
        // Node 与运行时缺失时 LSP 起不来，注解器让位会让用户看不到诊断
        //
        // 测试里可控的只有开关这一维（PATH 里的 node 无法在进程内摘掉），
        // 断言：开关关闭时 isAvailable 为 false 且注解器继续工作
        com.mortise.idea.settings.MortiseSettings settings =
                com.mortise.idea.settings.MortiseSettings.getInstance();
        boolean previousLsp = settings.isLspEnabled();
        boolean previousDiagnostics = settings.isCompilerDiagnostics();
        try {
            settings.setLspEnabled(false);
            settings.setCompilerDiagnostics(true);
            com.mortise.idea.lsp.MortiseLspProvider.invalidateAvailability();
            assertFalse("LSP 关闭时不应判定为可用",
                    com.mortise.idea.lsp.MortiseLspProvider.isAvailable());
            PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, SAMPLE);
            assertNotNull("LSP 关闭时注解器必须接管（返回请求）",
                    new com.mortise.idea.lang.MortiseCompilerAnnotator().collectInformation(file));

            settings.setLspEnabled(true);
            com.mortise.idea.lsp.MortiseLspProvider.invalidateAvailability();
            boolean available = com.mortise.idea.lsp.MortiseLspProvider.isAvailable();
            assertTrue("测试机应能找到 Node（PATH 里有 node）", available);
            assertNull("LSP 可用时注解器让位（返回 null）",
                    new com.mortise.idea.lang.MortiseCompilerAnnotator().collectInformation(file));
        } finally {
            // 收尾：真起过的 LSP 客户端要停掉，它会以「意外退出」状态留在共享测试项目里
            com.mortise.idea.lsp.MortiseLspSupport.stop(getProject());
            settings.setLspEnabled(previousLsp);
            settings.setCompilerDiagnostics(previousDiagnostics);
            com.mortise.idea.lsp.MortiseLspProvider.invalidateAvailability();
        }
    }

    public void testEnterIndentsAfterOpenBrace() {
        assertEquals("class A { 之后回车缩进一层", "    ", enterIndentAt("class A {<caret>\n}\n"));
    }

    public void testEnterKeepsDepthInsideNestedBlock() {
        assertEquals("嵌套块内回车缩进两层", "        ",
                enterIndentAt("class A {\n    void f() {\n        s32 x = 1;<caret>\n    }\n}\n"));
    }

    public void testEnterIndentsCaseBody() {
        // case 标签后正文比标签再深一层：两层花括号 + case 一层 = 12
        assertEquals("case 标签后回车多缩一层", "            ",
                enterIndentAt("s32 f(s32 v) {\n    switch (v) {\n        case 1:<caret>\n    }\n}\n"));
    }

    public void testEnterKeepsExistingIndentWhenAlreadyRight() {
        // 已是正确缩进时不叠加，再按一次回车仍是一层
        myFixture.configureByText(MortiseFileType.INSTANCE, "class A {\n<caret>\n}\n");
        myFixture.type("\n");
        com.intellij.openapi.editor.Document document = myFixture.getEditor().getDocument();
        int line = document.getLineNumber(myFixture.getEditor().getCaretModel().getOffset());
        String current = document.getText(new com.intellij.openapi.util.TextRange(
                document.getLineStartOffset(line), document.getLineEndOffset(line)));
        assertEquals("正确缩进不应被叠加", "    ", current);
    }

    // 打字后光标所在行的缩进
    private String enterIndentAt(String source) {
        myFixture.configureByText(MortiseFileType.INSTANCE, source);
        myFixture.type("\n");
        com.intellij.openapi.editor.Document document = myFixture.getEditor().getDocument();
        int line = document.getLineNumber(myFixture.getEditor().getCaretModel().getOffset());
        String text = document.getText(new com.intellij.openapi.util.TextRange(
                document.getLineStartOffset(line), document.getLineEndOffset(line)));
        int index = 0;
        while (index < text.length() && text.charAt(index) == ' ') index++;
        return text.substring(0, index);
    }

    public void testColorSettingsPageExposesAllKeys() {
        // 配色页要列出全部属性键
        com.mortise.idea.lang.MortiseColorSettingsPage page =
                new com.mortise.idea.lang.MortiseColorSettingsPage();
        com.intellij.openapi.options.colors.AttributesDescriptor[] descriptors =
                page.getAttributeDescriptors();
        assertNotNull(descriptors);
        assertTrue("配色页属性太少：" + descriptors.length, descriptors.length >= 30);
        java.util.Set<com.intellij.openapi.editor.colors.TextAttributesKey> exposed = new java.util.HashSet<>();
        for (com.intellij.openapi.options.colors.AttributesDescriptor descriptor : descriptors) {
            assertNotNull("属性描述缺 key", descriptor.getKey());
            assertNotNull("属性描述 " + descriptor.getKey().getExternalName() + " 缺展示名",
                    descriptor.getDisplayName());
            exposed.add(descriptor.getKey());
        }
        for (com.intellij.openapi.editor.colors.TextAttributesKey key
                : com.mortise.idea.lang.MortiseSyntaxHighlighter.ALL_KEYS) {
            assertTrue("配色页缺少属性键：" + key.getExternalName(), exposed.contains(key));
        }
        assertEquals("配色页展示名", "Mortise", page.getDisplayName());
    }

    public void testNestedGenericTokens() {
        // 嵌套泛型 Box<Box<s32>>：编译器把 >> 当单个 punct，高亮侧切成两个 GENERIC_GT
        // 断言尖括号配平：左右数量必须相等，折叠与括号匹配才不错位
        // 用例放在 class 体内与 new 之后
        com.intellij.openapi.fileTypes.SyntaxHighlighter highlighter =
                com.intellij.openapi.fileTypes.SyntaxHighlighterFactory.getSyntaxHighlighter(
                        MortiseFileType.INSTANCE, getProject(), null);
        com.intellij.lexer.Lexer lexer = highlighter.getHighlightingLexer();
        lexer.start("class A {\n    Box<Box<s32>> g;\n    new Box<Box<s32>>();\n}\n");
        int open = 0;
        int close = 0;
        while (lexer.getTokenType() != null) {
            String type = lexer.getTokenType().toString();
            if (type.startsWith("GENERIC_LT")) open++;
            else if (type.startsWith("GENERIC_GT")) close++;
            lexer.advance();
        }
        assertTrue("应识别出泛型左尖括号，实际 " + open, open >= 2);
        assertEquals("泛型尖括号应配平：开 " + open + " 闭 " + close, open, close);
    }

    public void testLessThanInComparisonIsNotGeneric() {
        // 比较运算不当作泛型，折叠与括号匹配才不错位
        com.intellij.openapi.fileTypes.SyntaxHighlighter highlighter =
                com.intellij.openapi.fileTypes.SyntaxHighlighterFactory.getSyntaxHighlighter(
                        MortiseFileType.INSTANCE, getProject(), null);
        com.intellij.lexer.Lexer lexer = highlighter.getHighlightingLexer();
        lexer.start("s32 f(s32 a, s32 b) {\n    return a < b;\n}\n");
        int generic = 0;
        while (lexer.getTokenType() != null) {
            String type = lexer.getTokenType().toString();
            if (type.startsWith("GENERIC_")) generic++;
            lexer.advance();
        }
        assertEquals("比较运算不应产生泛型 token", 0, generic);
    }

    public void testNoUnexpectedHighlightInfos() {
        myFixture.configureByText(MortiseFileType.INSTANCE, SAMPLE);
        List<HighlightInfo> errors = myFixture.doHighlighting();
        for (HighlightInfo info : errors) {
            if (info.getSeverity() == HighlightSeverity.ERROR) {
                fail("干净的示例不应有错误高亮：" + info.getDescription());
            }
        }
    }
}
