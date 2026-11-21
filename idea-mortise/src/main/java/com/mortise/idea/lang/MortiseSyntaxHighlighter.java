/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.editor.DefaultLanguageHighlighterColors;
import com.intellij.openapi.editor.HighlighterColors;
import com.intellij.openapi.editor.colors.TextAttributesKey;
import com.intellij.openapi.fileTypes.SyntaxHighlighterBase;
import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;

import java.util.HashMap;
import java.util.Map;

import static com.intellij.openapi.editor.colors.TextAttributesKey.createTextAttributesKey;

/**
 * 词法高亮映射
 *
 * token 分组对齐 vscode-mortise/syntaxes/mortise.tmLanguage.json 的 scope：
 * 注释、字符串、字符、数字、注解、关键字（含上下文关键字）、基础类型、内置常量、
 * 泛型、类型后缀、运算符、标点；属性键各给平台默认回退，未配色时跟随主题
 */
public final class MortiseSyntaxHighlighter extends SyntaxHighlighterBase {

    private static final String PREFIX = "MORTISE_";

    public static final TextAttributesKey LINE_COMMENT =
            createTextAttributesKey(PREFIX + "LINE_COMMENT", DefaultLanguageHighlighterColors.LINE_COMMENT);
    public static final TextAttributesKey BLOCK_COMMENT =
            createTextAttributesKey(PREFIX + "BLOCK_COMMENT", DefaultLanguageHighlighterColors.BLOCK_COMMENT);
    public static final TextAttributesKey DOC_COMMENT =
            createTextAttributesKey(PREFIX + "DOC_COMMENT", DefaultLanguageHighlighterColors.DOC_COMMENT);
    public static final TextAttributesKey STRING =
            createTextAttributesKey(PREFIX + "STRING", DefaultLanguageHighlighterColors.STRING);
    public static final TextAttributesKey STRING_ESCAPE =
            createTextAttributesKey(PREFIX + "STRING_ESCAPE", DefaultLanguageHighlighterColors.VALID_STRING_ESCAPE);
    public static final TextAttributesKey CHARACTER =
            createTextAttributesKey(PREFIX + "CHARACTER", DefaultLanguageHighlighterColors.STRING);
    public static final TextAttributesKey NUMBER =
            createTextAttributesKey(PREFIX + "NUMBER", DefaultLanguageHighlighterColors.NUMBER);
    public static final TextAttributesKey ANNOTATION =
            createTextAttributesKey(PREFIX + "ANNOTATION", DefaultLanguageHighlighterColors.METADATA);

    public static final TextAttributesKey KEYWORD_CONTROL =
            createTextAttributesKey(PREFIX + "KEYWORD_CONTROL", DefaultLanguageHighlighterColors.KEYWORD);
    public static final TextAttributesKey KEYWORD_CONTEXTUAL =
            createTextAttributesKey(PREFIX + "KEYWORD_CONTEXTUAL", DefaultLanguageHighlighterColors.KEYWORD);
    public static final TextAttributesKey KEYWORD_DECLARATION =
            createTextAttributesKey(PREFIX + "KEYWORD_DECLARATION", DefaultLanguageHighlighterColors.KEYWORD);
    public static final TextAttributesKey KEYWORD_MODIFIER =
            createTextAttributesKey(PREFIX + "KEYWORD_MODIFIER", DefaultLanguageHighlighterColors.KEYWORD);
    public static final TextAttributesKey KEYWORD_OTHER =
            createTextAttributesKey(PREFIX + "KEYWORD_OTHER", DefaultLanguageHighlighterColors.KEYWORD);
    public static final TextAttributesKey KEYWORD_NEW =
            createTextAttributesKey(PREFIX + "KEYWORD_NEW", DefaultLanguageHighlighterColors.KEYWORD);
    public static final TextAttributesKey KEYWORD_REFERENCE =
            createTextAttributesKey(PREFIX + "KEYWORD_REFERENCE", DefaultLanguageHighlighterColors.KEYWORD);

    public static final TextAttributesKey TYPE_PRIMITIVE =
            createTextAttributesKey(PREFIX + "TYPE_PRIMITIVE", DefaultLanguageHighlighterColors.KEYWORD);
    public static final TextAttributesKey CONSTANT_LANGUAGE =
            createTextAttributesKey(PREFIX + "CONSTANT_LANGUAGE", DefaultLanguageHighlighterColors.CONSTANT);

