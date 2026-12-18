/* SPDX-License-Identifier: Apache-2.0 */
/* lexer.c — Mortise 词法分析器
 * 依据 mortise-spec.md (v0.2)，支持：
 *  - 注释：单行（双斜杠）与块注释（块注释同时兼容文档注释）
 *  - 标识符/关键字
 *  - 整数（十进制 / 0x 十六进制 / 0b 二进制）、浮点、字符、字符串字面量
 *  - 全部运算符与标点（含 :: ** ... 等）
 */
#include "lexer.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ---------- 小工具 ---------- */

struct mc_lexer {
    const char *src;
    size_t      pos;
    size_t      len;
    unsigned    line;
    unsigned    col;
    int         err;      /* 出错标志 */
    int         last_hash;  /* 上一个 token 是 '#'（识别 '#asm'） */
    int         asm_pending; /* 已见 '#asm'，可列修改符/签名，等待函数体的 '{' */
    /* 错误信息缓冲（单次错误） */
    char        errbuf[256];
};

static int lex_peek(mc_lexer *lx, int off)
{
    size_t p = lx->pos + (size_t)off;
    if (p >= lx->len) return -1;
    return (unsigned char)lx->src[p];
}

static int lex_peek_c(mc_lexer *lx) { return lex_peek(lx, 0); }
static int lex_peek2(mc_lexer *lx) { return lex_peek(lx, 1); }

static void lex_advance(mc_lexer *lx)
{
    if (lx->pos < lx->len) {
        if (lx->src[lx->pos] == '\n') { lx->line++; lx->col = 0; }
        else { lx->col++; }
        lx->pos++;
    }
}

static void lex_error(mc_lexer *lx, const char *msg)
{
    if (!lx->err) {
        lx->err = 1;
        snprintf(lx->errbuf, sizeof(lx->errbuf), "line %u col %u: %s",
                 lx->line, lx->col, msg);
    }
}

static mc_token mk_token(mc_lexer *lx, enum mc_token_kind kind,
                         enum mc_punct_op op, const char *text, size_t len,
                         mc_src_loc loc)
{
    mc_token t;
    (void)lx;
    memset(&t, 0, sizeof t);
    t.kind = kind;
    t.op   = op;
    t.loc  = loc;
    if (text && len) {
        t.text = (char *)malloc(len + 1);
        if (t.text) { memcpy(t.text, text, len); t.text[len] = '\0'; }
    }
    t.len = len;
    return t;
}

/* ---------- 关键名字函数 ---------- */

const char *mc_token_kind_name(enum mc_token_kind k)
{
    switch (k) {
        case MTC_EOF: return "EOF";
        case MTC_AT: return "@";
        case MTC_HASH: return "#";
        case MTC_ASM_BODY: return "asm_body";
        case MTC_INLINE_ASM: return "inline_asm";
        case MTC_PUNCT: return "punct";
        case MTC_IDENT: return "ident";
        case MTC_INT: return "int";
        case MTC_FLOAT: return "float";
        case MTC_CHAR: return "char";
        case MTC_STRING: return "string";
        default: return "keyword";
    }
}

