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
import org.jetbrains.annotations.NotNull;

import java.util.LinkedHashSet;
import java.util.Set;

/**
 * 补全：关键字、上下文关键字、基础类型、内置常量、当前文档里的标识符
 *
 * 关键字与类型来自 MortiseKeywords（与 keywords.js 一致），
 * 文档内标识符由词法器扫出；注释、字符串、字符、数字内不补全
 */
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
        String prefix = result.getPrefixMatcher().getPrefix();
        for (MortiseKeywords.Entry entry : MortiseKeywords.all()) {
            if (!prefix.isEmpty() && !entry.word().startsWith(prefix)) {
                continue;
            }
            result.addElement(LookupElementBuilder.create(entry.word())
                    .withTypeText(entry.name())
                    .withTailText(" 规范 " + entry.spec(), true));
        }
        for (String word : documentWords(file)) {
            if (!prefix.isEmpty() && !word.startsWith(prefix)) {
                continue;
            }
            result.addElement(LookupElementBuilder.create(word)
                    .withTypeText("本文档")
                    .withTailText(" 标识符", true));
        }
    }

    /** 注释、字符串、字符、数字内不触发补全 */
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

    /** 文档内标识符与类型名，去重且排除关键字 */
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