    public static final TextAttributesKey TYPE_DECLARATION =
            createTextAttributesKey(PREFIX + "TYPE_DECLARATION", DefaultLanguageHighlighterColors.CLASS_NAME);
    public static final TextAttributesKey TYPE_REFERENCE =
            createTextAttributesKey(PREFIX + "TYPE_REFERENCE", DefaultLanguageHighlighterColors.CLASS_REFERENCE);
    public static final TextAttributesKey TYPE_ARGUMENT =
            createTextAttributesKey(PREFIX + "TYPE_ARGUMENT", DefaultLanguageHighlighterColors.CLASS_REFERENCE);
    public static final TextAttributesKey TYPE_SUFFIX =
            createTextAttributesKey(PREFIX + "TYPE_SUFFIX", DefaultLanguageHighlighterColors.KEYWORD);

    public static final TextAttributesKey OPERATOR =
            createTextAttributesKey(PREFIX + "OPERATOR", DefaultLanguageHighlighterColors.OPERATION_SIGN);
    public static final TextAttributesKey OPERATOR_ASSIGN =
            createTextAttributesKey(PREFIX + "OPERATOR_ASSIGN", DefaultLanguageHighlighterColors.OPERATION_SIGN);

    public static final TextAttributesKey BRACES =
            createTextAttributesKey(PREFIX + "BRACES", DefaultLanguageHighlighterColors.BRACES);
    public static final TextAttributesKey PARENTHESES =
            createTextAttributesKey(PREFIX + "PARENTHESES", DefaultLanguageHighlighterColors.PARENTHESES);
    public static final TextAttributesKey BRACKETS =
            createTextAttributesKey(PREFIX + "BRACKETS", DefaultLanguageHighlighterColors.BRACKETS);
    public static final TextAttributesKey GENERIC_BRACKETS =
            createTextAttributesKey(PREFIX + "GENERIC_BRACKETS", DefaultLanguageHighlighterColors.BRACKETS);
    public static final TextAttributesKey DOT =
            createTextAttributesKey(PREFIX + "DOT", DefaultLanguageHighlighterColors.DOT);
    public static final TextAttributesKey DCOLON =
            createTextAttributesKey(PREFIX + "DCOLON", DefaultLanguageHighlighterColors.DOT);
    public static final TextAttributesKey SEMICOLON =
            createTextAttributesKey(PREFIX + "SEMICOLON", DefaultLanguageHighlighterColors.SEMICOLON);
    public static final TextAttributesKey COMMA =
            createTextAttributesKey(PREFIX + "COMMA", DefaultLanguageHighlighterColors.COMMA);
    public static final TextAttributesKey COLON =
            createTextAttributesKey(PREFIX + "COLON", DefaultLanguageHighlighterColors.OPERATION_SIGN);
    public static final TextAttributesKey ELLIPSIS =
            createTextAttributesKey(PREFIX + "ELLIPSIS", DefaultLanguageHighlighterColors.OPERATION_SIGN);
    public static final TextAttributesKey BAD_CHARACTER =
            createTextAttributesKey(PREFIX + "BAD_CHARACTER", HighlighterColors.BAD_CHARACTER);

    /** 颜色页列出的全部属性键，顺序即显示顺序 */
    public static final TextAttributesKey @NotNull [] ALL_KEYS = {
            LINE_COMMENT, BLOCK_COMMENT, DOC_COMMENT,
            STRING, STRING_ESCAPE, CHARACTER, NUMBER,
            ANNOTATION,
            KEYWORD_CONTROL, KEYWORD_CONTEXTUAL, KEYWORD_DECLARATION, KEYWORD_MODIFIER,
            KEYWORD_OTHER, KEYWORD_NEW, KEYWORD_REFERENCE,
            TYPE_PRIMITIVE, CONSTANT_LANGUAGE,
            TYPE_DECLARATION, TYPE_REFERENCE, TYPE_ARGUMENT, TYPE_SUFFIX,
            OPERATOR, OPERATOR_ASSIGN,
            BRACES, PARENTHESES, BRACKETS, GENERIC_BRACKETS,
            DOT, DCOLON, SEMICOLON, COMMA, COLON, ELLIPSIS,
            BAD_CHARACTER,
    };

    private static final Map<IElementType, TextAttributesKey> ATTRIBUTES = new HashMap<>();

