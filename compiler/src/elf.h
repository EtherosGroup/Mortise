/* elf.h — 直接把后端生成的 Intel 语法汇编文本组装并链接为裸机 Tenon (x86_64) 静态 ELF
 *
 * 取代外部 "gcc -c + ld" 两步：本模块内置一个受限的 x86_64 汇编器 + ELF64 写入器，
 * 只覆盖 mortisec 后端实际发射的指令形式与段指令
 *
 * 输入：mc_codegen() 输出的汇编文本（与传给 gcc 的完全一致）
 * 输出：可执行的 ET_EXEC ELF bytes（malloc 缓冲，含符号表/节表）
 */
#ifndef MORTISE_ELF_H
#define MORTISE_ELF_H

#include <stddef.h>

/* 把 asm 文本组装为 ELF。成功：*out 为新分配缓冲、*outlen 为字节数，返回 0
 * 失败：返回 -1（错误信息写入 errbuf，errlen 字节） */
int mc_elf_assemble(const char *asm_src, size_t srclen,
                    char **out, size_t *outlen,
                    char *errbuf, size_t errlen);

#endif /* MORTISE_ELF_H */
