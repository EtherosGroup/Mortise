/* SPDX-License-Identifier: Apache-2.0 */
/* sema.h — Mortise 语义 / 类型检查器
 *
 * 阶段：在语法分析（AST）之后、代码生成之前运行
 * 职责：符号收集、类型解析、表达式/语句类型检查、错误报告（带源码位置）
 *
 * 当前范围（第一版）：
 *  - 基础类型 + 类类型 + 指针/引用/数组
 *  - 顶层函数 / 类（字段、方法、构造、析构、transform/from）
 *  - 表达式：字面量、标识符、一元/二元/三元、赋值、调用、成员访问、new、显式转换
 *  - 语句：变量声明、if/while/for/foreach/switch/return/throw/try-catch、块
 *  - 错误：未定义符号、类型不匹配、参数数量/类型不符、return 类型不符等
 */
#ifndef MORTISE_SEMA_H
#define MORTISE_SEMA_H

#include "ast.h"

/* 对翻译单元做语义/类型检查。返回错误数（0 = 无错误）
 * 错误逐条打印到 stderr（含 行:列 与描述） */
/* 语言警告（默认关闭；`--warnings` 打开）：不影响退出码 */
void mc_sema_set_warnings(int on);
/* 已发出的警告条数（`--warnings-as-errors` 用；每次 mc_sema_check 归零） */
int mc_sema_warning_count(void);

/* 调用边收集（`--refs-json` 的 calls 数组；随 `mc_sema_set_refs(1)` 一起启用） */
const struct mc_call_edge *mc_sema_call_edges(void);
void mc_sema_free_calls(void);

/* 语义引用收集（`--refs-json`）：关闭时零开销；开启后记录解析成功的标识符出现位置 → 声明位置 */
void mc_sema_set_refs(int on);
/* 只收集**调用边**（`--gc` 的可达性数据源）：不建引用位置表，比 set_refs 轻 */
void mc_sema_set_calls(int on);
const struct mc_ref *mc_sema_refs(void);
void mc_sema_free_refs(void);
int mc_sema_check(const struct mc_node *root);

/* 泛型类实例上下文（sema 建、codegen 取用）：把已单态化的泛型方法实例挂到特化类的成员链
 * decl = 被特化的声明类（配对按「声明类 + 类型实参」）；没有对应实例上下文
 * （该类没有调用过泛型方法）时是空操作；同一特化类只调用一次 */
void mc_sema_attach_class_insts(struct mc_class *spec, const struct mc_class *decl);

/* 文件词干（与文件局部符号的前缀同规则，见 sema.c 的 mc_file_stem） */
void mc_file_stem(const char *file, char *buf, size_t bufn);

/* 文件词干覆盖：同一次调用里同名输入文件由驱动层分配不同的词干（加路径哈希后缀）
 * 注册后该文件的文件局部符号前缀改用覆盖值；未注册的文件走 mc_file_stem 默认规则 */
void mc_sema_set_file_stem(const char *file, const char *stem);

#endif /* MORTISE_SEMA_H */