const char *mc_punct_op_name(enum mc_punct_op o)
{
    switch (o) {
        case OP_SEMI: return ";"; case OP_COMMA: return ",";
        case OP_DOT: return "."; case OP_COLON: return ":";
        case OP_QUESTION: return "?";
        case OP_LBRACE: return "{"; case OP_RBRACE: return "}";
        case OP_LPAREN: return "("; case OP_RPAREN: return ")";
        case OP_LBRACK: return "["; case OP_RBRACK: return "]";
        case OP_DCOLON: return "::"; case OP_ELLIPSIS: return "...";
        case OP_STAR: return "*"; case OP_AMP: return "&";
        case OP_PIPE: return "|"; case OP_CARET: return "^";
        case OP_TILDE: return "~";
        case OP_SHL: return "<<"; case OP_SHR: return ">>";
        case OP_PLUS: return "+"; case OP_MINUS: return "-";
        case OP_INC: return "++"; case OP_DEC: return "--";
        case OP_ASSIGN: return "="; case OP_EQ: return "==";
        case OP_NEQ: return "!="; case OP_LT: return "<";
        case OP_GT: return ">"; case OP_LE: return "<=";
        case OP_GE: return ">="; case OP_AND: return "&&";
        case OP_OR: return "||"; case OP_NOT: return "!";
        case OP_ADD_ASSIGN: return "+="; case OP_SUB_ASSIGN: return "-=";
        case OP_MUL_ASSIGN: return "*="; case OP_DIV_ASSIGN: return "/=";
        case OP_MOD_ASSIGN: return "%="; case OP_AND_ASSIGN: return "&=";
        case OP_OR_ASSIGN: return "|="; case OP_XOR_ASSIGN: return "^=";
        case OP_SHL_ASSIGN: return "<<="; case OP_SHR_ASSIGN: return ">>=";
        case OP_PERCENT: return "%"; case OP_SLASH: return "/";
        default: return "?";
    }
}

enum mc_token_kind mc_keyword_lookup(const char *name, size_t len)
{
    struct kw { const char *s; enum mc_token_kind k; };
    static const struct kw kws[] = {
        {"package", MTC_KW_PACKAGE}, {"import", MTC_KW_IMPORT},
        {"namespace", MTC_KW_NAMESPACE}, {"class", MTC_KW_CLASS},
        {"copy", MTC_KW_COPY}, {"extends", MTC_KW_EXTENDS},
        {"interface", MTC_KW_INTERFACE}, {"implements", MTC_KW_IMPLEMENTS},
        {"override", MTC_KW_OVERRIDE}, {"enum", MTC_KW_ENUM},
        {"annotation", MTC_KW_ANNOTATION},
        /* transform / from / move / iteration 是**上下文关键字**：只在语法形态明确的位置
         * 由 parser 按文本识别，不进保留字表，可作普通标识符（变量/字段/方法/类名）。保留字共 44 个 */
        {"construct", MTC_KW_CONSTRUCT},
        {"new", MTC_KW_NEW}, {"self", MTC_KW_SELF},
        {"public", MTC_KW_PUBLIC}, {"private", MTC_KW_PRIVATE},
        {"export", MTC_KW_EXPORT}, {"extern", MTC_KW_EXTERN},
        {"final", MTC_KW_FINAL}, {"global", MTC_KW_GLOBAL},
        {"readonly", MTC_KW_READONLY}, {"volatile", MTC_KW_VOLATILE}, {"abstract", MTC_KW_ABSTRACT},
        {"super", MTC_KW_SUPER}, {"throw", MTC_KW_THROW},
        {"try", MTC_KW_TRY}, {"catch", MTC_KW_CATCH},
        {"if", MTC_KW_IF}, {"else", MTC_KW_ELSE},
        {"for", MTC_KW_FOR}, {"while", MTC_KW_WHILE},
        {"foreach", MTC_KW_FOREACH}, {"switch", MTC_KW_SWITCH},
        {"case", MTC_KW_CASE}, {"default", MTC_KW_DEFAULT},
        {"break", MTC_KW_BREAK}, {"continue", MTC_KW_CONTINUE},
        {"return", MTC_KW_RETURN}, {"void", MTC_KW_VOID},
        {"true", MTC_KW_TRUE}, {"false", MTC_KW_FALSE},
        {"null", MTC_KW_NULL}, {"this", MTC_KW_THIS},
        {"library", MTC_KW_LIBRARY},
        {"instance", MTC_KW_INSTANCE},
    };
    size_t i;
    for (i = 0; i < sizeof(kws)/sizeof(kws[0]); i++) {
        if (strlen(kws[i].s) == len &&
            memcmp(kws[i].s, name, len) == 0)
            return kws[i].k;
    }
    return MTC_IDENT;
}

/* ---------- 空白与注释 ---------- */

