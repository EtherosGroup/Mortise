/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.psi.tree.IElementType;
import com.intellij.psi.tree.IFileElementType;
import com.intellij.psi.tree.TokenSet;

// 词法 token 类型
//
// 分组对齐 vscode-mortise/syntaxes/mortise.tmLanguage.json 的 scope
// 注释、字符串、字符各为单 token，其中的花括号不进入括号匹配与折叠
public final class MortiseTokenTypes {

    /** 文件根节点 */
    public static final IFileElementType FILE = new IFileElementType("MORTISE_FILE", MortiseLanguage.INSTANCE);

    /** 空白 */
    public static final IElementType WHITE_SPACE = new IElementType("WHITE_SPACE", MortiseLanguage.INSTANCE);

    // ---------- 注释 ----------
    /** 单行注释 // */
    public static final IElementType LINE_COMMENT = new IElementType("LINE_COMMENT", MortiseLanguage.INSTANCE);
    /** 块注释 斜杠星 ... 星斜杠 */
    public static final IElementType BLOCK_COMMENT = new IElementType("BLOCK_COMMENT", MortiseLanguage.INSTANCE);
    /** 文档注释 斜杠双星 ... 星斜杠 */
    public static final IElementType DOC_COMMENT = new IElementType("DOC_COMMENT", MortiseLanguage.INSTANCE);

    // ---------- 字面量 ----------
    /** 字符串 "..." */
    public static final IElementType STRING = new IElementType("STRING", MortiseLanguage.INSTANCE);
    /** 字符 '...' */
    public static final IElementType CHAR = new IElementType("CHAR", MortiseLanguage.INSTANCE);
    /** 十进制整数 */
    public static final IElementType NUMBER_INT = new IElementType("NUMBER_INT", MortiseLanguage.INSTANCE);
    /** 十六进制整数 0x */
    public static final IElementType NUMBER_HEX = new IElementType("NUMBER_HEX", MortiseLanguage.INSTANCE);
    /** 二进制整数 0b */
    public static final IElementType NUMBER_BIN = new IElementType("NUMBER_BIN", MortiseLanguage.INSTANCE);
    /** 浮点数与指数形式 */
    public static final IElementType NUMBER_FLOAT = new IElementType("NUMBER_FLOAT", MortiseLanguage.INSTANCE);

    // ---------- 注解与标识符 ----------
    /** 注解 @Name */
    public static final IElementType ANNOTATION = new IElementType("ANNOTATION", MortiseLanguage.INSTANCE);
    /** 孤立 @ */
    public static final IElementType AT = new IElementType("AT", MortiseLanguage.INSTANCE);
    /** 标识符 */
    public static final IElementType IDENTIFIER = new IElementType("IDENTIFIER", MortiseLanguage.INSTANCE);

    // ---------- 关键字 ----------
    /** 控制流关键字 */
    public static final IElementType KEYWORD_CONTROL = new IElementType("KEYWORD_CONTROL", MortiseLanguage.INSTANCE);
    /** 上下文关键字 from / transform / move / iteration / finally / in */
    public static final IElementType KEYWORD_CONTEXTUAL = new IElementType("KEYWORD_CONTEXTUAL", MortiseLanguage.INSTANCE);
    /** 类型声明关键字 */
    public static final IElementType KEYWORD_DECLARATION = new IElementType("KEYWORD_DECLARATION", MortiseLanguage.INSTANCE);
    /** 修饰符关键字 */
    public static final IElementType KEYWORD_MODIFIER = new IElementType("KEYWORD_MODIFIER", MortiseLanguage.INSTANCE);
    /** 其它关键字 package / import / namespace / extends / implements / construct */
    public static final IElementType KEYWORD_OTHER = new IElementType("KEYWORD_OTHER", MortiseLanguage.INSTANCE);
    /** new */
    public static final IElementType KEYWORD_NEW = new IElementType("KEYWORD_NEW", MortiseLanguage.INSTANCE);
    /** this / super */
    public static final IElementType KEYWORD_REFERENCE = new IElementType("KEYWORD_REFERENCE", MortiseLanguage.INSTANCE);

    // ---------- 类型与常量 ----------
    /** 基础类型（含 void） */
    public static final IElementType TYPE_PRIMITIVE = new IElementType("TYPE_PRIMITIVE", MortiseLanguage.INSTANCE);
    /** 内置常量 true / false / null */
    public static final IElementType CONSTANT_LANGUAGE = new IElementType("CONSTANT_LANGUAGE", MortiseLanguage.INSTANCE);

