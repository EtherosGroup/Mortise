/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.editorActions.QuoteHandler;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.editor.highlighter.HighlighterIterator;
import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;

/**
 * 引号处理：字符串 " 与字符 '
 *
 * 以字面量 token 内未转义引号的奇偶判断开闭；
 * 转义序列按 反斜杠 + 1 字符处理，与 compiler/src/lexer.c 的 lex_escape 一致
 */
public final class MortiseQuoteHandler implements QuoteHandler {

    @Override
    public boolean isClosingQuote(@NotNull HighlighterIterator iterator, int offset) {
        IElementType type = iterator.getTokenType();
        if (!isLiteral(type)) {
            return false;
        }
        String text = tokenText(iterator);
        int index = offset - iterator.getStart();
        if (index <= 0 || index >= text.length()) {
            return false;
        }
        char quote = text.charAt(0);
        if (text.charAt(index) != quote) {
            return false;
        }
        return countQuotes(text, quote, index) % 2 == 1;
    }

    @Override
    public boolean isOpeningQuote(@NotNull HighlighterIterator iterator, int offset) {
        IElementType type = iterator.getTokenType();
        if (!isLiteral(type)) {
            return true;
        }
        String text = tokenText(iterator);
        int index = offset - iterator.getStart();
        if (index < 0 || index >= text.length()) {
            return false;
        }
        char quote = text.charAt(0);
        if (text.charAt(index) != quote) {
            return false;
        }
        return countQuotes(text, quote, index) % 2 == 0;
    }

    @Override
    public boolean hasNonClosedLiteral(@NotNull Editor editor, @NotNull HighlighterIterator iterator, int offset) {
        Document document = iterator.getDocument();
        if (document == null) {
            return false;
        }
        int line = document.getLineNumber(Math.min(offset, document.getTextLength()));
        int lineEnd = document.getLineEndOffset(line);
        while (true) {
            if (isLiteral(iterator.getTokenType()) && !isClosed(iterator)) {
                return true;
            }
            if (iterator.atEnd()) {
                return false;
            }
            iterator.advance();
            if (iterator.getStart() > lineEnd) {
                return false;
            }
        }
    }

    @Override
    public boolean isInsideLiteral(@NotNull HighlighterIterator iterator) {
        return isLiteral(iterator.getTokenType());
    }

    private static boolean isLiteral(IElementType type) {
        return type == MortiseTokenTypes.STRING || type == MortiseTokenTypes.CHAR;
    }

    private static String tokenText(HighlighterIterator iterator) {
        Document document = iterator.getDocument();
        if (document == null) {
            return "";
        }
        CharSequence sequence = document.getCharsSequence();
        return sequence.subSequence(iterator.getStart(), iterator.getEnd()).toString();
    }

    /** 字面量 token 以引号开头时，闭合引号个数为偶数 */
    private static boolean isClosed(HighlighterIterator iterator) {
        String text = tokenText(iterator);
        if (text.length() < 2) {
            return false;
        }
        char quote = text.charAt(0);
        return countQuotes(text, quote, text.length()) % 2 == 0;
    }

    private static int countQuotes(String text, char quote, int limit) {
        int count = 0;
        int end = Math.min(limit, text.length());
        for (int i = 0; i < end; i++) {
            char c = text.charAt(i);
            if (c == '\\') {
                i++;
                continue;
            }
            if (c == quote) {
                count++;
            }
        }
        return count;
    }
}
