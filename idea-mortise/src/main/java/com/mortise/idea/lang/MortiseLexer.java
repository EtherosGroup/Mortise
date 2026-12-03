/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lexer.LexerBase;
import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// Mortise 词法器
//
// 词法规则以 compiler/src/lexer.c 为准；高亮所需的分组（关键字分组、类型名位置、泛型深度、类型后缀）
// 在词法层直接给出，与 vscode-mortise 的 tmLanguage 覆盖一致
// 注释、字符串、字符各为单 token，其中的花括号不产生括号 token
//
// 状态自描述，start 收到状态即可从任意 token 边界续算：
// 低 4 位模式（普通 / 块注释 / 文档注释 / 字符串 / 字符），
// 次 4 位泛型尖括号深度，高 4 位上一个有效 token 的上下文（决定后续标识符与尖括号的归类）
public final class MortiseLexer extends LexerBase {

    private static final int MODE_NORMAL = 0;
    private static final int MODE_BLOCK_COMMENT = 1;
    private static final int MODE_DOC_COMMENT = 2;
    private static final int MODE_STRING = 3;
    private static final int MODE_CHAR = 4;

    private static final int MODE_MASK = 0x0F;
    private static final int MODE_SHIFT = 0;
    private static final int DEPTH_SHIFT = 4;
    private static final int DEPTH_MASK = 0x0F;
    private static final int CTX_SHIFT = 8;
    private static final int CTX_MASK = 0x0F;

    // 上下文：无特殊前驱
    private static final int CTX_NONE = 0;
    // 前驱是声明的类型名（class / interface / annotation / enum 之后）
    private static final int CTX_TYPE_DECLARED = 1;
    // 前驱是引用的类型名（new / instance 之后）
    private static final int CTX_TYPE_REFERENCED = 2;
    // 前驱是成员访问点 .
    private static final int CTX_DOT = 3;
    // 前驱是 new / instance
    private static final int CTX_NEW = 4;
    // 前驱是 class / interface / annotation / enum
    private static final int CTX_TYPE_DECL_KEYWORD = 5;
    // 前驱是 extends / implements
    private static final int CTX_EXTENDS = 6;

    private static final char NONE = '\0';

    private CharSequence buffer = "";
    private int bufferEnd;
    private int tokenStart;
    private int tokenEnd;
    private IElementType tokenType;
    // token 结束处的状态，即下一个 token 起点的状态
    private int state;
    // 当前 token 起点处的状态，供 getState 与 LexerPosition 使用
    private int stateAtTokenStart;

    @Override
    public void start(@NotNull CharSequence buffer, int startOffset, int endOffset, int initialState) {
        this.buffer = buffer;
        this.bufferEnd = Math.min(Math.max(endOffset, 0), buffer.length());
        this.state = Math.max(initialState, 0);
        this.stateAtTokenStart = this.state;
        this.tokenType = null;
        int start = Math.min(Math.max(startOffset, 0), bufferEnd);
        this.tokenStart = start;
        this.tokenEnd = start;
        advance();
    }

    @Override
    public int getState() {
        // 约定：返回当前 token 起点处的状态；已到末尾时返回收尾状态
        return tokenType == null ? state : stateAtTokenStart;
    }

    @Override
    public @Nullable IElementType getTokenType() {
        return tokenType;
    }

    @Override
    public int getTokenStart() {
        return tokenStart;
    }

    @Override
    public int getTokenEnd() {
        return tokenEnd;
    }

    @Override
    public @NotNull CharSequence getBufferSequence() {
        return buffer;
    }

    @Override
    public int getBufferEnd() {
        return bufferEnd;
    }

    @Override
    public void advance() {
        tokenStart = tokenEnd;
        if (tokenStart >= bufferEnd) {
            tokenType = null;
            tokenEnd = bufferEnd;
            return;
        }
        stateAtTokenStart = state;
        lexToken();
    }