static void skip_ws_and_comments(mc_lexer *lx)
{
    for (;;) {
        int c = lex_peek_c(lx);
        if (c == -1) return;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            lex_advance(lx); continue;
        }
        if (c == '/' && (lex_peek2(lx) == '/' || lex_peek2(lx) == '*')) {
            if (lex_peek2(lx) == '/') {
                /* 单行 */
                while (lex_peek_c(lx) != -1 && lex_peek_c(lx) != '\n')
                    lex_advance(lx);
            } else {
                /* 块注释（含文档注释，语义等价） */
                lex_advance(lx); lex_advance(lx); /* 吃掉 / * */
                int prev = 0;
                while (lex_peek_c(lx) != -1) {
                    int cc = lex_peek_c(lx);
                    if (prev == '*' && cc == '/') { lex_advance(lx); break; }
                    prev = cc;
                    lex_advance(lx);
                }
            }
            continue;
        }
        return;
    }
}

/* ---------- 下一个 token ---------- */

static mc_token lex_ident_or_keyword(mc_lexer *lx, mc_src_loc loc)
{
    size_t start = lx->pos;
    while (isalnum(lex_peek_c(lx)) || lex_peek_c(lx) == '_')
        lex_advance(lx);
    size_t len = lx->pos - start;
    enum mc_token_kind k = mc_keyword_lookup(lx->src + start, len);
    return mk_token(lx, k, OP_NONE, lx->src + start, len, loc);
}

static mc_token lex_number(mc_lexer *lx, mc_src_loc loc)
{
    size_t start = lx->pos;
    int is_float = 0;
    if (lex_peek_c(lx) == '0' &&
        (lex_peek2(lx) == 'x' || lex_peek2(lx) == 'X' ||
         lex_peek2(lx) == 'b' || lex_peek2(lx) == 'B')) {
        lex_advance(lx); lex_advance(lx); /* 0x / 0b */
        while (isxdigit(lex_peek_c(lx)) || lex_peek_c(lx) == '_')
            lex_advance(lx);
    } else {
        while (isdigit(lex_peek_c(lx)) || lex_peek_c(lx) == '_')
            lex_advance(lx);
        /* 小数或科学计数 */
        if (lex_peek_c(lx) == '.' && isdigit(lex_peek2(lx))) {
            is_float = 1;
            lex_advance(lx);
            while (isdigit(lex_peek_c(lx)) || lex_peek_c(lx) == '_')
                lex_advance(lx);
        }
        if (lex_peek_c(lx) == 'e' || lex_peek_c(lx) == 'E') {
            is_float = 1;
            lex_advance(lx);
            if (lex_peek_c(lx) == '+' || lex_peek_c(lx) == '-')
                lex_advance(lx);
            while (isdigit(lex_peek_c(lx)))
                lex_advance(lx);
        }
    }
    size_t len = lx->pos - start;
    /* 超出 64 位的整数字面量报错：`strtoull` 溢出**饱和到 ULLONG_MAX**，
     * `s64 x = 999999999999999999999;` 会静默变成 18446744073709551615
     * 规范 §2.4 未定义更大范围，本语言标量恒为定宽 64 位
     * 放在词法层：lex_error 首个错误即定且带 line/col，解析层 set_err 会被后续语法错误覆盖 */
    if (!is_float) {
        const char *txt = lx->src + start;
        const char *digits = txt;
        int base = 10;
        if (txt[0] == '0' && (txt[1] == 'x' || txt[1] == 'X')) { base = 16; digits = txt + 2; }
        else if (txt[0] == '0' && (txt[1] == 'b' || txt[1] == 'B')) { base = 2; digits = txt + 2; }
        errno = 0;
        (void)strtoull(digits, NULL, base);
        if (errno == ERANGE)
            lex_error(lx, "integer literal out of range (scalars are fixed-width 64-bit; 规范 2.4 未定义更大范围)");
    }
    return mk_token(lx, is_float ? MTC_FLOAT : MTC_INT, OP_NONE,
                    lx->src + start, len, loc);
}

