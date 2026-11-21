/* SPDX-License-Identifier: Apache-2.0 */
/* symbols.h — AST 结构化符号导出（`--symbols-json`，LSP 第二阶段的输入）
 *
 * 只走语法树、不做语义分析：输出声明级符号（类/接口/枚举/注解、字段/方法/构造/析构/
 * transform/from/override、顶层函数、枚举常量），带文件与 0-based 行列、容器名
 * 供 `mortise-lsp` 的 documentSymbol / definition / references / rename 使用
 */
#ifndef MORTISE_SYMBOLS_H
#define MORTISE_SYMBOLS_H

#include "ast.h"
#include "token.h"

/* 返回 malloc 的 JSON 字符串（调用方 free）；内存不足返回 NULL
 * 形如：
 * { "format": "mortise-symbols/1",
 *   "files": ["a.mortise"],
 *   "symbols": [ {"name":"A","kind":"class","file":"a.mortise","line":2,"col":0,
 *                 "container":"","detail":"class A"} ] } */
char *mc_symbols_json(const struct mc_node *root);

/* `--refs-json`：语义引用（sema 在 `mc_sema_set_refs(1)` 后收集）→ JSON
 * 每条：name/file/line/col（出现位置，0-based 行列）+ declFile/declLine/declCol（声明位置）+ kind */
/* `--refs-json`：语义引用 + 调用边。doc_file 非 NULL 时只导出该文件的引用（`--refs-doc-only`，LSP 用：
 * 只关心当前文档，额外输入（工作区/随附 stdlib）仅用于把声明位置解析到源码） */
char *mc_refs_json(const struct mc_node *root, const char *doc_file);

/* `--tokens-json`：词法 token 导出（LSP semanticTokens 用；不做语法/语义分析）
 * files/toks/counts 一一对应（多文件合并导出）；返回 malloc 的 JSON（调用方 free） */
char *mc_tokens_json(const char *const *files, const mc_token *const *toks,
                     const int *counts, int nfiles);

#endif /* MORTISE_SYMBOLS_H */
