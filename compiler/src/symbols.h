/* symbols.h — AST 结构化符号导出（`--symbols-json`，LSP 第二阶段的输入）
 *
 * 只走语法树、不做语义分析：输出声明级符号（类/接口/枚举/注解、字段/方法/构造/析构/
 * transform/from/override、顶层函数、枚举常量），带文件与 0-based 行列、容器名
 * 供 `mortise-lsp` 的 documentSymbol / definition / references / rename 使用
 */
#ifndef MORTISE_SYMBOLS_H
#define MORTISE_SYMBOLS_H

#include "ast.h"

/* 返回 malloc 的 JSON 字符串（调用方 free）；内存不足返回 NULL
 * 形如：
 * { "format": "mortise-symbols/1",
 *   "files": ["a.mortise"],
 *   "symbols": [ {"name":"A","kind":"class","file":"a.mortise","line":2,"col":0,
 *                 "container":"","detail":"class A"} ] } */
char *mc_symbols_json(const struct mc_node *root);

#endif /* MORTISE_SYMBOLS_H */