    // ---------- 单 token 词法 ----------

    private int mode() {
        return (state >>> MODE_SHIFT) & MODE_MASK;
    }

    private int depth() {
        return (state >>> DEPTH_SHIFT) & DEPTH_MASK;
    }

    private int context() {
        return (state >>> CTX_SHIFT) & CTX_MASK;
    }

    private void lexToken() {
        switch (mode()) {
            case MODE_BLOCK_COMMENT, MODE_DOC_COMMENT -> {
                lexBlockCommentTail(tokenStart);
                return;
            }
            case MODE_STRING -> {
                finish(MortiseTokenTypes.STRING, skipQuoted(tokenStart, '"'), MODE_NORMAL, depth(), CTX_NONE);
                return;
            }
            case MODE_CHAR -> {
                finish(MortiseTokenTypes.CHAR, skipQuoted(tokenStart, '\''), MODE_NORMAL, depth(), CTX_NONE);
                return;
            }
            default -> {
            }
        }

        char c = charAt(tokenStart);
        if (isWhitespace(c)) {
            lexWhitespace(tokenStart);
        } else if (c == '/' && charAt(tokenStart + 1) == '/') {
            lexLineComment(tokenStart);
        } else if (c == '/' && charAt(tokenStart + 1) == '*') {
            lexBlockComment(tokenStart);
        } else if (c == '"') {
            finish(MortiseTokenTypes.STRING, skipQuoted(tokenStart, '"'), MODE_NORMAL, depth(), CTX_NONE);
        } else if (c == '\'') {
            finish(MortiseTokenTypes.CHAR, skipQuoted(tokenStart, '\''), MODE_NORMAL, depth(), CTX_NONE);
        } else if (isDigit(c)) {
            lexNumber(tokenStart);
        } else if (c == '@') {
            lexAnnotation(tokenStart);
        } else if (isIdentifierStart(c)) {
            lexWord(tokenStart);
        } else {
            lexPunctuation(tokenStart);
        }
    }

    private void lexWhitespace(int start) {
        int p = start;
        while (p < bufferEnd && isWhitespace(charAt(p))) {
            p++;
        }
        // 空白不改上下文，后续 token 按上一个有效 token 归类
        finish(MortiseTokenTypes.WHITE_SPACE, p, MODE_NORMAL, depth(), context());
    }

    private void lexLineComment(int start) {
        int p = start + 2;
        while (p < bufferEnd && charAt(p) != '\n') {
            p++;
        }
        finish(MortiseTokenTypes.LINE_COMMENT, p, MODE_NORMAL, depth(), context());
    }

    // 块注释起始：斜杠星… 为块注释，斜杠双星… 为文档注释（斜杠星斜杠 仍是块注释）
    private void lexBlockComment(int start) {
        boolean documentation = charAt(start + 2) == '*' && charAt(start + 3) != '/';
        int mode = documentation ? MODE_DOC_COMMENT : MODE_BLOCK_COMMENT;
        IElementType type = documentation ? MortiseTokenTypes.DOC_COMMENT : MortiseTokenTypes.BLOCK_COMMENT;
        lexBlockCommentBody(start + 2, mode, type);
    }

    private void lexBlockCommentTail(int start) {
        boolean documentation = mode() == MODE_DOC_COMMENT;
        int mode = documentation ? MODE_DOC_COMMENT : MODE_BLOCK_COMMENT;
        IElementType type = documentation ? MortiseTokenTypes.DOC_COMMENT : MortiseTokenTypes.BLOCK_COMMENT;
        lexBlockCommentBody(start, mode, type);
    }

    // 块注释体：扫到 星斜杠 收尾，未闭合时留在块注释模式
    private void lexBlockCommentBody(int from, int mode, IElementType type) {
        int p = from;
        boolean closed = false;
        while (p < bufferEnd) {
            if (charAt(p) == '*' && charAt(p + 1) == '/') {
                p += 2;
                closed = true;
                break;
            }
            p++;
        }
        // 未闭合时保持块注释模式，上下文沿用进入前的值
        finish(type, p, closed ? MODE_NORMAL : mode, depth(), context());
    }

