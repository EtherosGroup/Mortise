/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.completion.CompletionContributor;
import com.intellij.codeInsight.completion.CompletionParameters;
import com.intellij.codeInsight.completion.CompletionProvider;
import com.intellij.codeInsight.completion.CompletionResultSet;
import com.intellij.codeInsight.completion.CompletionType;
import com.intellij.codeInsight.lookup.LookupElementBuilder;
import com.intellij.openapi.project.DumbAware;
import com.intellij.openapi.project.Project;
import com.intellij.patterns.PlatformPatterns;
import com.intellij.psi.PsiFile;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.intellij.psi.tree.IElementType;
import com.intellij.util.ProcessingContext;
import com.mortise.idea.symbols.MortiseSymbolCompletion;
import org.jetbrains.annotations.NotNull;

import java.util.LinkedHashSet;
import java.util.Set;

// 补全：关键字、上下文关键字、基础类型、内置常量、文档内标识符与符号
//
// 符号来自 MortiseSymbolCompletion：当前文件作用域（局部变量/形参/外层类成员）、工程库单元、标准库
// 关键字与类型来自 MortiseKeywords（与 keywords.js 一致），文档内标识符保底
// 注释、字符串、字符、数字内不补全
public final class MortiseCompletionContributor extends CompletionContributor implements DumbAware {

    public MortiseCompletionContributor() {
        extend(CompletionType.BASIC, PlatformPatterns.psiElement(), new CompletionProvider<>() {
            @Override
            protected void addCompletions(@NotNull CompletionParameters parameters,
                                          @NotNull ProcessingContext context,
                                          @NotNull CompletionResultSet result) {
                fill(parameters, result);
            }
        });
    }

    private static void fill(@NotNull CompletionParameters parameters, @NotNull CompletionResultSet result) {
        PsiFile file = parameters.getOriginalFile();
        if (file.getFileType() != MortiseFileType.INSTANCE) {
            return;
        }
        if (isLiteralPosition(parameters)) {
            return;
        }
        String text = file.getText();
        int offset = parameters.getOffset();
        Project project = file.getProject();
        /* import 路径与成员：LSP 运行时由服务器补，LSP 不在时本地按 unitPath 补
         * 放在成员补全之前：import 行里的 pkg.ns::Member 同样以限定符结尾，不能走成员补全 */
        if (isImportLine(text, offset)) {
            if (!MortiseLspSupport.hasRunningClient(project)) {
                com.mortise.idea.symbols.MortiseImportCompletion.contribute(parameters, result);
            }
            return;
        }
        // 成员访问位置：LSP 运行时由服务器给，LSP 不在时本地按接收者类型列成员
        if (MortiseSymbolCompletion.isQualifiedPosition(text, offset)) {
            /* 内建命名空间（sys:: / memory::）：符号索引里没有这些函数，本地单独给 */
            MortiseBuiltins.Qualified builtin = MortiseBuiltins.qualifiedPrefix(text, offset);
            if (builtin != null) {
                if (!MortiseLspSupport.hasRunningClient(project)) {
                    addBuiltins(result, builtin);
                }
                return;
            }
            if (!MortiseLspSupport.hasRunningClient(project)) {
                com.mortise.idea.symbols.MortiseMemberCompletion.contribute(parameters, result);
            }
            return;
        }
        boolean lspRunning = MortiseLspSupport.hasRunningClient(project);
        /* 注解名由 LSP 按注解类型补；LSP 没跑时本地类型仍可用 */
        if (lspRunning && isAfterAnnotationMarker(text, offset)) {
            return;
        }
        /* LSP 运行时声明级符号、关键字与类型都由服务器给；本地只补它缺的局部变量/形参，
         * 避免同一符号出现两项（本地项带自动 import，服务器项不带） */
        if (lspRunning) {
            MortiseSymbolCompletion.contributeScopeOnly(parameters, result);
            return;
        }
        String prefix = result.getPrefixMatcher().getPrefix();
        /* 内建命名空间：补出 sys:: / memory::，进去后由成员补全列函数 */
        for (String namespace : MortiseBuiltins.namespaces()) {
            if (!prefix.isEmpty() && !MortiseSymbolCompletion.matches(prefix, namespace)) continue;
            result.addElement(LookupElementBuilder.create(namespace + "::")
                    .withTypeText("内建命名空间"));
        }
        for (MortiseKeywords.Entry entry : MortiseKeywords.all()) {
            if (!prefix.isEmpty() && !entry.word().startsWith(prefix)) {
                continue;
            }
            result.addElement(LookupElementBuilder.create(entry.word())
                    .withTypeText(entry.name()));
        }
        // 符号带种类、所在容器与来源，跨单元符号附自动 import
        Set<String> symbolNames = MortiseSymbolCompletion.contribute(parameters, result);
        for (String word : documentWords(file)) {
            if (!prefix.isEmpty() && !word.startsWith(prefix)) {
                continue;
            }
            if (symbolNames.contains(word)) {
                continue;
            }
            result.addElement(LookupElementBuilder.create(word)
                    .withTypeText("本文档")
                    .withTailText(" 标识符", true));
        }
    }