    static {
        // 注释 / 字面量
        map(MortiseTokenTypes.LINE_COMMENT, LINE_COMMENT);
        map(MortiseTokenTypes.BLOCK_COMMENT, BLOCK_COMMENT);
        map(MortiseTokenTypes.DOC_COMMENT, DOC_COMMENT);
        map(MortiseTokenTypes.STRING, STRING);
        map(MortiseTokenTypes.CHAR, CHARACTER);
        map(MortiseTokenTypes.NUMBER_INT, NUMBER);
        map(MortiseTokenTypes.NUMBER_HEX, NUMBER);
        map(MortiseTokenTypes.NUMBER_BIN, NUMBER);
        map(MortiseTokenTypes.NUMBER_FLOAT, NUMBER);
        map(MortiseTokenTypes.ANNOTATION, ANNOTATION);
        map(MortiseTokenTypes.AT, ANNOTATION);

        // 关键字族
        map(MortiseTokenTypes.KEYWORD_CONTROL, KEYWORD_CONTROL);
        map(MortiseTokenTypes.KEYWORD_CONTEXTUAL, KEYWORD_CONTEXTUAL);
        map(MortiseTokenTypes.KEYWORD_DECLARATION, KEYWORD_DECLARATION);
        map(MortiseTokenTypes.KEYWORD_MODIFIER, KEYWORD_MODIFIER);
        map(MortiseTokenTypes.KEYWORD_OTHER, KEYWORD_OTHER);
        map(MortiseTokenTypes.KEYWORD_NEW, KEYWORD_NEW);
        map(MortiseTokenTypes.KEYWORD_REFERENCE, KEYWORD_REFERENCE);
        map(MortiseTokenTypes.TYPE_PRIMITIVE, TYPE_PRIMITIVE);
        map(MortiseTokenTypes.CONSTANT_LANGUAGE, CONSTANT_LANGUAGE);

        // 类型名与后缀
        map(MortiseTokenTypes.TYPE_DECLARATION, TYPE_DECLARATION);
        map(MortiseTokenTypes.TYPE_REFERENCE, TYPE_REFERENCE);
        map(MortiseTokenTypes.TYPE_ARGUMENT, TYPE_ARGUMENT);
        map(MortiseTokenTypes.TYPE_ARRAY, TYPE_SUFFIX);
        map(MortiseTokenTypes.TYPE_POINTER, TYPE_SUFFIX);
        map(MortiseTokenTypes.TYPE_WILDCARD, TYPE_SUFFIX);

        // 运算符与标点
        map(MortiseTokenTypes.OPERATOR, OPERATOR);
        map(MortiseTokenTypes.OPERATOR_ASSIGN, OPERATOR_ASSIGN);
        map(MortiseTokenTypes.LBRACE, BRACES);
        map(MortiseTokenTypes.RBRACE, BRACES);
        map(MortiseTokenTypes.LPAREN, PARENTHESES);
        map(MortiseTokenTypes.RPAREN, PARENTHESES);
        map(MortiseTokenTypes.LBRACKET, BRACKETS);
        map(MortiseTokenTypes.RBRACKET, BRACKETS);
        map(MortiseTokenTypes.GENERIC_LT, GENERIC_BRACKETS);
        map(MortiseTokenTypes.GENERIC_GT, GENERIC_BRACKETS);
        map(MortiseTokenTypes.DOT, DOT);
        map(MortiseTokenTypes.DCOLON, DCOLON);
        map(MortiseTokenTypes.SEMICOLON, SEMICOLON);
        map(MortiseTokenTypes.COMMA, COMMA);
        map(MortiseTokenTypes.COLON, COLON);
        map(MortiseTokenTypes.ELLIPSIS, ELLIPSIS);
        map(MortiseTokenTypes.BAD_CHARACTER, BAD_CHARACTER);
    }

    private static void map(IElementType token, TextAttributesKey key) {
        ATTRIBUTES.put(token, key);
    }

    @Override
    public @NotNull com.intellij.lexer.Lexer getHighlightingLexer() {
        return new MortiseLexer();
    }

    @Override
    public TextAttributesKey @NotNull [] getTokenHighlights(IElementType tokenType) {
        TextAttributesKey key = ATTRIBUTES.get(tokenType);
        return key == null ? EMPTY : pack(key);
    }
}