    // 从引号起扫到配对引号或行尾，反斜杠后一字符不参与配对判断
    private int skipQuoted(int start, char quote) {
        int p = start + 1;
        while (p < bufferEnd) {
            char c = charAt(p);
            if (c == '\n') {
                return p;
            }
            if (c == '\\') {
                p += 2;
                continue;
            }
            if (c == quote) {
                return p + 1;
            }
            p++;
        }
        return bufferEnd;
    }

    private void lexNumber(int start) {
        int p = start;
        IElementType type = MortiseTokenTypes.NUMBER_INT;
        char second = charAt(start + 1);
        if (charAt(start) == '0' && (second == 'x' || second == 'X')) {
            p = start + 2;
            while (p < bufferEnd && (isHexDigit(charAt(p)) || charAt(p) == '_')) {
                p++;
            }
            type = MortiseTokenTypes.NUMBER_HEX;
        } else if (charAt(start) == '0' && (second == 'b' || second == 'B')) {
            p = start + 2;
            while (p < bufferEnd && (charAt(p) == '0' || charAt(p) == '1' || charAt(p) == '_')) {
                p++;
            }
            type = MortiseTokenTypes.NUMBER_BIN;
        } else {
            while (p < bufferEnd && (isDigit(charAt(p)) || charAt(p) == '_')) {
                p++;
            }
            if (charAt(p) == '.' && isDigit(charAt(p + 1))) {
                type = MortiseTokenTypes.NUMBER_FLOAT;
                p++;
                while (p < bufferEnd && (isDigit(charAt(p)) || charAt(p) == '_')) {
                    p++;
                }
            }
            if (charAt(p) == 'e' || charAt(p) == 'E') {
                int q = p + 1;
                if (charAt(q) == '+' || charAt(q) == '-') {
                    q++;
                }
                if (isDigit(charAt(q))) {
                    type = MortiseTokenTypes.NUMBER_FLOAT;
                    while (q < bufferEnd && isDigit(charAt(q))) {
                        q++;
                    }
                    p = q;
                }
            }
        }
        finish(type, p, MODE_NORMAL, depth(), CTX_NONE);
    }

    private void lexAnnotation(int start) {
        if (isIdentifierStart(charAt(start + 1))) {
            int p = start + 1;
            while (p < bufferEnd && isIdentifierPart(charAt(p))) {
                p++;
            }
            finish(MortiseTokenTypes.ANNOTATION, p, MODE_NORMAL, depth(), CTX_NONE);
            return;
        }
        finish(MortiseTokenTypes.AT, start + 1, MODE_NORMAL, depth(), CTX_NONE);
    }

    private void lexWord(int start) {
        int p = start;
        while (p < bufferEnd && isIdentifierPart(charAt(p))) {
            p++;
        }
        String word = buffer.subSequence(start, p).toString();
        MortiseKeywords.Entry entry = MortiseKeywords.of(word);
        // 上下文关键字不是保留字：编译器词法记为 ident，是否关键字由位置决定
        // 词法层一律按标识符给出，声明位置的高亮由 MortiseContextualKeywordAnnotator 叠加
        if (entry != null && entry.group() != MortiseKeywords.Group.CONTEXTUAL) {
            finish(entry.token(), p, MODE_NORMAL, depth(), contextOfKeyword(word));
            return;
        }
        finish(classifyIdentifier(word), p, MODE_NORMAL, depth(), contextOfIdentifier(word));
    }

    // 关键字之后，下一个标识符的归类
    private static int contextOfKeyword(String word) {
        return switch (word) {
            case "class", "interface", "annotation", "enum" -> CTX_TYPE_DECL_KEYWORD;
            case "new", "instance" -> CTX_NEW;
            case "extends", "implements" -> CTX_EXTENDS;
            default -> CTX_NONE;
        };
    }