    // 内建命名空间的函数候选：类型文案标命名空间，尾部给签名
    static void addBuiltins(@NotNull CompletionResultSet result, @NotNull MortiseBuiltins.Qualified qualified) {
        for (MortiseBuiltins.Builtin builtin : MortiseBuiltins.members(qualified.namespace())) {
            if (!MortiseSymbolCompletion.matches(qualified.prefix(), builtin.name())) {
                continue;
            }
            result.addElement(LookupElementBuilder.create(builtin.name())
                    .withIcon(com.intellij.icons.AllIcons.Nodes.Function)
                    .withTypeText("内建 " + builtin.namespace())
                    .withTailText(" " + builtin.signature(), true));
        }
    }

    /* 光标在当前行的 import 路径里 */
    private static boolean isImportLine(@NotNull CharSequence text, int offset) {
        int start = offset;
        while (start > 0 && text.charAt(start - 1) != '\n') start--;
        String prefix = text.subSequence(start, Math.max(start, offset)).toString();
        return prefix.matches("(?s)\\s*import\\b.*");
    }

    /* 光标前最近的非空白字符是 @ */
    private static boolean isAfterAnnotationMarker(@NotNull CharSequence text, int offset) {
        int index = Math.min(offset, text.length()) - 1;
        while (index >= 0 && Character.isWhitespace(text.charAt(index))) index--;
        return index >= 0 && text.charAt(index) == '@';
    }

    // 注释、字符串、字符、数字内不触发补全
    private static boolean isLiteralPosition(CompletionParameters parameters) {
        IElementType type = parameters.getPosition().getNode() == null
                ? null
                : parameters.getPosition().getNode().getElementType();
        return type == MortiseTokenTypes.LINE_COMMENT
                || type == MortiseTokenTypes.BLOCK_COMMENT
                || type == MortiseTokenTypes.DOC_COMMENT
                || type == MortiseTokenTypes.STRING
                || type == MortiseTokenTypes.CHAR
                || type == MortiseTokenTypes.NUMBER_INT
                || type == MortiseTokenTypes.NUMBER_HEX
                || type == MortiseTokenTypes.NUMBER_BIN
                || type == MortiseTokenTypes.NUMBER_FLOAT;
    }

    // 文档内标识符与类型名，去重并排除关键字
    private static Set<String> documentWords(PsiFile file) {
        String text = file.getText();
        Set<String> words = new LinkedHashSet<>();
        MortiseLexer lexer = new MortiseLexer();
        lexer.start(text);
        while (lexer.getTokenType() != null) {
            IElementType type = lexer.getTokenType();
            if (type == MortiseTokenTypes.IDENTIFIER
                    || type == MortiseTokenTypes.TYPE_DECLARATION
                    || type == MortiseTokenTypes.TYPE_REFERENCE
                    || type == MortiseTokenTypes.TYPE_ARGUMENT) {
                String word = lexer.getTokenText();
                if (word != null && word.length() > 1 && !MortiseKeywords.isWord(word)) {
                    words.add(word);
                }
            }
            lexer.advance();
        }
        return words;
    }
}