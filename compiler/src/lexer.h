/* SPDX-License-Identifier: Apache-2.0 */
/* lexer.h — Mortise 词法分析器对外 API */
#ifndef MORTISE_LEXER_H
#define MORTISE_LEXER_H

#include <stdlib.h>
#include "token.h"

typedef struct mc_lexer mc_lexer;

/* 创建词法分析器（src 需要在此对象生命周期内保持有效） */
mc_lexer *mc_lexer_create(const char *src);
void      mc_lexer_destroy(mc_lexer *lx);

/* 读取下一个 token；返回的 token 的 text 由调用者 free */
mc_token mc_lex_next_token(mc_lexer *lx);

/* 词法错误诊断 */
int         mc_lex_has_error(mc_lexer *lx);
const char *mc_lex_error(mc_lexer *lx);

/* 便捷：释放 token text（用于 MTC_IDENT/字符串/数值等） */
static inline void mc_token_free(mc_token *t)
{
    if (t->text) { free(t->text); t->text = NULL; }
}

#endif /* MORTISE_LEXER_H */
