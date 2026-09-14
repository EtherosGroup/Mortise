/* codegen.h — 后端代码生成：AST → x86_64 汇编（Intel 语法） */
#ifndef MORTISE_CODEGEN_H
#define MORTISE_CODEGEN_H

#include "ast.h"

/* 生成 x86_64 汇编文本（malloc 字符串），失败返回 NULL */
char *mc_codegen(const struct mc_node *root);

#endif /* MORTISE_CODEGEN_H */
