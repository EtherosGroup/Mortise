/* SPDX-License-Identifier: Apache-2.0 */
/* elf.h — 直接把后端生成的 Intel 语法汇编文本组装为可执行产物
 *
 * 取代外部 "gcc -c + ld" 两步：本模块内置一个受限的 x86_64 汇编器 +
 * ELF64 写入器（ET_EXEC / ET_REL / ET_DYN）与 PE32+ 写入器，
 * 只覆盖 mortisec 后端实际发射的指令形式与段指令
 *
 * 输入：mc_codegen() 输出的汇编文本（与传给 gcc 的完全一致）
 * 输出：可执行 ELF / COFF 目标 / 共享对象 / PE32+ bytes（malloc 缓冲）
 */
#ifndef MORTISE_ELF_H
#define MORTISE_ELF_H

#include <stddef.h>

/* 目标平台（--target）：0 = host（默认，Linux 宿主 exit(60)），1 = tenon（SYS_EXIT(28)）
 * 只影响汇编文本里 hlt 的替换序列 */
void mc_elf_set_target(int t);

/* 把 asm 文本组装为 ELF。成功：*out 为新分配缓冲、*outlen 为字节数，返回 0
 * 失败：返回 -1（错误信息写入 errbuf，errlen 字节） */
int mc_elf_assemble(const char *asm_src, size_t srclen,
                    char **out, size_t *outlen,
                    char *errbuf, size_t errlen);

/* 把 asm 文本组装为**可链接目标文件**（ET_REL，规范 15.4）：可执行单元产出 `.o` 供 `ld` 链接；
 * 库单元（无 `main`）产出 `.o` 并带 `.mortise` 元数据段，运行时符号留作未定义外部引用
 * 成功：*out 为新分配缓冲、*outlen 为字节数，返回 0；失败：返回 -1（错误写入 errbuf） */
int mc_elf_assemble_obj(const char *asm_src, size_t srclen,
                        char **out, size_t *outlen,
                        char *errbuf, size_t errlen);

/* 把 asm 文本组装为**共享对象**（ET_DYN，规范 15.4.3 的 `.lib` 产物形态）：
 * 节 = .text/.rodata/.data/.bss/.dynsym/.dynstr/.mortise + .rela.dyn
 * 运行期动态绑定由 loader 完成（不在本仓库），故这里只保证结构合法、导出符号齐全、元数据可读
 * 成功：*out 为新分配缓冲、*outlen 为字节数，返回 0；失败：返回 -1（错误写入 errbuf） */
int mc_elf_assemble_shared(const char *asm_src, size_t srclen,
                           char **out, size_t *outlen,
                           char *errbuf, size_t errlen);

/* 把 asm 文本组装为 **PE32+ 可执行文件**（--target windows --elf，docs/14 P2）：
 * 镜像基址 0x140000000、subsystem 3（console）、入口 _start、5 个节
 * （.text/.rdata/.data/.bss/.idata）、导入表只有 KERNEL32 的
 * ExitProcess / GetStdHandle / WriteFile；固定基址、无 .reloc
 * 成功：*out 为新分配缓冲、*outlen 为字节数，返回 0；失败：返回 -1（错误写入 errbuf） */
int mc_pe_assemble(const char *asm_src, size_t srclen,
                   char **out, size_t *outlen,
                   char *errbuf, size_t errlen);

#endif /* MORTISE_ELF_H */