static int lex_escape(mc_lexer *lx)
{
    /* 调用前已消费 '\' */
    int c = lex_peek_c(lx);
    if (c == -1) return 0;
    lex_advance(lx);
    switch (c) {
        case 'n': case 'r': case 't': case '0':
        case '\\': case '\'': case '"':
            return 1;
        case 'x': {
            if (isxdigit(lex_peek_c(lx))) { lex_advance(lx); }
            if (isxdigit(lex_peek_c(lx))) { lex_advance(lx); }
            return 1;
        }
        default:
            return 1; /* 原样字符，容错处理 */
    }
}

static mc_token lex_char_literal(mc_lexer *lx, mc_src_loc loc)
{
    size_t start = lx->pos;
    lex_advance(lx); /* ' */
    int c = lex_peek_c(lx);
    if (c == '\\') { lex_advance(lx); lex_escape(lx); }
    else if (c == '\'') { /* 空字符，容错 */ }
    else if (c != -1) { lex_advance(lx); }
    if (lex_peek_c(lx) == '\'') lex_advance(lx);
    else lex_error(lx, "unterminated character literal");
    return mk_token(lx, MTC_CHAR, OP_NONE, lx->src + start, lx->pos - start, loc);
}

static mc_token lex_string_literal(mc_lexer *lx, mc_src_loc loc)
{
    size_t start = lx->pos;
    lex_advance(lx); /* " */
    for (;;) {
        int c = lex_peek_c(lx);
        if (c == -1 || c == '\n') {
            lex_error(lx, "unterminated string literal");
            break;
        }
        if (c == '\\') { lex_advance(lx); lex_escape(lx); continue; }
        lex_advance(lx);
        if (c == '"') break;
    }
    return mk_token(lx, MTC_STRING, OP_NONE, lx->src + start, lx->pos - start, loc);
}

static mc_token lex_punct(mc_lexer *lx, mc_src_loc loc)
{
    int c = lex_peek_c(lx);
    int c2 = lex_peek2(lx);

    switch (c) {
        case ';': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_SEMI, ";", 1, loc);
        case ',': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_COMMA, ",", 1, loc);
        case '{': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_LBRACE, "{", 1, loc);
        case '}': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_RBRACE, "}", 1, loc);
        case '(': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_LPAREN, "(", 1, loc);
        case ')': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_RPAREN, ")", 1, loc);
        case '[': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_LBRACK, "[", 1, loc);
        case ']': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_RBRACK, "]", 1, loc);
        case '?': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_QUESTION, "?", 1, loc);
        case '~': lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_TILDE, "~", 1, loc);
        case '@': lex_advance(lx); return mk_token(lx, MTC_AT, OP_NONE, "@", 1, loc);
        case '#': lex_advance(lx); return mk_token(lx, MTC_HASH, OP_NONE, "#", 1, loc);

        case ':':
            if (c2 == ':') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_DCOLON, "::", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_COLON, ":", 1, loc);

        case '.':
            if (c2 == '.' && lex_peek(lx, 2) == '.') {
                lex_advance(lx); lex_advance(lx); lex_advance(lx);
                return mk_token(lx, MTC_PUNCT, OP_ELLIPSIS, "...", 3, loc);
            }
            if (c2 == '*' && 0) { /* 不采用 .* */ }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_DOT, ".", 1, loc);

        case '*':
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_MUL_ASSIGN, "*=", 2, loc); }
            /* 单个 '*'。'**' 由 parser 按上下文组合：
               - char** ：指针的指针 → '*','*'
               - import x.** ：通配符 → '.','*','*' */
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_STAR, "*", 1, loc);

        case '&':
            if (c2 == '&') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_AND, "&&", 2, loc); }
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_AND_ASSIGN, "&=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_AMP, "&", 1, loc);

        case '|':
            if (c2 == '|') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_OR, "||", 2, loc); }
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_OR_ASSIGN, "|=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_PIPE, "|", 1, loc);

        case '^':
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_XOR_ASSIGN, "^=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_CARET, "^", 1, loc);

        case '+':
            if (c2 == '+') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_INC, "++", 2, loc); }
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_ADD_ASSIGN, "+=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_PLUS, "+", 1, loc);

        case '-':
            if (c2 == '-') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_DEC, "--", 2, loc); }
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_SUB_ASSIGN, "-=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_MINUS, "-", 1, loc);

        case '/':
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_DIV_ASSIGN, "/=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_SLASH, "/", 1, loc);

        case '=':
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_EQ, "==", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_ASSIGN, "=", 1, loc);

        case '!':
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_NEQ, "!=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_NOT, "!", 1, loc);

        case '<':
            if (c2 == '<') {
                if (lex_peek(lx, 2) == '=') { lex_advance(lx); lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_SHL_ASSIGN, "<<=", 3, loc); }
                lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_SHL, "<<", 2, loc);
            }
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_LE, "<=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_LT, "<", 1, loc);

        case '>':
            if (c2 == '>') {
                if (lex_peek(lx, 2) == '=') { lex_advance(lx); lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_SHR_ASSIGN, ">>=", 3, loc); }
                lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_SHR, ">>", 2, loc);
            }
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_GE, ">=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_GT, ">", 1, loc);

        case '%':
            if (c2 == '=') { lex_advance(lx); lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_MOD_ASSIGN, "%=", 2, loc); }
            lex_advance(lx); return mk_token(lx, MTC_PUNCT, OP_PERCENT, "%", 1, loc);

        default:
            lex_error(lx, "unexpected character");
            lex_advance(lx);
            return mk_token(lx, MTC_PUNCT, OP_NONE, "", 0, loc);
    }
}

