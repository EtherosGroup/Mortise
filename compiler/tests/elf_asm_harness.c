/* 汇编器直通夹具：把 asm 文本交给内置汇编器，产出 ELF（用于逐指令比对编码）
 *
 * 两种模式：
 *   harness <in.s> <out.elf>      → 可执行 ELF（mc_elf_assemble）
 *   harness --obj <in.s> <out.o>  → 可链接目标文件 ET_REL（mc_elf_assemble_obj）
 *      对象模式是**库单元**才有的通道：引用未定义外部符号是合法的（留作重定位），
 *      可执行模式会直接报 undefined symbol，故必须单开一条（见 tests/asm/*.obj） */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "elf.h"

int main(int argc, char **argv) {
    int obj = 0;
    if (argc >= 4 && strcmp(argv[1], "--obj") == 0) { obj = 1; argv++; argc--; }
    if (argc < 3) { fprintf(stderr, "usage: harness [--obj] <in.s> <out>\n"); return 2; }
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1); if (fread(buf, 1, (size_t)n, f) != (size_t)n) return 2; buf[n] = 0; fclose(f);
    char *out = NULL; size_t outlen = 0; char err[512] = {0};
    int rc = obj ? mc_elf_assemble_obj(buf, (size_t)n, &out, &outlen, err, sizeof err)
                 : mc_elf_assemble(buf, (size_t)n, &out, &outlen, err, sizeof err);
    if (rc != 0) { fprintf(stderr, "asm error: %s\n", err); return 1; }
    FILE *g = fopen(argv[2], "wb"); fwrite(out, 1, outlen, g); fclose(g);
    return 0;
}