    // ---------- 泛型与类型后缀 ----------
    /** 声明的类型名 */
    public static final IElementType TYPE_DECLARATION = new IElementType("TYPE_DECLARATION", MortiseLanguage.INSTANCE);
    /** new / instance 后的类型名 */
    public static final IElementType TYPE_REFERENCE = new IElementType("TYPE_REFERENCE", MortiseLanguage.INSTANCE);
    /** 泛型列表里的类型名 */
    public static final IElementType TYPE_ARGUMENT = new IElementType("TYPE_ARGUMENT", MortiseLanguage.INSTANCE);
    /** 泛型左尖括号 */
    public static final IElementType GENERIC_LT = new IElementType("GENERIC_LT", MortiseLanguage.INSTANCE);
    /** 泛型右尖括号 */
    public static final IElementType GENERIC_GT = new IElementType("GENERIC_GT", MortiseLanguage.INSTANCE);
    /** 数组后缀 [] */
    public static final IElementType TYPE_ARRAY = new IElementType("TYPE_ARRAY", MortiseLanguage.INSTANCE);
    /** 二级指针后缀 ** */
    public static final IElementType TYPE_POINTER = new IElementType("TYPE_POINTER", MortiseLanguage.INSTANCE);
    /** 通配导入后缀 .** 里的 ** */
    public static final IElementType TYPE_WILDCARD = new IElementType("TYPE_WILDCARD", MortiseLanguage.INSTANCE);

    // ---------- 运算符 ----------
    /** 赋值运算符 = += -= *= /= %= &= |= ^= <<= >>= */
    public static final IElementType OPERATOR_ASSIGN = new IElementType("OPERATOR_ASSIGN", MortiseLanguage.INSTANCE);
    /** 其它运算符 */
    public static final IElementType OPERATOR = new IElementType("OPERATOR", MortiseLanguage.INSTANCE);
    /** 成员访问点 . */
    public static final IElementType DOT = new IElementType("DOT", MortiseLanguage.INSTANCE);
    /** 命名空间分隔 :: */
    public static final IElementType DCOLON = new IElementType("DCOLON", MortiseLanguage.INSTANCE);
    /** 省略号 ... */
    public static final IElementType ELLIPSIS = new IElementType("ELLIPSIS", MortiseLanguage.INSTANCE);
    /** 冒号 : */
    public static final IElementType COLON = new IElementType("COLON", MortiseLanguage.INSTANCE);

    // ---------- 标点 ----------
    /** 左圆括号 */
    public static final IElementType LPAREN = new IElementType("LPAREN", MortiseLanguage.INSTANCE);
    /** 右圆括号 */
    public static final IElementType RPAREN = new IElementType("RPAREN", MortiseLanguage.INSTANCE);
    /** 左花括号 */
    public static final IElementType LBRACE = new IElementType("LBRACE", MortiseLanguage.INSTANCE);
    /** 右花括号 */
    public static final IElementType RBRACE = new IElementType("RBRACE", MortiseLanguage.INSTANCE);
    /** 左方括号 */
    public static final IElementType LBRACKET = new IElementType("LBRACKET", MortiseLanguage.INSTANCE);
    /** 右方括号 */
    public static final IElementType RBRACKET = new IElementType("RBRACKET", MortiseLanguage.INSTANCE);
    /** 分号 */
    public static final IElementType SEMICOLON = new IElementType("SEMICOLON", MortiseLanguage.INSTANCE);
    /** 逗号 */
    public static final IElementType COMMA = new IElementType("COMMA", MortiseLanguage.INSTANCE);

    /** 非法字符 */
    public static final IElementType BAD_CHARACTER = new IElementType("BAD_CHARACTER", MortiseLanguage.INSTANCE);

    /** 注释 token 集 */
    public static final TokenSet COMMENTS = TokenSet.create(LINE_COMMENT, BLOCK_COMMENT, DOC_COMMENT);
    /** 字符串字面量 token 集 */
    public static final TokenSet STRING_LITERALS = TokenSet.create(STRING, CHAR);
    /** 空白 token 集 */
    public static final TokenSet WHITE_SPACES = TokenSet.create(WHITE_SPACE);
    /** 关键字族（含基础类型与内置常量） */
    public static final TokenSet KEYWORDS = TokenSet.create(
            KEYWORD_CONTROL, KEYWORD_CONTEXTUAL, KEYWORD_DECLARATION, KEYWORD_MODIFIER,
            KEYWORD_OTHER, KEYWORD_NEW, KEYWORD_REFERENCE, TYPE_PRIMITIVE, CONSTANT_LANGUAGE);
    /** 括号匹配用的左括号 */
    public static final TokenSet LEFT_BRACES = TokenSet.create(LBRACE, LPAREN, LBRACKET, GENERIC_LT);
    /** 括号匹配用的右括号 */
    public static final TokenSet RIGHT_BRACES = TokenSet.create(RBRACE, RPAREN, RBRACKET, GENERIC_GT);

    private MortiseTokenTypes() {
    }
}