/* ---------- 对外接口 ---------- */

/* '#asm' 函数体 / 内联 asm 语句体：'{' 之后到配对的 '}' 之前逐字作为原文 token
 * 扫描时跳过 # 行注释、C 风格块注释与双引号字符串（其中的花括号不算配对） */
static mc_token lex_brace_body(mc_lexer *lx, mc_src_loc loc, enum mc_token_kind kind, const char *errmsg)
{
    lex_advance(lx);   /* '{' */
    unsigned start_line = lx->line;
    size_t start = lx->pos;
    int depth = 1, block = 0, line_start = 1;
    while (lx->pos < lx->len) {
        int c = (unsigned char)lx->src[lx->pos];
        if (block) {
            if (c == '*' && lx->pos + 1 < lx->len && lx->src[lx->pos + 1] == '/') {
                lex_advance(lx); lex_advance(lx); block = 0; line_start = 0;
            } else {
                if (c == '\n') line_start = 1;
                lex_advance(lx);
            }
            continue;
        }
        if (c == '/' && lx->pos + 1 < lx->len && lx->src[lx->pos + 1] == '*') {
            lex_advance(lx); lex_advance(lx); block = 1; line_start = 0; continue;
        }
        /* 行首 `//` 整行注释：与 GNU as Intel 语法的行首 `//` 一致 */
        if (line_start && c == '/' && lx->pos + 1 < lx->len && lx->src[lx->pos + 1] == '/') {
            while (lx->pos < lx->len && lx->src[lx->pos] != '\n') lex_advance(lx);
            continue;
        }
        if (c == '#') {
            while (lx->pos < lx->len && lx->src[lx->pos] != '\n') lex_advance(lx);
            continue;
        }
        if (c == '\n') { lex_advance(lx); line_start = 1; continue; }
        if (c == ' ' || c == '\t' || c == '\r') { lex_advance(lx); continue; }
        if (c == '"') {
            line_start = 0;
            lex_advance(lx);
            while (lx->pos < lx->len) {
                int d = (unsigned char)lx->src[lx->pos];
                if (d == '\\' && lx->pos + 1 < lx->len) { lex_advance(lx); lex_advance(lx); continue; }
                lex_advance(lx);
                if (d == '"') break;
            }
            continue;
        }
        line_start = 0;
        if (c == '{') depth++;
        else if (c == '}') {
            depth--;
            if (depth == 0) break;
        }
        lex_advance(lx);
    }
    if (depth != 0) {
        lex_error(lx, errmsg);
        return mk_token(lx, kind, OP_NONE, "", 0, loc);
    }
    size_t end = lx->pos;
    lex_advance(lx);   /* '}' */
    mc_token t = mk_token(lx, kind, OP_NONE, lx->src + start, end - start, loc);
    t.body_line = start_line;
    return t;
}

