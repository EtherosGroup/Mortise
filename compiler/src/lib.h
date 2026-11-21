/* SPDX-License-Identifier: Apache-2.0 */
/* lib.h — `.lib` 消费侧（规范 15.4 阶段 2）：读库对象文件的 `.mortise` 元数据段，
 * 构造「外部声明表」（is_external 的 AST 节点），供 sema 当外部符号表、codegen 当外部类布局/槽位表
 *
 * 阶段 1（产出侧）已把库单元编成 ET_REL 目标文件 + `.mortise` 文本元数据段
 * 阶段 2 从这里读回符号表（函数签名）+ 类型表（类布局/字段偏移/方法槽/虚表符号），
 * 于是应用单元**不需要库源码**就能解析 `import <库路径>::<成员>`、按元数据做类型检查，
 * 并对库符号照常发射 `call <限定符号名>`（未定义引用由链接器与库对象解析） */
#ifndef MORTISE_LIB_H
#define MORTISE_LIB_H

#include <stddef.h>
#include "ast.h"

/* 加载一个库对象文件（ELF，含 `.mortise` 段）。成功返回 0；
 * 失败返回 -1 并把原因写入 errbuf（文件不可读 / 不是 ELF / 没有 .mortise 段 / 元数据破损）
 * 同一个文件重复加载会被忽略（按规范化后的路径去重） */
int mc_lib_load(const char *path, char *errbuf, size_t errlen);

/* 只读一个库文件的规范路径（元数据 `path` 行），不注册该库 —— 供按规范路径索引目录用
 * 返回 1 命中、0 该文件不是库/没有 path 行、-1 读文件失败 */
int mc_lib_read_path(const char *file, char *out, size_t outn, char *errbuf, size_t errlen);
/* 读库元数据的 `unit` 行（构建该库的源文件路径）：`--prefer-source` 时用于回退源码 */
int mc_lib_read_unit(const char *file, char *out, size_t outn, char *errbuf, size_t errlen);

/* 已加载库的条数（0 = 没有库 → 行为与阶段 1 完全一致） */
int mc_lib_loaded(void);
/* 全部库加载完后调用：补解析跨库父类 / 接口 / 签名类型（依赖闭包内唯一命中才算）；
 * 元数据里有解析不到的类型名时返回 -1 并写 errbuf（坏库必须显式拒绝） */
int mc_lib_link_parents(char *errbuf, size_t errlen);
int mc_lib_count(void);

/* 第 i 个库的外部声明链（mc_class / mc_method，均 is_external=1）与规范路径
 * 每个库的链独立（互不串接），调用方按 lib_count 遍历 */
struct mc_node *mc_lib_decls_of(int i);
/* 库导出的枚举关联数据初始化函数符号（`eninit` 行；无则 NULL）。应用单元在入口调用它 */
const char *mc_lib_enum_init_sym(int i);
const char *mc_lib_path_of(int i);

/* 第 i 个库的依赖清单（元数据 `dep` 行，不含 `runtime`）：调用方据此**传递加载**依赖的库
 * （规范 15.4.2：`import` 解析不到时按路径查库；`--lib A` 应能顺着 A 的 dep 把 B 也读进来） */
const char *mc_lib_file_of(int i);
int mc_lib_ndeps(int i);
/* 本次编译**直接**使用的库（--lib / 按 import 自动发现）；依赖递归加载的库不算
 * 元数据 `dep` 行只写直接依赖（规范 15.4.4「本库 import 了哪些 .lib」） */
void mc_lib_mark_direct(int i);
int  mc_lib_is_direct(int i);

/* 该库构建时的码生选项（`.mortise` 的 `cgopt` 行）；消费侧据此校验一致性（P2） */
int mc_lib_bounds_check(int i);
/* 该库的文件路径（错误消息用） */
const char *mc_lib_file_of(int i);
const char *mc_lib_dep_of(int i, int k);


#endif /* MORTISE_LIB_H */
