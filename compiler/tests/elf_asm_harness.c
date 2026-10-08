/* 汇编器直通夹具：把 asm 文本交给内置汇编器，产出 ELF（用于逐指令比对编码） */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int mc_elf_assemble(const char *asm_src, size_t srclen, char **out, size_t *outlen, char *errbuf, size_t errlen);
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: asmh in.s out.elf\n"); return 2; }
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1); if (fread(buf, 1, (size_t)n, f) != (size_t)n) return 2; buf[n] = 0; fclose(f);
    char *out = NULL; size_t outlen = 0; char err[512] = {0};
    if (mc_elf_assemble(buf, (size_t)n, &out, &outlen, err, sizeof err) != 0) { fprintf(stderr, "asm error: %s\n", err); return 1; }
    FILE *g = fopen(argv[2], "wb"); fwrite(out, 1, outlen, g); fclose(g);
    return 0;
}