static mc_token lex_asm_body(mc_lexer *lx, mc_src_loc loc)
{
    mc_token t = lex_brace_body(lx, loc, MTC_ASM_BODY, "unterminated '#asm' function body");
    lx->asm_pending = 0;
    return t;
}

static mc_token lex_inline_asm_body(mc_lexer *lx, mc_src_loc loc)
{
    return lex_brace_body(lx, loc, MTC_INLINE_ASM, "unterminated inline asm statement body");
}

/* 当前 position 跳过空白/注释后的下一个字符是否为 '{'（试探后恢复词法状态） */
static int lex_brace_ahead(mc_lexer *lx)
{
    size_t pos = lx->pos;
    unsigned line = lx->line, col = lx->col;
    skip_ws_and_comments(lx);
    int is = lex_peek_c(lx) == '{';
    lx->pos = pos; lx->line = line; lx->col = col;
    return is;
}

/* 读取下一个 token（跳过空白/注释）。返回 token，调用者须 free 其 text */
mc_token mc_lex_next_token(mc_lexer *lx)
{
    skip_ws_and_comments(lx);
    mc_src_loc loc = { lx->line, lx->col };
    int c = lex_peek_c(lx);
    if (c == -1) {
        mc_token t; memset(&t, 0, sizeof t);
        t.kind = MTC_EOF; t.loc = loc;
        return t;
    }
    if (lx->asm_pending && c == '{') return lex_asm_body(lx, loc);
    mc_token t;
    if (isalpha(c) || c == '_') t = lex_ident_or_keyword(lx, loc);
    else if (isdigit(c)) t = lex_number(lx, loc);
    else if (c == '\'') t = lex_char_literal(lx, loc);
    else if (c == '"') t = lex_string_literal(lx, loc);
    else t = lex_punct(lx, loc);
    /* 识别 '#asm'：'#' 后紧跟标识符 asm（空白/注释不计）；
     * 分号或无体成员结束修饰符待定状态，避免吞掉下一个声明的函数体 */
    if (t.kind == MTC_HASH) {
        lx->last_hash = 1;
    } else {
        if (lx->last_hash && t.kind == MTC_IDENT && t.text && strcmp(t.text, "asm") == 0)
            lx->asm_pending = 1;
        lx->last_hash = 0;
        /* 内联 asm 上下文关键字：标识符 asm 后（空白/注释后）紧跟 '{' 才进入原始汇编体；
         * asm(...) 调用、asm 变量/字段名后面不是 '{'，保持普通标识符 */
        if (t.kind == MTC_IDENT && t.text && strcmp(t.text, "asm") == 0 && lex_brace_ahead(lx)) {
            free(t.text);
            skip_ws_and_comments(lx);
            return lex_inline_asm_body(lx, loc);
        }
        if (lx->asm_pending && t.kind == MTC_PUNCT &&
            (t.op == OP_SEMI || t.op == OP_RBRACE))
            lx->asm_pending = 0;
    }
    return t;
}

/* 词法错误查询：返回 1 表示出现错误 */
int mc_lex_has_error(mc_lexer *lx) { return lx->err; }
const char *mc_lex_error(mc_lexer *lx) { return lx->errbuf; }

mc_lexer *mc_lexer_create(const char *src)
{
    mc_lexer *lx = (mc_lexer *)calloc(1, sizeof *lx);
    if (!lx) return NULL;
    lx->src = src;
    lx->len = strlen(src);
    lx->line = 1;
    lx->col = 0;
    return lx;
}

void mc_lexer_destroy(mc_lexer *lx) { free(lx); }
