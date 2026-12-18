/* SPDX-License-Identifier: Apache-2.0 */
/* token.h — Mortise 编译器的词法单元定义
 * 依据 mortise-spec.md (v0.2)
 */
#ifndef MORTISE_TOKEN_H
#define MORTISE_TOKEN_H

#include <stddef.h>

/* 源码位置 */
typedef struct mc_src_loc {
    unsigned line;
    unsigned col;
} mc_src_loc;

/* token 类型 */
enum mc_token_kind {
    /* 结束 / 其它 */
    MTC_EOF,
    MTC_AT,          /* @ */
    MTC_HASH,        /* #（编译器属性前缀） */
    MTC_PUNCT,       /* 一般标点/运算符（具体见 op 字段） */
    MTC_ASM_BODY,    /* #asm 函数的原始汇编体（text = 花括号之间的原文） */
    MTC_INLINE_ASM,  /* 内联 asm { ... } 语句的原始汇编体（text = 花括号之间的原文） */

    /* 字面量 */
    MTC_IDENT,       /* 标识符（不含关键字的保留字） */
    MTC_INT,         /* 整数（十/十六/二进制） */
    MTC_FLOAT,       /* 浮点 */
    MTC_CHAR,        /* 字符字面量 */
    MTC_STRING,      /* 字符串字面量 */

    /* 关键字 */
    MTC_KW_PACKAGE,
    MTC_KW_IMPORT,
    MTC_KW_NAMESPACE,
    MTC_KW_CLASS,
    MTC_KW_COPY,
    MTC_KW_EXTENDS,
    MTC_KW_INTERFACE,
    MTC_KW_IMPLEMENTS,
    MTC_KW_OVERRIDE,
    MTC_KW_ENUM,
    MTC_KW_ANNOTATION,
    MTC_KW_TRANSFORM,
    MTC_KW_FROM,
    MTC_KW_ITERATION,   /* iteration：声明本类的迭代协议 */
    MTC_KW_CONSTRUCT,
    MTC_KW_NEW,
    MTC_KW_SELF,
    MTC_KW_PUBLIC,
    MTC_KW_PRIVATE,
    MTC_KW_EXPORT,
    MTC_KW_EXTERN,
    MTC_KW_FINAL,
    MTC_KW_GLOBAL,      /* 全局数据声明 */
    MTC_KW_READONLY,    /* 类型前缀只读限定 */
    MTC_KW_VOLATILE,    /* 类型前缀易失限定 */
    MTC_KW_ABSTRACT,
    MTC_KW_SUPER,
    MTC_KW_THROW,
    MTC_KW_TRY,
    MTC_KW_CATCH,
    MTC_KW_IF,
    MTC_KW_ELSE,
    MTC_KW_FOR,
    MTC_KW_WHILE,
    MTC_KW_FOREACH,
    MTC_KW_SWITCH,
    MTC_KW_CASE,
    MTC_KW_DEFAULT,
    MTC_KW_BREAK,
    MTC_KW_CONTINUE,
    MTC_KW_RETURN,
    MTC_KW_VOID,
    MTC_KW_TRUE,
    MTC_KW_FALSE,
    MTC_KW_NULL,
    MTC_KW_THIS,
    MTC_KW_LIBRARY,
    MTC_KW_INSTANCE,
};

/* 标点 / 运算符编码 */
enum mc_punct_op {
    OP_NONE = 0,
    OP_SEMI, OP_COMMA, OP_DOT, OP_COLON, OP_QUESTION,
    OP_LBRACE, OP_RBRACE, OP_LPAREN, OP_RPAREN, OP_LBRACK, OP_RBRACK,
    OP_DCOLON,      /* :: */
    OP_ELLIPSIS,    /* ... */
    OP_STAR,        /* * */
    OP_AMP,         /* & */
    OP_PIPE,        /* | */
    OP_CARET,       /* ^ */
    OP_TILDE,       /* ~ */
    OP_SHL,         /* << */
    OP_SHR,         /* >> */
    OP_PLUS,        /* + */
    OP_MINUS,       /* - */
    OP_INC,         /* ++ */
    OP_DEC,         /* -- */
    OP_ASSIGN,      /* = */
    OP_EQ,          /* == */
    OP_NEQ,         /* != */
    OP_LT,          /* < */
    OP_GT,          /* > */
    OP_LE,          /* <= */
    OP_GE,          /* >= */
    OP_AND,         /* && */
    OP_OR,          /* || */
    OP_NOT,         /* ! */
    OP_ADD_ASSIGN, OP_SUB_ASSIGN, OP_MUL_ASSIGN, OP_DIV_ASSIGN,
    OP_MOD_ASSIGN, OP_AND_ASSIGN, OP_OR_ASSIGN, OP_XOR_ASSIGN,
    OP_SHL_ASSIGN, OP_SHR_ASSIGN, OP_PERCENT, OP_SLASH,
};

/* 单个 token */
typedef struct mc_token {
    enum mc_token_kind kind;
    enum mc_punct_op  op;       /* 当 kind==MTC_PUNCT 时有效 */
    mc_src_loc        loc;
    size_t            len;      /* text 的有效长度 */
    char             *text;     /* 动态字符串（标识符/字面量原文；运算符为符号串） */
    unsigned          body_line; /* MTC_INLINE_ASM：原文首行在源文件中的行号（1 基） */
    /* 数值辅助（由 lexer 填充） */
    int               is_negative; /* 仅作提示，未用于字面量 */
} mc_token;

const char *mc_token_kind_name(enum mc_token_kind k);
const char *mc_punct_op_name(enum mc_punct_op o);

/* 关键字：由标识符文本解析，返回关键字 kind；MTC_IDENT */
enum mc_token_kind mc_keyword_lookup(const char *name, size_t len);

#endif /* MORTISE_TOKEN_H */
