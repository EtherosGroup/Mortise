/* SPDX-License-Identifier: Apache-2.0 */
/* codegen.h — 后端代码生成：AST → x86_64 汇编（Intel 语法） */
#ifndef MORTISE_CODEGEN_H
#define MORTISE_CODEGEN_H

#include "ast.h"

/* 生成 x86_64 汇编文本（malloc 字符串），失败返回 NULL */
char *mc_codegen(const struct mc_node *root);

/* 调试开关：数组下标越界检查（依赖 `new T[...]` 与字符串常量的长度头 [base-8]）
 * 默认关闭；开启后越界访问调用 `__bounds_fail` 并以退出码 134 结束 */
void mc_codegen_set_bounds_check(int on);
void mc_codegen_set_nil_check(int on);
void mc_codegen_set_check_leaks(int on);
/* 运行时堆大小（字节；默认 1 MiB；`--heap-size` 可配） */
void mc_codegen_set_heap_size(long bytes);

/* 库单元模式（规范 15.4.1）：不发射 `_start` 与运行时实现，运行时符号留作未定义外部引用
 * （由应用单元或 loader 提供），并额外发射 `.mortise` 元数据段 */
void mc_codegen_set_library(int on);
/* 生成文本引用的运行时符号：`emit_runtime` 定义的符号集合，与 `dep runtime` 同口径
 * 返回 malloc 的符号名数组（按名字排序），*count 为个数；无引用返回 NULL */
char **mc_codegen_runtime_refs(const char *src, int *count);
/* 调试信息（`-g`/`--debug`）：产出 `.file`/`.loc` 汇编行号指令（DWARF `.debug_line` 的输入） */
void mc_codegen_set_debug(int on);
/* 汇编文本层函数体去重（ICF，P1）：程序单元默认开启；`--no-icf` 关闭，`-g` 自动跳过
 * 见 src/icf.c 与 */
void mc_codegen_set_icf(int on);
/* 汇编文本层窥孔优化（P2）：程序单元默认开启；--no-opt 关闭 */
void mc_codegen_set_opt(int on);

/* 目标平台（`--target`）：
 *   MC_TARGET_HOST （默认）Linux 宿主语义：_start 读栈上 argc/argv/envp，退出用 __NR_exit(60)
 *   MC_TARGET_TENON   Tenon 内核用户态：Tenon 的 ELF 加载器（kernel/elf/elf.c）只设置
 *                     rip=e_entry 与 rsp=栈顶-8，**不构造 argc/argv**；退出用 SYS_EXIT(28)，
 *                     控制台输出用 SYS_MORTISE_WRITE(11)（NUL 结尾字符串）
 *   MC_TARGET_WINDOWS PE32+：加载器不构造 argc/argv；退出用 KERNEL32!ExitProcess，
 *                     控制台输出用 KERNEL32!GetStdHandle + WriteFile（IAT 槽 __imp_*）
 * 差异只影响入口与运行时致命路径的少量汇编；语言语义与生成代码主体完全一致 */
#define MC_TARGET_HOST  0
#define MC_TARGET_TENON 1
#define MC_TARGET_WINDOWS 2   /* PE32+ 可执行（--elf，docs/14 P2） */
void mc_codegen_set_target(int t);

#endif /* MORTISE_CODEGEN_H */