    // 标识符自身的归类
    private IElementType classifyIdentifier(String word) {
        int ctx = context();
        if (ctx == CTX_TYPE_DECL_KEYWORD) {
            return MortiseTokenTypes.TYPE_DECLARATION;
        }
        if (ctx == CTX_NEW) {
            return MortiseTokenTypes.TYPE_REFERENCE;
        }
        if (ctx == CTX_EXTENDS) {
            return MortiseTokenTypes.TYPE_ARGUMENT;
        }
        if (depth() > 0) {
            return MortiseTokenTypes.TYPE_ARGUMENT;
        }
        if (isUpperCamelType(word)) {
            return MortiseTokenTypes.TYPE_REFERENCE;
        }
        return MortiseTokenTypes.IDENTIFIER;
    }

    // 标识符之后，另一个标识符的归类
    private int contextOfIdentifier(String word) {
        int ctx = context();
        if (ctx == CTX_TYPE_DECL_KEYWORD) {
            return CTX_TYPE_DECLARED;
        }
        if (ctx == CTX_NEW) {
            return CTX_TYPE_REFERENCED;
        }
        return CTX_NONE;
    }

    // 首字母大写且非全大写：类名惯例，无前置关键字时着色为类型引用
    private static boolean isUpperCamelType(String word) {
        if (word.isEmpty()) {
            return false;
        }
        char first = word.charAt(0);
        if (first < 'A' || first > 'Z') {
            return false;
        }
        for (int i = 1; i < word.length(); i++) {
            char c = word.charAt(i);
            if (c >= 'A' && c <= 'Z') {
                return false;
            }
        }
        return true;
    }

    private void lexPunctuation(int start) {
        char c = charAt(start);
        char c1 = charAt(start + 1);
        char c2 = charAt(start + 2);
        int depth = depth();
        int ctx = context();

        if (c == '.' && c1 == '.' && c2 == '.') {
            finish(MortiseTokenTypes.ELLIPSIS, start + 3, MODE_NORMAL, depth, CTX_NONE);
            return;
        }
        if (c == ':' && c1 == ':') {
            finish(MortiseTokenTypes.DCOLON, start + 2, MODE_NORMAL, depth, CTX_NONE);
            return;
        }
        if (c == '[' && c1 == ']') {
            finish(MortiseTokenTypes.TYPE_ARRAY, start + 2, MODE_NORMAL, depth, CTX_NONE);
            return;
        }
        if (c == '*' && c1 == '*') {
            IElementType type = ctx == CTX_DOT ? MortiseTokenTypes.TYPE_WILDCARD : MortiseTokenTypes.TYPE_POINTER;
            finish(type, start + 2, MODE_NORMAL, depth, CTX_NONE);
            return;
        }
        if (c == '<') {
            if (depth > 0 || ctx == CTX_TYPE_DECLARED || ctx == CTX_TYPE_REFERENCED) {
                finish(MortiseTokenTypes.GENERIC_LT, start + 1, MODE_NORMAL, depth + 1, CTX_NONE);
                return;
            }
            if (c1 == '<' && c2 == '=') {
                finish(MortiseTokenTypes.OPERATOR_ASSIGN, start + 3, MODE_NORMAL, depth, CTX_NONE);
                return;
            }
            if (c1 == '<') {
                finish(MortiseTokenTypes.OPERATOR, start + 2, MODE_NORMAL, depth, CTX_NONE);
                return;
            }
            if (c1 == '=') {
                finish(MortiseTokenTypes.OPERATOR, start + 2, MODE_NORMAL, depth, CTX_NONE);
                return;
            }
            finish(MortiseTokenTypes.OPERATOR, start + 1, MODE_NORMAL, depth, CTX_NONE);
            return;
        }
        if (c == '>') {
            if (depth > 0) {
                finish(MortiseTokenTypes.GENERIC_GT, start + 1, MODE_NORMAL, depth - 1, CTX_NONE);
                return;
            }
            if (c1 == '>' && c2 == '=') {
                finish(MortiseTokenTypes.OPERATOR_ASSIGN, start + 3, MODE_NORMAL, depth, CTX_NONE);
                return;
            }
            if (c1 == '>') {
                finish(MortiseTokenTypes.OPERATOR, start + 2, MODE_NORMAL, depth, CTX_NONE);
                return;
            }
            if (c1 == '=') {
                finish(MortiseTokenTypes.OPERATOR, start + 2, MODE_NORMAL, depth, CTX_NONE);
                return;
            }
            finish(MortiseTokenTypes.OPERATOR, start + 1, MODE_NORMAL, depth, CTX_NONE);
            return;
        }

        IElementType two = twoCharacterToken(c, c1);
        if (two != null) {
            finish(two, start + 2, MODE_NORMAL, depth, c == '.' ? CTX_DOT : CTX_NONE);
            return;
        }
        IElementType single = singleCharacterToken(c);
        if (single != null) {
            finish(single, start + 1, MODE_NORMAL, depth, single == MortiseTokenTypes.DOT ? CTX_DOT : CTX_NONE);
            return;
        }
        finish(MortiseTokenTypes.BAD_CHARACTER, start + 1, MODE_NORMAL, depth, CTX_NONE);
    }

