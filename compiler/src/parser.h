/* SPDX-License-Identifier: Apache-2.0 */
/* parser.h — Mortise 语法分析器对外 API */
#ifndef MORTISE_PARSER_H
#define MORTISE_PARSER_H

#include "ast.h"
#include "token.h"

typedef struct mc_parser mc_parser;

/* 将 token 数组解析为翻译单元（顶层声明列表）；返回链表头（或 NULL）
 * 解析错误时返回 NULL，可查询错误信息 */
struct mc_node *mc_parse(const mc_token *toks, int ntok);

const char *mc_parser_error(void);
int         mc_parser_has_error(void);

#endif /* MORTISE_PARSER_H */
