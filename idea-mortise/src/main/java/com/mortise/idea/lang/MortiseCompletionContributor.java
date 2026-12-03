/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.completion.CompletionContributor;
import com.intellij.codeInsight.completion.CompletionParameters;
import com.intellij.codeInsight.completion.CompletionProvider;
import com.intellij.codeInsight.completion.CompletionResultSet;
import com.intellij.codeInsight.completion.CompletionType;
import com.intellij.codeInsight.lookup.LookupElementBuilder;
import com.intellij.openapi.project.DumbAware;
import com.intellij.patterns.PlatformPatterns;
import com.intellij.psi.PsiFile;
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
        // 成员访问与限定访问位置只给成员或该命名空间的符号
        if (MortiseSymbolCompletion.isQualifiedPosition(file.getText(), parameters.getOffset())) {
            return;
        }
        String prefix = result.getPrefixMatcher().getPrefix();
        for (MortiseKeywords.Entry entry : MortiseKeywords.all()) {
            if (!prefix.isEmpty() && !entry.word().startsWith(prefix)) {
                continue;
            }
            result.addElement(LookupElementBuilder.create(entry.word())
                    .withTypeText(entry.name())
                    .withTailText(" 规范 " + entry.spec(), true));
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