    private @Nullable IElementType twoCharacterToken(char c, char c1) {
        return switch ("" + c + c1) {
            case "++", "--", "==", "!=", "<=", ">=", "&&", "||", "<<" -> MortiseTokenTypes.OPERATOR;
            case "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=" -> MortiseTokenTypes.OPERATOR_ASSIGN;
            default -> null;
        };
    }

    private @Nullable IElementType singleCharacterToken(char c) {
        return switch (c) {
            case '=' -> MortiseTokenTypes.OPERATOR_ASSIGN;
            case '+', '-', '*', '/', '%', '&', '|', '^', '~', '!', '?' -> MortiseTokenTypes.OPERATOR;
            case '.' -> MortiseTokenTypes.DOT;
            case ':' -> MortiseTokenTypes.COLON;
            case ';' -> MortiseTokenTypes.SEMICOLON;
            case ',' -> MortiseTokenTypes.COMMA;
            case '(' -> MortiseTokenTypes.LPAREN;
            case ')' -> MortiseTokenTypes.RPAREN;
            case '{' -> MortiseTokenTypes.LBRACE;
            case '}' -> MortiseTokenTypes.RBRACE;
            case '[' -> MortiseTokenTypes.LBRACKET;
            case ']' -> MortiseTokenTypes.RBRACKET;
            default -> null;
        };
    }

    // 收尾：写 token 范围与后继状态
    //
    // 空白与注释不更新上下文（context 入参由调用方沿用）
    // 其余 token 按自身归类决定下一个标识符与尖括号的解释
    private void finish(IElementType type, int end, int mode, int depth, int context) {
        tokenType = type;
        tokenEnd = Math.min(end, bufferEnd);
        int clampedDepth = Math.min(Math.max(depth, 0), DEPTH_MASK);
        state = (clampedDepth << DEPTH_SHIFT) | (mode << MODE_SHIFT) | (context << CTX_SHIFT);
    }

    // ---------- 字符分类 ----------

    private char charAt(int index) {
        return index >= 0 && index < bufferEnd ? buffer.charAt(index) : NONE;
    }

    private static boolean isWhitespace(char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    private static boolean isHexDigit(char c) {
        return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }

    private static boolean isIdentifierStart(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    }

    private static boolean isIdentifierPart(char c) {
        return isIdentifierStart(c) || isDigit(c);
    }
}
