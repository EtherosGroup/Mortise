/* SPDX-License-Identifier: Apache-2.0 */
/* elf.c — 受限 x86_64 汇编器 + ELF64(ET_EXEC) 写入器
 *
 * 只识别 mortisec 后端（src/codegen.c）发射的指令/段指令形式；两遍扫描：
 *   第一遍统计各段大小并记录符号地址；第二遍编码机器码
 * 产出静态可执行 ELF，入口 _start，两个 PT_LOAD：
 *   段 A(RX) .text；段 B(RW) .rodata+.data+.bss（bss 无文件内容，仅加长 memsz）
 */
#include "elf.h"

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <stdarg.h>

struct asm_err { char buf[512]; };
static void aerr(struct asm_err *e, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    vsnprintf(e->buf, sizeof e->buf, fmt, ap);
    va_end(ap);
}

/* ---------- 字节缓冲 ---------- */
struct abuf { unsigned char *d; size_t len, cap; };
static void apush(struct abuf *b, unsigned char c)
{
    if (b->len == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        unsigned char *nd = (unsigned char *)realloc(b->d, b->cap);
        if (!nd) {   /* 段缓冲 realloc 失败：退出 */
            fprintf(stderr, "assembler error: out of memory\n");
            exit(1);
        }
        b->d = nd;
    }
    b->d[b->len++] = c;
}
static void abytes(struct abuf *b, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) apush(b, q[i]);
}
static void wr64_le(void *p, uint64_t v) { for (int i = 0; i < 8; i++) ((unsigned char *)p)[i] = (unsigned char)(v >> (8 * i)); }
static uint64_t rd64_le(const void *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | ((const unsigned char *)p)[i];
    return v;
}
static void wr32_le(void *p, uint32_t v) { for (int i = 0; i < 4; i++) ((unsigned char *)p)[i] = (unsigned char)(v >> (8 * i)); }
static void wr16_le(void *p, uint16_t v) { for (int i = 0; i < 2; i++) ((unsigned char *)p)[i] = (unsigned char)(v >> (8 * i)); }

/* ---------- 段 ---------- */
enum skind { S_TEXT, S_RODATA, S_DATA, S_BSS, S_META, S_COUNT };
#define AS_MAX_SECTIONS 64
/* 节描述：名字、SHF_* 标志（W=1 A=2 X=4）、是否 NOBITS、节对齐 */
struct secinfo { const char *name; int flags; int nobits; uint64_t align; };

/* ---------- 符号 ---------- */
struct asym { char *name; uint64_t addr; int sec; int defined, global, weak;
              int defpass;   /* 在**哪一遍**被定义（1/2）：两遍汇编都会重新定义，只有同遍内重复才算错 */ 
              struct asym *next; };
/* 重定位（ET_REL 目标文件用，规范 15.4）：目标要么是符号（sym != NULL），
 * 要么是**节符号 + 加数**（本地 `.L*` 符号跨段引用时用它，避免把本地符号塞进符号表） */
struct areloc {
    uint64_t off;              /* 段内偏移（重定位字段所在位置 P） */
    int sec;                   /* 引用所在段 */
    int type;                  /* R_X86_64_* */
    int64_t addend;
    char *sym;                 /* 目标符号名；NULL → 目标为 tsec 节符号 */
    int tsec;                  /* 目标节（sym == NULL 时有效） */
    struct areloc *next;
};

struct dbgline {
    uint64_t off;
    int sec, file, line, col;
    struct dbgline *next;
};
struct asctx {
    struct abuf sec[AS_MAX_SECTIONS], count[AS_MAX_SECTIONS];
    struct secinfo sinfo[AS_MAX_SECTIONS];
    int nsec;
    /* 调试行号：`.file` 表 + `.loc` 事件（第一遍记录，供 .debug_line 生成） */
    char *dbg_files[64];
    int dbg_nfiles;
    struct dbgline *dlines;
    struct asym *syms;
    enum skind cur;
    uint64_t base[AS_MAX_SECTIONS];
    int error;
    int real;                  /* 是否处于第二遍（编码） */
    struct asm_err *err;       /* 当前错误缓冲（未定义符号报错用） */
    int obj;                   /* 目标文件模式（ET_REL）：登记重定位、段基址全 0 */
    int asm_line;              /* 当前处理的行号（1 起；错误信息追加位置） */
    int block_comment;         /* 跨行的 C 风格块注释状态 */
    struct areloc *relocs;
};

/* x86_64 重定位类型 */
#define R_X86_64_64_    1
#define R_X86_64_PC32_  2
#define R_X86_64_PLT32_ 4

/* 符号引用的 rel32 位移发射（定义在下方：需要 here/out_rel/sym_addr） */
static void emit_rel32_sym(struct asctx *c, struct abuf *ab, const char *name, int reltype, int tail);
static char *replace_hlt(char *src, size_t srclen);

/* 目标平台（0 = host，1 = tenon）：只决定 hlt 的替换序列，由 main.c 在汇编前设置 */
static int g_elf_target;
void mc_elf_set_target(int t) { g_elf_target = t; }

static struct asym *find_sym(struct asctx *c, const char *name)
{
    for (struct asym *s = c->syms; s; s = s->next)
        if (strcmp(s->name, name) == 0) return s;
    return NULL;
}
/* 符号地址；**第二遍**若符号找不到（或只有 .global 没有定义）就报错：
 * 未定义符号被静默编成地址 0 时，`call 0` 运行期崩、`lea rax,[rip+sym]` 指向基址，
 * 符号名写错（如命名空间 mangle 漏改一处）会被藏到运行期
 * 第一遍（real==0）不报错：符号表尚未收集完，前向引用合法 */
static uint64_t sym_addr(struct asctx *c, const char *name)
{
    struct asym *s = find_sym(c, name);
    if (!s || !s->defined) {
        if (c->real && c->err && !c->err->buf[0])
            aerr(c->err, "undefined symbol '%s'", name);
        return 0;
    }
    return s->addr;
}
static void def_sym(struct asctx *c, const char *name, uint64_t addr, int sec)
{
    struct asym *s = find_sym(c, name);
    /* 同一符号定义两次报错：静默覆盖会丢掉 ELF 里前一份实现，而 GNU as 报
     * "symbol already defined"，两条路径行为不一致且前者是**静默错编**
     * `.` 开头的局部标签（`.L*`/`.LEN_*`/`.LS*`）允许重复定义，与本项目的发射约定一致 */
    int pass = c->real ? 2 : 1;
    if (s && s->defined && s->defpass == pass && name[0] != '.') {
        if (c->err && !c->err->buf[0]) aerr(c->err, "duplicate symbol '%s'", name);
        return;
    }
    if (!s) { s = (struct asym *)calloc(1, sizeof *s); s->name = strdup(name); s->next = c->syms; c->syms = s; }
    s->addr = addr; s->sec = sec; s->defined = 1; s->defpass = pass;
}
static void glob_sym(struct asctx *c, const char *name)
{
    struct asym *s = find_sym(c, name);
    if (!s) { s = (struct asym *)calloc(1, sizeof *s); s->name = strdup(name); s->next = c->syms; c->syms = s; }
    s->global = 1;
}

static void weak_sym(struct asctx *c, const char *name)
{
    glob_sym(c, name);
    struct asym *s = find_sym(c, name);
    if (s) s->weak = 1;
}

/* 当前绝对地址 = 段基址 + 缓冲内偏移 */
static uint64_t here(struct asctx *c, struct abuf *cur) { return c->base[(int)c->cur] + cur->len; }

/* ---------- 操作数 ---------- */
enum otype { OT_REG, OT_XMM, OT_YMM, OT_IMM, OT_MEM, OT_SYM, OT_CR, OT_SEG };
struct oper {
    enum otype type;
    int reg;        /* 通用 0..7 或 xmm 0..7 */
    int size;       /* 寄存器/内存宽度：1/2/4/8 */
    int64_t imm;
    int base;       /* 内存基址 0..7 或 -1 */
    int index;      /* 内存变址 0..7 或 -1（[base + index*scale]） */
    int scale;      /* 变址比例 1/2/4/8 */
    int64_t disp;   /* 位移：收窄成 int 会在解析处静默截断（`[rbp+4294967296]` 变 0） */
    int is_rip;     /* 内存为 RIP 相对 */
    char sym[256];  /* RIP 相对或裸符号名 */
};

static int reg_code_and_size(const char *n, int *size)
{
    struct { const char *n; int c; int sz; } t[] = {
        {"rax",0,8},{"eax",0,4},{"al",0,1},{"ax",0,2},
        {"rcx",1,8},{"ecx",1,4},{"cl",1,1},{"cx",1,2},
        {"rdx",2,8},{"edx",2,4},{"dl",2,1},{"dx",2,2},
        {"rbx",3,8},{"ebx",3,4},{"bl",3,1},{"bx",3,2},
        {"rsp",4,8},{"esp",4,4},{"spl",4,1},{"sp",4,2},
        {"rbp",5,8},{"ebp",5,4},{"bpl",5,1},{"bp",5,2},
        {"rsi",6,8},{"esi",6,4},{"sil",6,1},{"si",6,2},
        {"rdi",7,8},{"edi",7,4},{"dil",7,1},{"di",7,2},
        /* r8–r15：System V 第 5/6 个整数实参用 r8/r9（方法调用的 this 占 rdi），
           缺少它们会让「5 个以上整型形参」的函数在 --elf 路径直接汇编失败 */
        {"r8",8,8},{"r8d",8,4},{"r8b",8,1},{"r8w",8,2},
        {"r9",9,8},{"r9d",9,4},{"r9b",9,1},{"r9w",9,2},
        {"r10",10,8},{"r10d",10,4},{"r10b",10,1},{"r10w",10,2},
        {"r11",11,8},{"r11d",11,4},{"r11b",11,1},{"r11w",11,2},
        {"r12",12,8},{"r12d",12,4},{"r12b",12,1},{"r12w",12,2},
        {"r13",13,8},{"r13d",13,4},{"r13b",13,1},{"r13w",13,2},
        {"r14",14,8},{"r14d",14,4},{"r14b",14,1},{"r14w",14,2},
        {"r15",15,8},{"r15d",15,4},{"r15b",15,1},{"r15w",15,2},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (strcmp(n, t[i].n) == 0) { if (size) *size = t[i].sz; return t[i].c; }
    return -1;
}

/* 读纯十进制立即数直到结尾（允许首尾空白）；失败返回 -1 */
static int parse_imm_full(const char *s, long long *out)
{
    while (*s && isspace((unsigned char)*s)) s++;
    const char *q = s;
    if (*q == '+' || *q == '-') q++;
    if (!isdigit((unsigned char)*q)) return -1;
    errno = 0;
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (end == s || errno == ERANGE) return -1;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end) return -1;
    *out = v;
    return 0;
}

/* 解析内存 "[...]"（inner 为 [] 内文本），返回 0 成功 */
static int parse_mem(const char *inner, struct oper *o)
{
    o->type = OT_MEM; o->base = -1; o->index = -1; o->scale = 1;
    while (*inner && isspace((unsigned char)*inner)) inner++;
    size_t L = strlen(inner);
    while (L > 0 && isspace((unsigned char)inner[L-1])) L--;
    char buf[256]; if (L >= sizeof buf) L = sizeof buf - 1;
    memcpy(buf, inner, L); buf[L] = 0;
    /* [rip + sym] / [rip] */
    if (strncmp(buf, "rip", 3) == 0) {
        o->is_rip = 1;
        const char *p = buf + 3;
        while (*p && (isspace((unsigned char)*p) || *p == '+')) p++;
        while (isspace((unsigned char)*p)) p++;
        snprintf(o->sym, sizeof o->sym, "%s", p);
        return 0;
    }
    /* [reg ± disp] */
    {
        char *plus = strchr(buf, '+');
        char *minus = strchr(buf, '-');
        char *sep = NULL; int neg = 0;
        if (plus) sep = plus;
        if (minus && (!sep || minus < sep)) { sep = minus; neg = 1; }
        if (sep) {
            char rname[64]; size_t rl = (size_t)(sep - buf);
            while (rl > 0 && isspace((unsigned char)buf[rl-1])) rl--;
            if (rl >= sizeof rname) rl = sizeof rname - 1;
            memcpy(rname, buf, rl); rname[rl] = 0;
            int sz; int rc = reg_code_and_size(rname, &sz);
            if (rc < 0) return -1;
            const char *dv = sep + 1;
            while (*dv && isspace((unsigned char)*dv)) dv++;
            if (neg && *dv == '-') dv++;
            while (*dv && isspace((unsigned char)*dv)) dv++;  /* 允许 "[rbp - 16]" */
            /* [base + index] / [base + index*scale]：把 index 当 disp 解析会静默丢变址，
             * `lea rsi,[rdi+rdx]` 变成 `lea rsi,[rdi]`，堆分配器合并逻辑因此失效 */
            if (!neg) {
                char tok[64]; size_t tl = 0;
                while (dv[tl] && dv[tl] != '+' && dv[tl] != '-' && !isspace((unsigned char)dv[tl]) &&
                       tl < sizeof tok - 1) { tok[tl] = dv[tl]; tl++; }
                tok[tl] = 0;
                if (tl) {
                    int sc = 1;
                    char *star = strchr(tok, '*');
                    if (star) {
                        long long scv = 0;
                        if (parse_imm_full(star + 1, &scv) != 0) return -1;
                        if (scv != 2 && scv != 4 && scv != 8) return -1;
                        *star = 0;
                        sc = (int)scv;
                    }
                    int sz2; int rcx2 = reg_code_and_size(tok, &sz2);
                    if (rcx2 >= 0 && (tl > 0)) {
                        o->base = rc; o->disp = 0;
                        o->index = rcx2;
                        o->scale = (sc == 2 || sc == 4 || sc == 8) ? sc : 1;
                        const char *rest = dv + tl;
                        while (*rest && isspace((unsigned char)*rest)) rest++;
                        if (*rest == '+' || *rest == '-') {
                            int n2 = (*rest == '-');
                            long long d = 0;
                            if (parse_imm_full(rest + 1, &d) != 0) return -1;
                            o->disp = n2 ? -d : d;
                        } else if (*rest) return -1;
                        return 0;
                    }
                }
            }
            {
                long long d = 0;
                if (parse_imm_full(dv, &d) != 0) return -1;
                o->base = rc; o->disp = neg ? -d : d;
            }
            return 0;
        }
    }
    /* [reg] 或 [符号] */
    int sz; int rc = reg_code_and_size(buf, &sz);
    if (rc >= 0) { o->base = rc; o->disp = 0; return 0; }
    o->is_rip = 1; snprintf(o->sym, sizeof o->sym, "%s", buf); return 0;
}

/* 解析一个操作数（字符串 s，可能含前导空白），成功后返回指针推进到结尾
 * 支持：立即数、寄存器、xmm、[内存]、裸符号 */
/* parse_oper 里立即数超出 64 位时置位；process_line 外层统一报错
 * （parse_oper 没有错误通道，用粘滞标志比给十几处调用点加参数更稳） */
static int g_imm_overflow;

static int parse_oper(const char *s, struct oper *o)
{
    memset(o, 0, sizeof *o);
    o->base = -1; o->index = -1; o->size = 0;
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return -1;
    /* 可选 '$' 立即数前缀（`int $0x80`）；GNU as 的 Intel 语法不带 '$' */
    if (*s == '$' && (isdigit((unsigned char)s[1]) || s[1] == '-')) {
        s++;
        while (*s && isspace((unsigned char)*s)) s++;
    }
    /* 立即数：用**无符号 64 位**解析 + 自己处理符号
     * strtoll 把 `mov rax, 18446744073709551615`（u64 上限）饱和成 INT64_MAX →
     * 位模式成 0x7FFF…（`shr rax, 63` 得 0，GNU as 得 1）—— 静默错值
     * 超出 64 位（含 `-2^63` 以下）置 g_imm_overflow，由 process_line 外层统一报错（与 GNU as 一致） */
    if (*s == '-' || isdigit((unsigned char)*s)) {
        int neg = (*s == '-');
        const char *digits = neg ? s + 1 : s;
        /* `0x…` / `0b…` 前缀：`strtoull(digits, NULL, 10)` 只读到前导 `0`，
         * 于是 `mov rdi, 0x10F00` 被**静默编成 0**（GNU as 得 69376）；codegen 目前发出的
         * 立即数都是十进制，但用户手写汇编与未来需要十六进制常量的场景都会中招 */
        int ibase = 10;
        if (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) { ibase = 16; digits += 2; }
        else if (digits[0] == '0' && (digits[1] == 'b' || digits[1] == 'B')) { ibase = 2; digits += 2; }
        errno = 0;
        unsigned long long uv = strtoull(digits, NULL, ibase);
        /* 判据与 GNU as 逐条校准过：幅度 ≤ 2^64-1 一律接受（负值按模 2^64 绕回，例如
         * `-18446744073709551615` 编成 1），幅度 ≥ 2^64 才拒绝 —— 那正好是 strtoull 的 ERANGE
         * 不额外限制 `-2^63` 以下：GNU as 接受 `-9223372036854775809` */
        if (errno == ERANGE)
            g_imm_overflow = 1;
        o->type = OT_IMM;
        /* 取负走**无符号**运算：`-(int64_t)uv` 在 uv == 2^63（即源码里的 -9223372036854775808）时
         * 是对 INT64_MIN 取负 → UB（UBSan 报 "negation … cannot be represented"）
         * 无符号取负得到同一位置模式，且没有未定义行为 */
        o->imm = neg ? (int64_t)(0ULL - uv) : (int64_t)uv;
        return 0;
    }
    /* 内存 */
    if (*s == '[') {
        const char *r = strchr(s + 1, ']');
        if (!r) return -1;
        char inner[256]; size_t L = (size_t)(r - (s + 1));
        if (L >= sizeof inner) L = sizeof inner - 1;
        memcpy(inner, s + 1, L); inner[L] = 0;
        return parse_mem(inner, o);
    }
    /* 寄存器 / xmm / 符号（读一个单词） */
    {
        char tok[256]; size_t i = 0;
        while (s[i] && !isspace((unsigned char)s[i]) && s[i] != ',' && i < sizeof tok - 1) { tok[i] = s[i]; i++; }
        tok[i] = 0;
        if (strncmp(tok, "xmm", 3) == 0 && isdigit((unsigned char)tok[3])) {
            char *end = NULL;
            long n = strtol(tok + 3, &end, 10);
            if (end && *end == 0 && n >= 0 && n <= 15) { o->type = OT_XMM; o->reg = (int)n; return 0; }
            return -1;
        }
        if (strncmp(tok, "ymm", 3) == 0 && isdigit((unsigned char)tok[3])) {
            char *end = NULL;
            long n = strtol(tok + 3, &end, 10);
            if (end && *end == 0 && n >= 0 && n <= 15) { o->type = OT_YMM; o->reg = (int)n; return 0; }
            return -1;
        }
        if (tok[0] == 'c' && tok[1] == 'r' && isdigit((unsigned char)tok[2])) {
            char *end = NULL;
            long n = strtol(tok + 2, &end, 10);
            if (end && *end == 0 && n >= 0 && n <= 15) { o->type = OT_CR; o->reg = (int)n; o->size = 8; return 0; }
        }
        if (strcmp(tok, "es") == 0) { o->type = OT_SEG; o->reg = 0; o->size = 2; return 0; }
        if (strcmp(tok, "cs") == 0) { o->type = OT_SEG; o->reg = 1; o->size = 2; return 0; }
        if (strcmp(tok, "ss") == 0) { o->type = OT_SEG; o->reg = 2; o->size = 2; return 0; }
        if (strcmp(tok, "ds") == 0) { o->type = OT_SEG; o->reg = 3; o->size = 2; return 0; }
        if (strcmp(tok, "fs") == 0) { o->type = OT_SEG; o->reg = 4; o->size = 2; return 0; }
        if (strcmp(tok, "gs") == 0) { o->type = OT_SEG; o->reg = 5; o->size = 2; return 0; }
        int sz; int rc = reg_code_and_size(tok, &sz);
        if (rc >= 0) { o->type = OT_REG; o->reg = rc; o->size = sz; return 0; }
        o->type = OT_SYM; snprintf(o->sym, sizeof o->sym, "%s", tok); return 0;
    }
}

/* 剥离 "qword ptr" 等前缀，返回宽度（字节），失败0 */
static int strip_ptr(const char **s)
{
    const char *p = *s;
    while (*p && isspace((unsigned char)*p)) p++;
    struct { const char *n; int sz; } t[] = {
        {"ymmword ptr ",32},{"xmmword ptr ",16},{"oword ptr ",16},{"ymmword ",32},
        {"qword ptr ",8},{"dword ptr ",4},{"word ptr ",2},{"byte ptr ",1},{"qword ",8},{"byte ",1},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        size_t L = strlen(t[i].n);
        if (strncmp(p, t[i].n, L) == 0) { *s = p + L; return t[i].sz; }
    }
    *s = p;
    return 0;
}

/* ---------- ModRM / SIB / 位移 ---------- */
/* RIP 相对 disp32 之后的**尾部长**：默认 0（disp32 是最后字段）
 * 3 操作数 imul 的内存形式在 disp32 之后还有立即数，需临时置位 */
static int g_rip_tail = 0;

static void enc_mem(struct asctx *c, struct abuf *ab, int regf, const struct oper *m)
{
    /* ModRM.reg 只有 3 位：regf 为 r8–r15（8–15）时**掩到低 3 位**，
     * 高位溢进 mod 字段（mod 变 11 → 当成寄存器操作数、disp32 丢失）
     * 症状：`mov r8, [rbp-192]` 编成 `mov r8, rbp` 随后指令流失步 */
    regf &= 7;
    if (m->is_rip) {
        apush(ab, (unsigned char)((0 << 6) | (regf << 3) | 5));   /* mod=00 rm=101 */
        emit_rel32_sym(c, ab, m->sym, R_X86_64_PC32_, g_rip_tail);   /* disp32 字段（RIP 相对）；g_rip_tail 见下 */
        return;
    }
    /* disp32 字段是**符号扩展**的 32 位：越界报错；`(int)` 解析 + 低 4 字节照写会
     * 把 `[rbp+4294967296]` / `[rbp+2147483648]` / `[rbp+4294967295]` 静默编出错值，而 GNU as 一律拒绝
     * `[rbp-2147483648]` 与 `[rbp+2147483647]` 两边都接受 */
    if (m->disp < -2147483648LL || m->disp > 2147483647LL) {
        if (c->err && !c->err->buf[0])
            aerr(c->err, "displacement 0x%llx does not fit in 32 bits", (unsigned long long)m->disp);
        return;
    }
    int base = m->base;
    if (m->index >= 0) {     /* [base + index*scale]（含 disp） */
        int mod;
        if (base == 5 && m->disp == 0) mod = 1;
        else if (m->disp == 0) mod = 0;
        else if (m->disp >= -128 && m->disp <= 127) mod = 1;
        else mod = 2;
        apush(ab, (unsigned char)((mod << 6) | (regf << 3) | 4));   /* rm=SIB */
        int sc = (m->scale == 8) ? 3 : (m->scale == 4) ? 2 : (m->scale == 2) ? 1 : 0;
        apush(ab, (unsigned char)((sc << 6) | ((m->index & 7) << 3) | (base & 7)));
        if (mod == 1) { int8_t v = (int8_t)m->disp; abytes(ab, &v, 1); }
        else if (mod == 2) abytes(ab, (unsigned char[4]){(unsigned char)m->disp, (unsigned char)(m->disp >> 8), (unsigned char)(m->disp >> 16), (unsigned char)(m->disp >> 24)}, 4);
        return;
    }
    if ((base & 7) == 4) {   /* rsp/r12 → SIB */
        int mod = (m->disp == 0) ? 0 : (m->disp >= -128 && m->disp <= 127 ? 1 : 2);
        apush(ab, (unsigned char)((mod << 6) | (regf << 3) | 4)); /* rm=SIB */
        apush(ab, 0x24);   /* scale0 index=none base=rsp（低 3 位） */
        if (mod == 1) { int8_t v = (int8_t)m->disp; abytes(ab, &v, 1); }
        else if (mod == 2) abytes(ab, (unsigned char[4]){(unsigned char)m->disp, (unsigned char)(m->disp >> 8), (unsigned char)(m->disp >> 16), (unsigned char)(m->disp >> 24)}, 4);
        return;
    }
    int mod;
    int disp = m->disp;
    if (base == 5 && disp == 0) { mod = 1; disp = 0; }   /* [rbp] → mod=01 disp8=0 */
    else if (disp == 0) mod = 0;
    else if (disp >= -128 && disp <= 127) mod = 1;
    else mod = 2;
    apush(ab, (unsigned char)((mod << 6) | (regf << 3) | (base & 7)));
    if (mod == 1) { int8_t v = (int8_t)disp; abytes(ab, &v, 1); }
    else if (mod == 2) abytes(ab, (unsigned char[4]){(unsigned char)disp, (unsigned char)(disp >> 8), (unsigned char)(disp >> 16), (unsigned char)(disp >> 24)}, 4);
}

/* r/m 操作数：寄存器直接或内存 */
static void enc_rm(struct asctx *c, struct abuf *ab, int regf, const struct oper *o)
{
    if (o->type == OT_REG || o->type == OT_XMM || o->type == OT_YMM)
        apush(ab, (unsigned char)((3 << 6) | (regf << 3) | (o->reg & 7)));
    else
        enc_mem(c, ab, regf, o);
}

/* 输出 disp（用于 call/jmp/jcc 的相对位移） */
static void out_rel(struct abuf *ab, int64_t rel) { abytes(ab, (unsigned char[4]){(unsigned char)rel, (unsigned char)(rel >> 8), (unsigned char)(rel >> 16), (unsigned char)(rel >> 24)}, 4); }
/* 输出 n 字节立即数（n = 1/2/4；高位按位模式截断，与 GNU as 一致） */
static void out_imm_le(struct abuf *ab, int64_t v, int n)
{
    unsigned char t[4];
    if (n > 4) n = 4;
    for (int i = 0; i < n; i++) t[i] = (unsigned char)((uint64_t)v >> (8 * i));
    abytes(ab, t, (size_t)n);
}
/* 输出 8 字节立即数（movabs mov r64, imm64） */
static void out_imm64(struct abuf *ab, int64_t v)
{
    unsigned char t[8];
    for (int i = 0; i < 8; i++) t[i] = (unsigned char)((uint64_t)v >> (8 * i));
    abytes(ab, t, 8);
}

/* 统一发射 REX 前缀（在操作码之前、0x66/F2/F3 等传统前缀之后）
 * regop → ModRM.reg 字段所在操作数；rmop → ModRM.r/m（或 SIB.base）字段所在操作数
 * r8–r15 需要 REX.R / REX.B，只发 0x48（REX.W）时 r8/r9 被编码成 rax/rcx */
/* 8 位寄存器 4..7（spl/bpl/sil/dil）必须带 REX 前缀；无前缀时编成 ah/ch/dh/bh */
static int byte_reg_needs_rex(const struct oper *o)
{
    return o && o->type == OT_REG && o->size == 1 && o->reg >= 4;
}

static void emit_rex(struct abuf *ab, int w, const struct oper *regop, const struct oper *rmop)
{
    int r = 0, b = 0, x = 0;
    if (regop && (((regop->type == OT_REG || regop->type == OT_XMM || regop->type == OT_CR) &&
                   regop->reg >= 8))) r = 1;
    if (rmop) {
        if ((rmop->type == OT_REG || rmop->type == OT_XMM) && rmop->reg >= 8) b = 1;
        else if (rmop->type != OT_XMM && rmop->type != OT_REG) {
            if (rmop->base >= 8) b = 1;
            if (rmop->index >= 8) x = 1;
        }
    }
    unsigned char v = (unsigned char)(0x40 | (w ? 8 : 0) | (r ? 4 : 0) | (x ? 2 : 0) | (b ? 1 : 0));
    if (v != 0x40 || byte_reg_needs_rex(regop) || byte_reg_needs_rex(rmop)) apush(ab, v);
}

/* 是否为「同段本地符号」：`.L` 前缀（GNU as 约定的本地符号）且定义在当前段
 * 这类引用可以当场解析成段内相对值，**不需要重定位** —— 控制流标签（.L0/.L1）全属此类，
 * 所以目标文件里的重定位数量很少 */
static int local_same_section(struct asctx *c, const char *name)
{
    struct asym *s = name ? find_sym(c, name) : NULL;
    return s && s->defined && !s->global && s->sec == (int)c->cur;
}

/* 登记一次重定位（仅第二遍）：目标为符号；本地跨段符号改为「节符号 + 符号偏移」 */
static void obj_reloc(struct asctx *c, const char *name, int type, uint64_t p, int64_t addend)
{
    if (!c->obj || !c->real) return;
    struct areloc *r = (struct areloc *)calloc(1, sizeof *r);
    r->off = p;
    r->sec = (int)c->cur;
    r->type = type;
    struct asym *s = find_sym(c, name);
    int local = s && s->defined && !s->global;   /* 本地符号：未用 .global 声明的定义 */
    if (local) {
        r->tsec = s->sec;
        r->addend = addend + (int64_t)s->addr;   /* 目标文件的符号 addr 是段内偏移 */
    } else {
        r->sym = strdup(name);
        r->tsec = -1;
        r->addend = addend;
    }
    r->next = c->relocs;
    c->relocs = r;
}

/* rel32 位移字段（call/jmp/条件跳转）：ET_EXEC 当场算目标相对值；ET_REL 写加数并登记重定位
 * 调用前位移字段尚未写入（ab 当前位置即字段地址 P） */
/* 写 PC 相对 disp32；`tail` = disp32 之后**还有几字节**（如 `imul r, rm, imm8`
 * 的 1 字节立即数）—— RIP 相对寻址的基准是**指令末尾**，漏掉尾部会把目标算偏，
 * 3 操作数 imul 的内存形式因此读到野地址 */
static void emit_rel32_sym(struct asctx *c, struct abuf *ab, const char *name, int reltype, int tail)
{
    uint64_t p = here(c, ab);
    if (c->obj && c->real && !local_same_section(c, name)) {
        obj_reloc(c, name, reltype, p, -4 - tail);
        out_rel(ab, -(4 + tail));
        return;
    }
    uint64_t t = sym_addr(c, name);
    out_rel(ab, (int64_t)(t - (p + 4 + tail)));
}

/* ---------- 立即数字段的范围检查 ----------
 * `push imm32` / `add r, imm32` / `imul r, rm, imm32` / `mov [mem], imm32` 这些字段只有 32 位
 * `(int64_t)(int32_t)v` 静默截断时，`push 0x1FFFFFFFF` 内置汇编器接受（编出错值），
 * GNU as 报错 —— 两条路径行为不一致，且前者是静默错码
 * 判定：**只接受有符号 32 位**；这些字段都是**符号扩展**的，GNU as 也拒绝无符号写法
 * （`push 4294967295` / `and rax, 4294967295` / `mov qword ptr [rbp-8], 4294967295` 都被 GNU as 拒绝，
 * 而 `mov eax, 4294967295` 是另一种字段语义（按位模式）不在此列） */
static int imm32_fits(int64_t v)
{
    return v >= -2147483648LL && v <= 2147483647LL;
}

static void imm32_check(struct asctx *c, struct asm_err *e, const char *op, int64_t v)
{
    if (imm32_fits(v)) return;
    if (!e->buf[0]) aerr(e, "%s: immediate 0x%llx does not fit in 32 bits", op, (unsigned long long)v);
    c->err = e;
}


/* 条件码后缀 → 编码（O NO B AE E NE BE A S NS P NP L GE LE G；含别名） */
static int cc_code(const char *s)
{
    static const struct { const char *n; int c; } t[] = {
        {"o",0},{"no",1},{"b",2},{"c",2},{"nae",2},{"ae",3},{"nb",3},{"nc",3},
        {"e",4},{"z",4},{"ne",5},{"nz",5},{"be",6},{"na",6},{"a",7},{"nbe",7},
        {"s",8},{"ns",9},{"p",10},{"pe",10},{"np",11},{"po",11},
        {"l",12},{"nge",12},{"ge",13},{"nl",13},{"le",14},{"ng",14},{"g",15},{"nle",15},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (strcmp(s, t[i].n) == 0) return t[i].c;
    return -1;
}

static void imm8_check(struct asctx *c, struct asm_err *e, const char *op, int64_t v)
{
    if (v >= 0 && v <= 255) return;
    if (!e->buf[0]) aerr(e, "%s: immediate 0x%llx does not fit in 8 bits", op, (unsigned long long)v);
    c->err = e;
}

/* mnemonic 之后是否还有文本（无操作数指令的校验） */
static int has_rest(const char *s)
{
    while (*s && !isspace((unsigned char)*s)) s++;
    while (isspace((unsigned char)*s)) s++;
    return *s != 0;
}

/* ---------- SSE / 扩展指令编码 ---------- */
/* 前缀（0/66/F2/F3）→ REX → 0F/0F38/0F3A → 操作码 → ModRM/SIB/disp
 * regop 为 ModRM.reg 所在操作数；无 regop 时 ext 填 ModRM.reg 的固定扩展号 */
static void enc_sse(struct asctx *c, struct abuf *ab, int prefix, int map, int opcode,
                    const struct oper *regop, int ext, const struct oper *rmop, int w)
{
    if (prefix) apush(ab, (unsigned char)prefix);
    emit_rex(ab, w, regop, rmop);
    apush(ab, 0x0F);
    if (map == 0x38 || map == 0x3A) apush(ab, (unsigned char)map);
    apush(ab, (unsigned char)opcode);
    if (regop) enc_rm(c, ab, regop->reg, rmop);
    else enc_rm(c, ab, ext, rmop);
}

#define SSE_REG_ONLY 1   /* 源仅 xmm 寄存器 */
#define SSE_MEM_ONLY 2   /* 源仅内存 */

struct sse_bin_ins { const char *name; unsigned char prefix, map, op, flags; };
static const struct sse_bin_ins sse_bin[] = {
    /* 标量/ packed 浮点算术 */
    {"addps",0,0x0F,0x58,0},{"addpd",0x66,0x0F,0x58,0},{"addss",0xF3,0x0F,0x58,0},{"addsd",0xF2,0x0F,0x58,0},
    {"subps",0,0x0F,0x5C,0},{"subpd",0x66,0x0F,0x5C,0},{"subss",0xF3,0x0F,0x5C,0},{"subsd",0xF2,0x0F,0x5C,0},
    {"mulps",0,0x0F,0x59,0},{"mulpd",0x66,0x0F,0x59,0},{"mulss",0xF3,0x0F,0x59,0},{"mulsd",0xF2,0x0F,0x59,0},
    {"divps",0,0x0F,0x5E,0},{"divpd",0x66,0x0F,0x5E,0},{"divss",0xF3,0x0F,0x5E,0},{"divsd",0xF2,0x0F,0x5E,0},
    {"sqrtps",0,0x0F,0x51,0},{"sqrtpd",0x66,0x0F,0x51,0},{"sqrtss",0xF3,0x0F,0x51,0},{"sqrtsd",0xF2,0x0F,0x51,0},
    {"minps",0,0x0F,0x5D,0},{"minpd",0x66,0x0F,0x5D,0},{"minss",0xF3,0x0F,0x5D,0},{"minsd",0xF2,0x0F,0x5D,0},
    {"maxps",0,0x0F,0x5F,0},{"maxpd",0x66,0x0F,0x5F,0},{"maxss",0xF3,0x0F,0x5F,0},{"maxsd",0xF2,0x0F,0x5F,0},
    {"rcpps",0,0x0F,0x53,0},{"rcpss",0xF3,0x0F,0x53,0},
    {"rsqrtps",0,0x0F,0x52,0},{"rsqrtss",0xF3,0x0F,0x52,0},
    {"comiss",0,0x0F,0x2F,0},{"comisd",0x66,0x0F,0x2F,0},
    {"ucomiss",0,0x0F,0x2E,0},{"ucomisd",0x66,0x0F,0x2E,0},
    /* 位逻辑 */
    {"andps",0,0x0F,0x54,0},{"andpd",0x66,0x0F,0x54,0},
    {"andnps",0,0x0F,0x55,0},{"andnpd",0x66,0x0F,0x55,0},
    {"orps",0,0x0F,0x56,0},{"orpd",0x66,0x0F,0x56,0},
    {"xorps",0,0x0F,0x57,0},{"xorpd",0x66,0x0F,0x57,0},
    /* 交织 / 高低通道传送 */
    {"unpcklps",0,0x0F,0x14,0},{"unpckhps",0,0x0F,0x15,0},
    {"unpcklpd",0x66,0x0F,0x14,0},{"unpckhpd",0x66,0x0F,0x15,0},
    {"movhlps",0,0x0F,0x12,SSE_REG_ONLY},{"movlhps",0,0x0F,0x16,SSE_REG_ONLY},
    {"maskmovdqu",0x66,0x0F,0xF7,SSE_REG_ONLY},
    {"lddqu",0xF2,0x0F,0xF0,SSE_MEM_ONLY},
    {"movntdqa",0x66,0x38,0x2A,SSE_MEM_ONLY},
    /* 浮点转换（xmm/xmm 或 xmm/m） */
    {"cvtdq2ps",0,0x0F,0x5B,0},{"cvtps2dq",0x66,0x0F,0x5B,0},{"cvttps2dq",0xF3,0x0F,0x5B,0},
    {"cvtdq2pd",0xF3,0x0F,0xE6,0},{"cvtpd2dq",0xF2,0x0F,0xE6,0},{"cvttpd2dq",0x66,0x0F,0xE6,0},
    {"cvtps2pd",0,0x0F,0x5A,0},{"cvtpd2ps",0x66,0x0F,0x5A,0},
    {"cvtsd2ss",0xF2,0x0F,0x5A,0},{"cvtss2sd",0xF3,0x0F,0x5A,0},
    /* packed 整数算术 / 比较 / 打包 / 交织 */
    {"paddb",0x66,0x0F,0xFC,0},{"paddw",0x66,0x0F,0xFD,0},{"paddd",0x66,0x0F,0xFE,0},{"paddq",0x66,0x0F,0xD4,0},
    {"psubb",0x66,0x0F,0xF8,0},{"psubw",0x66,0x0F,0xF9,0},{"psubd",0x66,0x0F,0xFA,0},{"psubq",0x66,0x0F,0xFB,0},
    {"pmullw",0x66,0x0F,0xD5,0},{"pmulhw",0x66,0x0F,0xE5,0},{"pmulhuw",0x66,0x0F,0xE4,0},
    {"pmulld",0x66,0x38,0x40,0},{"pmaddwd",0x66,0x0F,0xF5,0},{"pmuludq",0x66,0x0F,0xF4,0},
    {"pavgb",0x66,0x0F,0xE0,0},{"pavgw",0x66,0x0F,0xE3,0},
    {"pabsb",0x66,0x38,0x1C,0},{"pabsw",0x66,0x38,0x1D,0},{"pabsd",0x66,0x38,0x1E,0},
    {"psadbw",0x66,0x0F,0xF6,0},
    {"pcmpeqb",0x66,0x0F,0x74,0},{"pcmpeqw",0x66,0x0F,0x75,0},{"pcmpeqd",0x66,0x0F,0x76,0},
    {"pcmpeqq",0x66,0x38,0x29,0},
    {"pcmpgtb",0x66,0x0F,0x64,0},{"pcmpgtw",0x66,0x0F,0x65,0},{"pcmpgtd",0x66,0x0F,0x66,0},
    {"pcmpgtq",0x66,0x38,0x37,0},
    {"pminub",0x66,0x0F,0xDA,0},{"pminuw",0x66,0x38,0x3A,0},{"pminud",0x66,0x38,0x3B,0},
    {"pminsw",0x66,0x0F,0xEA,0},{"pminsb",0x66,0x38,0x38,0},{"pminsd",0x66,0x38,0x39,0},
    {"pmaxub",0x66,0x0F,0xDE,0},{"pmaxuw",0x66,0x38,0x3E,0},{"pmaxud",0x66,0x38,0x3F,0},
    {"pmaxsw",0x66,0x0F,0xEE,0},{"pmaxsb",0x66,0x38,0x3C,0},{"pmaxsd",0x66,0x38,0x3D,0},
    {"packsswb",0x66,0x0F,0x63,0},{"packssdw",0x66,0x0F,0x6B,0},
    {"packuswb",0x66,0x0F,0x67,0},{"packusdw",0x66,0x38,0x2B,0},
    {"punpcklbw",0x66,0x0F,0x60,0},{"punpcklwd",0x66,0x0F,0x61,0},
    {"punpckldq",0x66,0x0F,0x62,0},{"punpcklqdq",0x66,0x0F,0x6C,0},
    {"punpckhbw",0x66,0x0F,0x68,0},{"punpckhwd",0x66,0x0F,0x69,0},
    {"punpckhdq",0x66,0x0F,0x6A,0},{"punpckhqdq",0x66,0x0F,0x6D,0},
    {"pshufb",0x66,0x38,0x00,0},{"ptest",0x66,0x38,0x17,0},
    {"pand",0x66,0x0F,0xDB,0},{"pandn",0x66,0x0F,0xDF,0},{"por",0x66,0x0F,0xEB,0},{"pxor",0x66,0x0F,0xEF,0},
    {"blendvps",0x66,0x38,0x14,0},{"blendvpd",0x66,0x38,0x15,0},
};

struct sse_imm_ins { const char *name; unsigned char prefix, map, op; };
static const struct sse_imm_ins sse_imm[] = {
    {"cmpps",0,0x0F,0xC2},{"cmppd",0x66,0x0F,0xC2},{"cmpss",0xF3,0x0F,0xC2},{"cmpsd",0xF2,0x0F,0xC2},
    {"shufps",0,0x0F,0xC6},{"shufpd",0x66,0x0F,0xC6},
    {"pshufd",0x66,0x0F,0x70},{"pshufhw",0xF3,0x0F,0x70},{"pshuflw",0xF2,0x0F,0x70},
    {"roundps",0x66,0x3A,0x08},{"roundpd",0x66,0x3A,0x09},
    {"roundss",0x66,0x3A,0x0A},{"roundsd",0x66,0x3A,0x0B},
    {"palignr",0x66,0x3A,0x0F},{"pblendw",0x66,0x3A,0x0E},
    {"blendps",0x66,0x3A,0x0C},{"blendpd",0x66,0x3A,0x0D},
};

struct sse_mov_ins { const char *name; unsigned char prefix, load, store; };
static const struct sse_mov_ins sse_mov[] = {
    {"movups",0,0x10,0x11},{"movupd",0x66,0x10,0x11},
    {"movss",0xF3,0x10,0x11},{"movsd",0xF2,0x10,0x11},
    {"movaps",0,0x28,0x29},{"movapd",0x66,0x28,0x29},
    {"movdqa",0x66,0x6F,0x7F},{"movdqu",0xF3,0x6F,0x7F},
};

struct sse_store_ins { const char *name; unsigned char prefix, map, op; };
static const struct sse_store_ins sse_store[] = {
    {"movntps",0,0x0F,0x2B},{"movntpd",0x66,0x0F,0x2B},{"movntdq",0x66,0x0F,0xE7},
};

struct sse_ext_ins { const char *name; unsigned char prefix, map, op, ext; };
static const struct sse_ext_ins sse_ext[] = {
    {"ldmxcsr",0,0x0F,0xAE,2},{"stmxcsr",0,0x0F,0xAE,3},
    {"fxsave",0,0x0F,0xAE,0},{"fxrstor",0,0x0F,0xAE,1},
    {"clflush",0,0x0F,0xAE,7},{"clflushopt",0x66,0x0F,0xAE,7},
    {"prefetchnta",0,0x0F,0x18,0},{"prefetcht0",0,0x0F,0x18,1},
    {"prefetcht1",0,0x0F,0x18,2},{"prefetcht2",0,0x0F,0x18,3},
    {"prefetchw",0,0x0F,0x0D,1},
};

struct sse_gpr_ins { const char *name; unsigned char prefix, map, op; };
static const struct sse_gpr_ins sse_gpr[] = {
    {"bsf",0,0x0F,0xBC},{"bsr",0,0x0F,0xBD},
    {"popcnt",0xF3,0x0F,0xB8},{"lzcnt",0xF3,0x0F,0xBD},{"tzcnt",0xF3,0x0F,0xBC},
};
static const struct sse_gpr_ins sse_cvtreg[] = {
    {"cvtsd2si",0xF2,0x0F,0x2D},{"cvttsd2si",0xF2,0x0F,0x2C},
    {"cvtss2si",0xF3,0x0F,0x2D},{"cvttss2si",0xF3,0x0F,0x2C},
};
static const struct sse_gpr_ins sse_cvt2xmm[] = {
    {"cvtsi2ss",0xF3,0x0F,0x2A},{"cvtsi2sd",0xF2,0x0F,0x2A},
};
static const struct sse_gpr_ins sse_msk[] = {
    {"movmskps",0,0x0F,0x50},{"movmskpd",0x66,0x0F,0x50},{"pmovmskb",0x66,0x0F,0xD7},
};

struct sse_shift_ins { const char *name; unsigned char prefix, op_reg, op_imm, ext_imm; };
static const struct sse_shift_ins sse_shift[] = {
    {"psllw",0x66,0xF1,0x71,6},{"pslld",0x66,0xF2,0x72,6},{"psllq",0x66,0xF3,0x73,6},
    {"psrlw",0x66,0xD1,0x71,2},{"psrld",0x66,0xD2,0x72,2},{"psrlq",0x66,0xD3,0x73,2},
    {"psraw",0x66,0xE1,0x71,4},{"psrad",0x66,0xE2,0x72,4},
    {"pslldq",0x66,0,0x73,7},{"psrldq",0x66,0,0x73,3},
};

struct zero_ins { const char *name; unsigned char b[3]; unsigned char n; };
static const struct zero_ins zero_ops[] = {
    {"lfence",{0x0F,0xAE,0xE8},3},{"sfence",{0x0F,0xAE,0xF8},3},
    {"ud2",{0x0F,0x0B,0},2},{"int3",{0xCC,0,0},1},
    {"rdtscp",{0x0F,0x01,0xF9},3},{"rdpmc",{0x0F,0x33,0},2},
    {"invd",{0x0F,0x08,0},2},{"wbinvd",{0x0F,0x09,0},2},{"clts",{0x0F,0x06,0},2},
    {"xgetbv",{0x0F,0x01,0xD0},3},{"xsetbv",{0x0F,0x01,0xD1},3},
    {"vzeroupper",{0xC5,0xF8,0x77},3},{"vzeroall",{0xC5,0xFC,0x77},3},
};

/* ---------- AVX / VEX 编码 ---------- */
/* VEX 前缀与 vvvv / R / X / B 反码；仅 VEX（AVX/AVX2/FMA3），EVEX 未编码 */
static int vex_is_vec(const struct oper *o)
{
    return o->type == OT_XMM || o->type == OT_YMM;
}
/* map：0x0F / 0x38 / 0x3A；pp：0/1/2/3；w/l 位；vvvv 传逻辑寄存器号（0 编码为 1111）
 * regop 为 ModRM.reg 所在操作数；无 regop 时 ext 填固定扩展号 */
static void enc_vex(struct asctx *c, struct abuf *ab, int map, int pp, int w, int l,
                    int opcode, int vvvv, const struct oper *regop, int ext,
                    const struct oper *rmop)
{
    int r = 0, x = 0, b = 0;
    if (regop && (regop->type == OT_REG || regop->type == OT_XMM || regop->type == OT_YMM ||
                  regop->type == OT_CR) && regop->reg >= 8)
        r = 1;
    if (rmop) {
        if (rmop->type == OT_REG || rmop->type == OT_XMM || rmop->type == OT_YMM) {
            if (rmop->reg >= 8) b = 1;
        } else {
            if (rmop->base >= 8) b = 1;
            if (rmop->index >= 8) x = 1;
        }
    }
    if (map == 1) map = 0x0F;
    else if (map == 2) map = 0x38;
    else if (map == 3) map = 0x3A;
    unsigned char v = (unsigned char)((~vvvv) & 0xF);
    if (map == 0x0F && w == 0 && !x && !b) {
        apush(ab, 0xC5);
        apush(ab, (unsigned char)((r ? 0 : 0x80) | (v << 3) | (l ? 0x04 : 0) | (pp & 3)));
    } else {
        unsigned char m = (unsigned char)(map == 0x38 ? 2 : map == 0x3A ? 3 : 1);
        apush(ab, 0xC4);
        apush(ab, (unsigned char)((r ? 0 : 0x80) | (x ? 0 : 0x40) | (b ? 0 : 0x20) | m));
        apush(ab, (unsigned char)((w ? 0x80 : 0) | (v << 3) | (l ? 0x04 : 0) | (pp & 3)));
    }
    apush(ab, (unsigned char)opcode);
    if (regop) enc_rm(c, ab, regop->reg, rmop);
    else enc_rm(c, ab, ext, rmop);
}

#define VX_SCALAR    0x01  /* ss/sd：仅 xmm，L=0 */
#define VX_XMMONLY   0x02  /* 仅 xmm（L=0） */
#define VX_YMMONLY   0x04  /* 仅 ymm（L=1） */
#define VX_IMM       0x08  /* 第四操作数 imm8 */
#define VX_SRC2_XMM  0x10  /* 第二源寄存器限 xmm（vinsertf128/vinserti128） */

struct vex_nds_ins { const char *name; unsigned char map, pp, op, w, flags; };
struct vex_nd_ins { const char *name; unsigned char map, pp, op, w, flags; };
struct vex_mov_ins { const char *name; unsigned char map, pp, load, store, flags; };
#define VMV_LOAD_ONLY  1
#define VMV_STORE_ONLY 2

/* 3 操作数（dst, src1, src2），无 imm */
static const struct vex_nds_ins vex_nds3[] = {
    /* 浮点算术 / 逻辑 / 交织 */
    {"vaddps",1,0,0x58,0,0},{"vaddpd",1,1,0x58,0,0},{"vaddss",1,2,0x58,0,VX_SCALAR},{"vaddsd",1,3,0x58,0,VX_SCALAR},
    {"vsubps",1,0,0x5C,0,0},{"vsubpd",1,1,0x5C,0,0},{"vsubss",1,2,0x5C,0,VX_SCALAR},{"vsubsd",1,3,0x5C,0,VX_SCALAR},
    {"vmulps",1,0,0x59,0,0},{"vmulpd",1,1,0x59,0,0},{"vmulss",1,2,0x59,0,VX_SCALAR},{"vmulsd",1,3,0x59,0,VX_SCALAR},
    {"vdivps",1,0,0x5E,0,0},{"vdivpd",1,1,0x5E,0,0},{"vdivss",1,2,0x5E,0,VX_SCALAR},{"vdivsd",1,3,0x5E,0,VX_SCALAR},
    {"vminps",1,0,0x5D,0,0},{"vminpd",1,1,0x5D,0,0},{"vminss",1,2,0x5D,0,VX_SCALAR},{"vminsd",1,3,0x5D,0,VX_SCALAR},
    {"vmaxps",1,0,0x5F,0,0},{"vmaxpd",1,1,0x5F,0,0},{"vmaxss",1,2,0x5F,0,VX_SCALAR},{"vmaxsd",1,3,0x5F,0,VX_SCALAR},
    {"vandps",1,0,0x54,0,0},{"vandpd",1,1,0x54,0,0},{"vandnps",1,0,0x55,0,0},{"vandnpd",1,1,0x55,0,0},
    {"vorps",1,0,0x56,0,0},{"vorpd",1,1,0x56,0,0},{"vxorps",1,0,0x57,0,0},{"vxorpd",1,1,0x57,0,0},
    {"vunpcklps",1,0,0x14,0,0},{"vunpckhps",1,0,0x15,0,0},{"vunpcklpd",1,1,0x14,0,0},{"vunpckhpd",1,1,0x15,0,0},
    /* 标量一元 / 转换（3 操作数 NDS） */
    {"vsqrtss",1,2,0x51,0,VX_SCALAR},{"vsqrtsd",1,3,0x51,0,VX_SCALAR},
    {"vrcpss",1,2,0x53,0,VX_SCALAR},{"vrsqrtss",1,2,0x52,0,VX_SCALAR},
    {"vcvtsd2ss",1,3,0x5A,0,VX_SCALAR},{"vcvtss2sd",1,2,0x5A,0,VX_SCALAR},
    /* 混排 / 变量移位 / 变量 permute */
    {"vpshufb",2,1,0x00,0,0},
    {"vpsllvd",2,1,0x47,0,0},{"vpsrlvd",2,1,0x45,0,0},{"vpsravd",2,1,0x46,0,0},
    {"vpermd",2,1,0x36,0,VX_YMMONLY},{"vpermps",2,1,0x16,0,VX_YMMONLY},
    {"vpermilps",2,1,0x0C,0,0},{"vpermilpd",2,1,0x0D,0,0},
    /* packed 整数 */
    {"vpaddb",1,1,0xFC,0,0},{"vpaddw",1,1,0xFD,0,0},{"vpaddd",1,1,0xFE,0,0},{"vpaddq",1,1,0xD4,0,0},
    {"vpsubb",1,1,0xF8,0,0},{"vpsubw",1,1,0xF9,0,0},{"vpsubd",1,1,0xFA,0,0},{"vpsubq",1,1,0xFB,0,0},
    {"vpmullw",1,1,0xD5,0,0},{"vpmulhw",1,1,0xE5,0,0},{"vpmulhuw",1,1,0xE4,0,0},
    {"vpmuludq",1,1,0xF4,0,0},{"vpmulld",2,1,0x40,0,0},{"vpmuldq",2,1,0x28,0,0},
    {"vpmaddwd",1,1,0xF5,0,0},{"vpavgb",1,1,0xE0,0,0},{"vpavgw",1,1,0xE3,0,0},{"vpsadbw",1,1,0xF6,0,0},
    {"vpcmpeqb",1,1,0x74,0,0},{"vpcmpeqw",1,1,0x75,0,0},{"vpcmpeqd",1,1,0x76,0,0},{"vpcmpeqq",2,1,0x29,0,0},
    {"vpcmpgtb",1,1,0x64,0,0},{"vpcmpgtw",1,1,0x65,0,0},{"vpcmpgtd",1,1,0x66,0,0},{"vpcmpgtq",2,1,0x37,0,0},
    {"vpminub",1,1,0xDA,0,0},{"vpminuw",2,1,0x3A,0,0},{"vpminud",2,1,0x3B,0,0},
    {"vpminsw",1,1,0xEA,0,0},{"vpminsb",2,1,0x38,0,0},{"vpminsd",2,1,0x39,0,0},
    {"vpmaxub",1,1,0xDE,0,0},{"vpmaxuw",2,1,0x3E,0,0},{"vpmaxud",2,1,0x3F,0,0},
    {"vpmaxsw",1,1,0xEE,0,0},{"vpmaxsb",2,1,0x3C,0,0},{"vpmaxsd",2,1,0x3D,0,0},
    {"vpacksswb",1,1,0x63,0,0},{"vpackssdw",1,1,0x6B,0,0},{"vpackuswb",1,1,0x67,0,0},{"vpackusdw",2,1,0x2B,0,0},
    {"vpunpcklbw",1,1,0x60,0,0},{"vpunpcklwd",1,1,0x61,0,0},{"vpunpckldq",1,1,0x62,0,0},{"vpunpcklqdq",1,1,0x6C,0,0},
    {"vpunpckhbw",1,1,0x68,0,0},{"vpunpckhwd",1,1,0x69,0,0},{"vpunpckhdq",1,1,0x6A,0,0},{"vpunpckhqdq",1,1,0x6D,0,0},
    {"vpand",1,1,0xDB,0,0},{"vpandn",1,1,0xDF,0,0},{"vpor",1,1,0xEB,0,0},{"vpxor",1,1,0xEF,0,0},
};

/* 4 操作数（dst, src1, src2, imm8） */
static const struct vex_nds_ins vex_nds4[] = {
    {"vcmpps",1,0,0xC2,0,VX_IMM},{"vcmppd",1,1,0xC2,0,VX_IMM},{"vcmpss",1,2,0xC2,0,VX_IMM|VX_SCALAR},
    {"vcmpsd",1,3,0xC2,0,VX_IMM|VX_SCALAR},
    {"vshufps",1,0,0xC6,0,VX_IMM},{"vshufpd",1,1,0xC6,0,VX_IMM},
    {"vpalignr",3,1,0x0F,0,VX_IMM},{"vblendps",3,1,0x0C,0,VX_IMM},{"vblendpd",3,1,0x0D,0,VX_IMM},
    {"vpblendw",3,1,0x0E,0,VX_IMM},{"vpblendd",3,1,0x02,0,VX_IMM},
    {"vroundss",3,1,0x0A,0,VX_IMM|VX_SCALAR},{"vroundsd",3,1,0x0B,0,VX_IMM|VX_SCALAR},
    {"vinsertps",3,1,0x21,0,VX_IMM|VX_SCALAR},{"vdpps",3,1,0x40,0,VX_IMM},{"vdppd",3,1,0x41,0,VX_IMM|VX_SCALAR},
    {"vperm2f128",3,1,0x06,0,VX_IMM|VX_YMMONLY},{"vperm2i128",3,1,0x46,0,VX_IMM|VX_YMMONLY},
    {"vinsertf128",3,1,0x18,0,VX_IMM|VX_YMMONLY|VX_SRC2_XMM},{"vinserti128",3,1,0x38,0,VX_IMM|VX_YMMONLY|VX_SRC2_XMM},
};

/* 2 操作数 + imm8（dst, src, imm8） */
static const struct vex_nd_ins vex_nd3[] = {
    {"vroundps",3,1,0x08,0,0},{"vroundpd",3,1,0x09,0,0},
    {"vpshufd",1,1,0x70,0,0},{"vpshufhw",1,2,0x70,0,0},{"vpshuflw",1,3,0x70,0,0},
    {"vpermq",3,1,0x00,1,VX_YMMONLY},{"vpermpd",3,1,0x01,1,VX_YMMONLY},
    {"vpermilps",3,1,0x04,0,0},{"vpermilpd",3,1,0x05,0,0},
};

/* 2 操作数（dst, src） */
static const struct vex_nd_ins vex_nd2[] = {
    {"vsqrtps",1,0,0x51,0,0},{"vsqrtpd",1,1,0x51,0,0},{"vrcpps",1,0,0x53,0,0},{"vrsqrtps",1,0,0x52,0,0},
    {"vucomiss",1,0,0x2E,0,VX_SCALAR},{"vucomisd",1,1,0x2E,0,VX_SCALAR},
    {"vcomiss",1,0,0x2F,0,VX_SCALAR},{"vcomisd",1,1,0x2F,0,VX_SCALAR},
    {"vpabsb",2,1,0x1C,0,0},{"vpabsw",2,1,0x1D,0,0},{"vpabsd",2,1,0x1E,0,0},
    {"vptest",2,1,0x17,0,0},{"vtestps",2,1,0x0E,0,0},{"vtestpd",2,1,0x0F,0,0},
};

/* 传送（load / store 操作码不同） */
static const struct vex_mov_ins vex_mov[] = {
    {"vmovups",1,0,0x10,0x11,0},{"vmovupd",1,1,0x10,0x11,0},
    {"vmovaps",1,0,0x28,0x29,0},{"vmovapd",1,1,0x28,0x29,0},
    {"vmovdqa",1,1,0x6F,0x7F,0},{"vmovdqu",1,2,0x6F,0x7F,0},
    {"vlddqu",1,3,0xF0,0,VMV_LOAD_ONLY},{"vmovntdqa",2,1,0x2A,0,VMV_LOAD_ONLY},
    {"vmovntps",1,0,0,0x2B,VMV_STORE_ONLY},{"vmovntpd",1,1,0,0x2B,VMV_STORE_ONLY},
    {"vmovntdq",1,1,0,0xE7,VMV_STORE_ONLY},
};



static int vex_pair_ok(const struct oper *d, const struct oper *s, unsigned flags)
{
    if (!vex_is_vec(d) || !(vex_is_vec(s) || s->type == OT_MEM)) return 0;
    if (flags & (VX_SCALAR | VX_XMMONLY))
        return d->type == OT_XMM && (s->type == OT_XMM || s->type == OT_MEM);
    if (flags & VX_YMMONLY)
        return d->type == OT_YMM && (s->type == OT_YMM || s->type == OT_MEM);
    return s->type == OT_MEM || d->type == s->type;
}
static int vex_triple_ok(const struct oper *d, const struct oper *s1, const struct oper *s2,
                         unsigned flags)
{
    if (!vex_is_vec(d) || !vex_is_vec(s1) || !(vex_is_vec(s2) || s2->type == OT_MEM))
        return 0;
    if (flags & (VX_SCALAR | VX_XMMONLY))
        return d->type == OT_XMM && s1->type == OT_XMM &&
               (s2->type == OT_XMM || s2->type == OT_MEM);
    if (flags & VX_YMMONLY) {
        if (d->type != OT_YMM || s1->type != OT_YMM) return 0;
        if (flags & VX_SRC2_XMM) return s2->type == OT_XMM || s2->type == OT_MEM;
        return s2->type == OT_YMM || s2->type == OT_MEM;
    }
    if (d->type != s1->type) return 0;
    return s2->type == OT_MEM || s2->type == d->type;
}
static int vex_imm8(struct asctx *c, struct asm_err *e, const char *op, int64_t v,
                    int allow_signed)
{
    if ((allow_signed && v >= -128 && v <= 255) || (!allow_signed && v >= 0 && v <= 255))
        return 1;
    if (!e->buf[0])
        aerr(e, "%s: immediate 0x%llx does not fit in 8 bits", op, (unsigned long long)v);
    c->err = e;
    return 0;
}
static int vex_shuffle_imm(const char *op)
{
    return strcmp(op, "vshufps") == 0 || strcmp(op, "vshufpd") == 0 ||
           strcmp(op, "vpshufd") == 0 || strcmp(op, "vpshufhw") == 0 ||
           strcmp(op, "vpshuflw") == 0 || strcmp(op, "vpermilps") == 0 ||
           strcmp(op, "vpermilpd") == 0;
}
static void vex_put_imm8(struct abuf *ab, int64_t v)
{
    int8_t q = (int8_t)v;
    abytes(ab, &q, 1);
}

static int vex_emit_nds(struct asctx *c, struct abuf *ab, struct asm_err *e,
                        const struct vex_nds_ins *t, const char *op,
                        const struct oper *ops, int nops)
{
    int has_imm = (t->flags & VX_IMM) != 0;
    if (nops != (has_imm ? 4 : 3)) {
        if (has_imm) aerr(e, "%s requires dst, src1, src2, imm8", op);
        else aerr(e, "%s requires dst, src1, src2", op);
        return 1;
    }
    const struct oper *d = &ops[0], *s1 = &ops[1], *s2 = &ops[2];
    if (!vex_triple_ok(d, s1, s2, t->flags)) {
        aerr(e, "%s requires matching vector operands", op);
        return 1;
    }
    if (has_imm && (ops[3].type != OT_IMM || !vex_imm8(c, e, op, ops[3].imm,
                                                        vex_shuffle_imm(op))))
        return 1;
    int l = (t->flags & (VX_SCALAR | VX_XMMONLY)) ? 0 :
            (t->flags & VX_YMMONLY) ? 1 : (d->type == OT_YMM);
    if (has_imm) g_rip_tail = 1;
    enc_vex(c, ab, t->map, t->pp, t->w, l, t->op, s1->reg, d, 0, s2);
    if (has_imm) {
        g_rip_tail = 0;
        vex_put_imm8(ab, ops[3].imm);
    }
    return 1;
}

static int vex_emit_nd3(struct asctx *c, struct abuf *ab, struct asm_err *e,
                        const struct vex_nd_ins *t, const char *op,
                        const struct oper *ops, int nops)
{
    if (nops != 3) { aerr(e, "%s requires dst, src, imm8", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1];
    if (!vex_pair_ok(d, s, t->flags)) {
        aerr(e, "%s requires matching vector operands", op); return 1;
    }
    if (ops[2].type != OT_IMM || !vex_imm8(c, e, op, ops[2].imm, vex_shuffle_imm(op)))
        return 1;
    int l = (t->flags & (VX_SCALAR | VX_XMMONLY)) ? 0 :
            (t->flags & VX_YMMONLY) ? 1 : (d->type == OT_YMM);
    g_rip_tail = 1;
    enc_vex(c, ab, t->map, t->pp, t->w, l, t->op, 0, d, 0, s);
    g_rip_tail = 0;
    vex_put_imm8(ab, ops[2].imm);
    return 1;
}

static int vex_emit_nd2(struct asctx *c, struct abuf *ab, struct asm_err *e,
                        const struct vex_nd_ins *t, const char *op,
                        const struct oper *ops, int nops)
{
    if (nops != 2) { aerr(e, "%s requires two operands", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1];
    if (!vex_pair_ok(d, s, t->flags)) {
        aerr(e, "%s requires matching vector operands", op); return 1;
    }
    int l = (t->flags & (VX_SCALAR | VX_XMMONLY)) ? 0 :
            (t->flags & VX_YMMONLY) ? 1 : (d->type == OT_YMM);
    enc_vex(c, ab, t->map, t->pp, t->w, l, t->op, 0, d, 0, s);
    return 1;
}

static int vex_emit_mov(struct asctx *c, struct abuf *ab, struct asm_err *e,
                        const struct vex_mov_ins *t, const char *op,
                        const struct oper *ops, int nops)
{
    if (nops != 2) { aerr(e, "%s requires two operands", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1];
    if (t->flags & VMV_STORE_ONLY) {
        if (d->type != OT_MEM || !vex_is_vec(s)) {
            aerr(e, "%s requires memory destination and vector source", op); return 1;
        }
        int l = s->type == OT_YMM;
        if (d->size && d->size != (l ? 32 : 16)) {
            aerr(e, "%s memory operand width mismatch", op); return 1;
        }
        enc_vex(c, ab, t->map, t->pp, 0, l, t->store, 0, s, 0, d);
        return 1;
    }
    if (vex_is_vec(d)) {
        if (!(vex_is_vec(s) || s->type == OT_MEM) ||
            (vex_is_vec(s) && s->type != d->type)) {
            aerr(e, "%s requires matching vector operands", op); return 1;
        }
        if ((t->flags & VMV_LOAD_ONLY) && s->type != OT_MEM) {
            aerr(e, "%s requires a memory source", op); return 1;
        }
        int l = d->type == OT_YMM;
        if (s->type == OT_MEM && s->size && s->size != (l ? 32 : 16)) {
            aerr(e, "%s memory operand width mismatch", op); return 1;
        }
        enc_vex(c, ab, t->map, t->pp, 0, l, t->load, 0, d, 0, s);
        return 1;
    }
    if (d->type == OT_MEM && vex_is_vec(s) && !(t->flags & VMV_LOAD_ONLY)) {
        int l = s->type == OT_YMM;
        if (d->size && d->size != (l ? 32 : 16)) {
            aerr(e, "%s memory operand width mismatch", op); return 1;
        }
        enc_vex(c, ab, t->map, t->pp, 0, l, t->store, 0, s, 0, d);
        return 1;
    }
    aerr(e, "%s requires vector and memory operands", op);
    return 1;
}

static int vex_emit_mov_scalar(struct asctx *c, struct abuf *ab, struct asm_err *e,
                               const char *op, const struct oper *ops, int nops,
                               int pp, int bytes)
{
    if (nops == 2) {
        const struct oper *d = &ops[0], *s = &ops[1];
        if (d->type == OT_XMM && s->type == OT_MEM) {
            if (s->size && s->size != bytes) { aerr(e, "%s memory operand width mismatch", op); return 1; }
            enc_vex(c, ab, 0x0F, pp, 0, 0, 0x10, 0, d, 0, s);
            return 1;
        }
        if (d->type == OT_MEM && s->type == OT_XMM) {
            if (d->size && d->size != bytes) { aerr(e, "%s memory operand width mismatch", op); return 1; }
            enc_vex(c, ab, 0x0F, pp, 0, 0, 0x11, 0, s, 0, d);
            return 1;
        }
        aerr(e, "%s requires xmm, m%u or m%u, xmm", op, (unsigned)bytes, (unsigned)bytes);
        return 1;
    }
    if (nops == 3) {
        const struct oper *d = &ops[0], *s1 = &ops[1], *s2 = &ops[2];
        if (d->type != OT_XMM || s1->type != OT_XMM ||
            (s2->type != OT_XMM && s2->type != OT_MEM)) {
            aerr(e, "%s requires xmm, xmm, xmm/m", op); return 1;
        }
        if (s2->type == OT_MEM && s2->size && s2->size != bytes) {
            aerr(e, "%s memory operand width mismatch", op); return 1;
        }
        enc_vex(c, ab, 0x0F, pp, 0, 0, 0x10, s1->reg, d, 0, s2);
        return 1;
    }
    aerr(e, "%s requires 2 or 3 operands", op);
    return 1;
}

static int vex_emit_movdq(struct asctx *c, struct abuf *ab, struct asm_err *e,
                          const char *op, const struct oper *ops, int nops)
{
    if (nops != 2) { aerr(e, "%s requires two operands", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1];
    int is64 = strcmp(op, "vmovq") == 0;
    if (is64) {
        if (d->type == OT_XMM && s->type == OT_XMM) {
            enc_vex(c, ab, 0x0F, 2, 0, 0, 0x7E, 0, d, 0, s);
            return 1;
        }
        if (d->type == OT_XMM && s->type == OT_REG) {
            if (s->size != 8) { aerr(e, "vmovq requires r64 source"); return 1; }
            enc_vex(c, ab, 0x0F, 1, 1, 0, 0x6E, 0, d, 0, s);
            return 1;
        }
        if (d->type == OT_XMM && s->type == OT_MEM) {
            if (s->size && s->size != 8) { aerr(e, "vmovq memory operand must be qword"); return 1; }
            enc_vex(c, ab, 0x0F, 2, 0, 0, 0x7E, 0, d, 0, s);
            return 1;
        }
        if (d->type == OT_REG && s->type == OT_XMM) {
            if (d->size != 8) { aerr(e, "vmovq requires r64 destination"); return 1; }
            enc_vex(c, ab, 0x0F, 1, 1, 0, 0x7E, 0, d, 0, s);
            return 1;
        }
        if (d->type == OT_MEM && s->type == OT_XMM) {
            if (d->size && d->size != 8) { aerr(e, "vmovq memory operand must be qword"); return 1; }
            enc_vex(c, ab, 0x0F, 1, 0, 0, 0xD6, 0, s, 0, d);
            return 1;
        }
        aerr(e, "unknown vmovq operands"); return 1;
    }
    if (d->type == OT_XMM && s->type == OT_REG) {
        if (s->size != 4) { aerr(e, "vmovd requires r32 source"); return 1; }
        enc_vex(c, ab, 0x0F, 1, 0, 0, 0x6E, 0, d, 0, s);
        return 1;
    }
    if (d->type == OT_XMM && s->type == OT_MEM) {
        if (s->size && s->size != 4) { aerr(e, "vmovd memory operand must be dword"); return 1; }
        enc_vex(c, ab, 0x0F, 1, 0, 0, 0x6E, 0, d, 0, s);
        return 1;
    }
    if (d->type == OT_REG && s->type == OT_XMM) {
        if (d->size != 4) { aerr(e, "vmovd requires r32 destination"); return 1; }
        enc_vex(c, ab, 0x0F, 1, 0, 0, 0x7E, 0, d, 0, s);
        return 1;
    }
    if (d->type == OT_MEM && s->type == OT_XMM) {
        if (d->size && d->size != 4) { aerr(e, "vmovd memory operand must be dword"); return 1; }
        enc_vex(c, ab, 0x0F, 1, 0, 0, 0x7E, 0, s, 0, d);
        return 1;
    }
    aerr(e, "unknown vmovd operands"); return 1;
}

enum vex_cvt_kind { CVT_PAIR, CVT_SRC_XMM, CVT_DEST_XMM, CVT_SCALAR_NDS, CVT_SI2FP, CVT_FP2SI };
struct vex_cvt_ins { const char *name; unsigned char map, pp, op, kind; };
static const struct vex_cvt_ins vex_cvt[] = {
    {"vcvtdq2ps",1,0,0x5B,CVT_PAIR},{"vcvtps2dq",1,1,0x5B,CVT_PAIR},{"vcvttps2dq",1,2,0x5B,CVT_PAIR},
    {"vcvtdq2pd",1,2,0xE6,CVT_SRC_XMM},{"vcvtps2pd",1,0,0x5A,CVT_SRC_XMM},
    {"vcvtpd2dq",1,3,0xE6,CVT_DEST_XMM},{"vcvttpd2dq",1,1,0xE6,CVT_DEST_XMM},
    {"vcvtpd2ps",1,1,0x5A,CVT_DEST_XMM},
    {"vcvtsd2ss",1,3,0x5A,CVT_SCALAR_NDS},{"vcvtss2sd",1,2,0x5A,CVT_SCALAR_NDS},
    {"vcvtsi2ss",1,2,0x2A,CVT_SI2FP},{"vcvtsi2sd",1,3,0x2A,CVT_SI2FP},
    {"vcvtsd2si",1,3,0x2D,CVT_FP2SI},{"vcvttsd2si",1,3,0x2C,CVT_FP2SI},
    {"vcvtss2si",1,2,0x2D,CVT_FP2SI},{"vcvttss2si",1,2,0x2C,CVT_FP2SI},
};

static int vex_emit_cvt(struct asctx *c, struct abuf *ab, struct asm_err *e,
                        const struct vex_cvt_ins *t, const char *op,
                        const struct oper *ops, int nops)
{
    if (t->kind == CVT_PAIR) {
        if (nops != 2) { aerr(e, "%s requires two operands", op); return 1; }
        const struct oper *d = &ops[0], *s = &ops[1];
        if (!vex_is_vec(d) || !(vex_is_vec(s) || s->type == OT_MEM) ||
            (vex_is_vec(s) && s->type != d->type)) {
            aerr(e, "%s requires matching vector operands", op); return 1;
        }
        enc_vex(c, ab, t->map, t->pp, 0, d->type == OT_YMM, t->op, 0, d, 0, s);
        return 1;
    }
    if (t->kind == CVT_SRC_XMM) {
        if (nops != 2) { aerr(e, "%s requires two operands", op); return 1; }
        const struct oper *d = &ops[0], *s = &ops[1];
        if (!vex_is_vec(d) || !(s->type == OT_XMM || s->type == OT_MEM)) {
            aerr(e, "%s requires vector destination and xmm/memory source", op); return 1;
        }
        enc_vex(c, ab, t->map, t->pp, 0, d->type == OT_YMM, t->op, 0, d, 0, s);
        return 1;
    }
    if (t->kind == CVT_DEST_XMM) {
        if (nops != 2) { aerr(e, "%s requires two operands", op); return 1; }
        const struct oper *d = &ops[0], *s = &ops[1];
        if (d->type != OT_XMM || !(s->type == OT_XMM || s->type == OT_YMM || s->type == OT_MEM)) {
            aerr(e, "%s requires xmm destination and vector/memory source", op); return 1;
        }
        int l = 0;
        if (s->type == OT_YMM) l = 1;
        else if (s->type == OT_MEM) {
            if (s->size != 16 && s->size != 32) {
                aerr(e, "%s memory operand requires xmmword/ymmword width", op); return 1;
            }
            l = s->size == 32;
        }
        enc_vex(c, ab, t->map, t->pp, 0, l, t->op, 0, d, 0, s);
        return 1;
    }
    if (t->kind == CVT_SCALAR_NDS) {
        if (nops != 3) { aerr(e, "%s requires xmm, xmm, xmm/m", op); return 1; }
        const struct oper *d = &ops[0], *s1 = &ops[1], *s2 = &ops[2];
        if (d->type != OT_XMM || s1->type != OT_XMM ||
            !(s2->type == OT_XMM || s2->type == OT_MEM)) {
            aerr(e, "%s requires xmm, xmm, xmm/m", op); return 1;
        }
        enc_vex(c, ab, t->map, t->pp, 0, 0, t->op, s1->reg, d, 0, s2);
        return 1;
    }
    if (t->kind == CVT_SI2FP) {
        if (nops != 3) { aerr(e, "%s requires xmm, xmm, r/m", op); return 1; }
        const struct oper *d = &ops[0], *s1 = &ops[1], *s2 = &ops[2];
        if (d->type != OT_XMM || s1->type != OT_XMM ||
            !(s2->type == OT_REG || s2->type == OT_MEM)) {
            aerr(e, "%s requires xmm, xmm, r/m", op); return 1;
        }
        int w = 0;
        if (s2->type == OT_REG) {
            if (s2->size != 4 && s2->size != 8) { aerr(e, "%s integer operand must be r32 or r64", op); return 1; }
            w = s2->size == 8;
        } else {
            if (s2->size != 4 && s2->size != 8) {
                aerr(e, "%s memory operand requires dword/qword width", op); return 1;
            }
            w = s2->size == 8;
        }
        enc_vex(c, ab, t->map, t->pp, w, 0, t->op, s1->reg, d, 0, s2);
        return 1;
    }
    if (t->kind == CVT_FP2SI) {
        if (nops != 2) { aerr(e, "%s requires r32/r64, xmm/m", op); return 1; }
        const struct oper *d = &ops[0], *s = &ops[1];
        if (d->type != OT_REG || (d->size != 4 && d->size != 8) ||
            !(s->type == OT_XMM || s->type == OT_MEM)) {
            aerr(e, "%s requires r32/r64, xmm/m", op); return 1;
        }
        enc_vex(c, ab, t->map, t->pp, d->size == 8, 0, t->op, 0, d, 0, s);
        return 1;
    }
    return 0;
}

static int vex_emit_broadcast(struct asctx *c, struct abuf *ab, struct asm_err *e,
                              const char *op, const struct oper *ops, int nops)
{
    if (nops != 2) { aerr(e, "%s requires two operands", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1];
    if (!vex_is_vec(d) || !(s->type == OT_XMM || s->type == OT_MEM)) {
        aerr(e, "%s requires vector destination and xmm/memory source", op); return 1;
    }
    int is_sd = strcmp(op, "vbroadcastsd") == 0;
    int is_ss = strcmp(op, "vbroadcastss") == 0;
    if (strcmp(op, "vpbroadcastb") == 0 || strcmp(op, "vpbroadcastw") == 0 ||
        strcmp(op, "vpbroadcastd") == 0 || strcmp(op, "vpbroadcastq") == 0) {
        int bytes = op[strlen(op) - 1] == 'b' ? 1 : op[strlen(op) - 1] == 'w' ? 2 :
                    op[strlen(op) - 1] == 'd' ? 4 : 8;
        if (s->type == OT_MEM && s->size && s->size != bytes) {
            aerr(e, "%s memory operand width mismatch", op); return 1;
        }
        static const char *const nms[] = { "vpbroadcastb", "vpbroadcastw", "vpbroadcastd", "vpbroadcastq" };
        static const unsigned char ops_[] = { 0x78, 0x79, 0x58, 0x59 };
        int idx = 0;
        for (int i = 0; i < 4; i++) if (strcmp(op, nms[i]) == 0) idx = i;
        int l = d->type == OT_YMM;
        enc_vex(c, ab, 2, 1, 0, l, ops_[idx], 0, d, 0, s);
        return 1;
    }
    if (is_sd) {
        if (d->type != OT_YMM) { aerr(e, "vbroadcastsd requires a ymm destination"); return 1; }
        if (s->type == OT_MEM && s->size && s->size != 8) {
            aerr(e, "vbroadcastsd memory operand must be qword"); return 1;
        }
        enc_vex(c, ab, 2, 1, 0, 1, 0x19, 0, d, 0, s);
        return 1;
    }
    if (is_ss) {
        if (s->type == OT_MEM && s->size && s->size != 4) {
            aerr(e, "vbroadcastss memory operand must be dword"); return 1;
        }
        enc_vex(c, ab, 2, 1, 0, d->type == OT_YMM, 0x18, 0, d, 0, s);
        return 1;
    }
    return 0;
}

static int vex_emit_mov_scalar_or_mask(struct asctx *c, struct abuf *ab, struct asm_err *e,
                                       const char *op, const struct oper *ops, int nops)
{
    if (nops != 2) { aerr(e, "%s requires two operands", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1];
    if (strcmp(op, "vmovmskps") == 0 || strcmp(op, "vmovmskpd") == 0 ||
        strcmp(op, "vpmovmskb") == 0) {
        if (d->type != OT_REG || (d->size != 4 && d->size != 8) || !vex_is_vec(s)) {
            aerr(e, "%s requires r32/r64, xmm/ymm", op); return 1;
        }
        int pp = strcmp(op, "vmovmskps") == 0 ? 0 : 1;
        int oc = strcmp(op, "vpmovmskb") == 0 ? 0xD7 : 0x50;
        enc_vex(c, ab, 0x0F, pp, 0, s->type == OT_YMM, oc, 0, d, 0, s);
        return 1;
    }
    return 0;
}

static int vex_emit_extract(struct asctx *c, struct abuf *ab, struct asm_err *e,
                            const char *op, const struct oper *ops, int nops)
{
    if (nops != 3) { aerr(e, "%s requires xmm/m128, ymm, imm8", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1];
    if (!(d->type == OT_XMM || d->type == OT_MEM) || s->type != OT_YMM ||
        ops[2].type != OT_IMM) {
        aerr(e, "%s requires xmm/m128, ymm, imm8", op); return 1;
    }
    if (d->type == OT_MEM && d->size && d->size != 16) {
        aerr(e, "%s memory destination width mismatch", op); return 1;
    }
    if (!vex_imm8(c, e, op, ops[2].imm, 0)) return 1;
    int oc = strcmp(op, "vextractf128") == 0 ? 0x19 : 0x39;
    g_rip_tail = 1;
    enc_vex(c, ab, 3, 1, 0, 1, oc, 0, s, 0, d);
    g_rip_tail = 0;
    vex_put_imm8(ab, ops[2].imm);
    return 1;
}

static int vex_emit_permil(struct asctx *c, struct abuf *ab, struct asm_err *e,
                           const char *op, const struct oper *ops, int nops)
{
    int is_ps = strcmp(op, "vpermilps") == 0;
    if (nops != 3) { aerr(e, "%s requires three operands", op); return 1; }
    const struct oper *d = &ops[0];
    if (!vex_is_vec(d)) { aerr(e, "%s requires a vector destination", op); return 1; }
    if (ops[2].type == OT_IMM) {
        const struct oper *s = &ops[1];
        if (!(vex_is_vec(s) || s->type == OT_MEM) ||
            (vex_is_vec(s) && s->type != d->type)) {
            aerr(e, "%s requires matching vector operands", op); return 1;
        }
        if (!vex_imm8(c, e, op, ops[2].imm, 1)) return 1;
        g_rip_tail = 1;
        enc_vex(c, ab, 3, 1, 0, d->type == OT_YMM, is_ps ? 0x04 : 0x05, 0, d, 0, s);
        g_rip_tail = 0;
        vex_put_imm8(ab, ops[2].imm);
        return 1;
    }
    if (!vex_triple_ok(d, &ops[1], &ops[2], 0)) {
        aerr(e, "%s requires matching vector operands", op); return 1;
    }
    enc_vex(c, ab, 2, 1, 0, d->type == OT_YMM, is_ps ? 0x0C : 0x0D, ops[1].reg, d, 0, &ops[2]);
    return 1;
}

static int vex_emit_blendv(struct asctx *c, struct abuf *ab, struct asm_err *e,
                           const char *op, const struct oper *ops, int nops)
{
    if (nops != 4) { aerr(e, "%s requires dst, src1, src2, mask", op); return 1; }
    const struct oper *d = &ops[0], *s1 = &ops[1], *s2 = &ops[2], *m = &ops[3];
    if (!vex_is_vec(d) || !vex_is_vec(s1) || s1->type != d->type ||
        !(s2->type == OT_XMM || s2->type == OT_YMM || s2->type == OT_MEM) ||
        (vex_is_vec(s2) && s2->type != d->type) ||
        !vex_is_vec(m) || m->type != d->type) {
        aerr(e, "%s requires matching vector operands and mask", op); return 1;
    }
    int oc = strcmp(op, "vblendvps") == 0 ? 0x4A : 0x4B;
    g_rip_tail = 1;
    enc_vex(c, ab, 3, 1, 0, d->type == OT_YMM, oc, s1->reg, d, 0, s2);
    g_rip_tail = 0;
    apush(ab, (unsigned char)((m->reg & 0xF) << 4));
    return 1;
}

static int vex_emit_pextr(struct asctx *c, struct abuf *ab, struct asm_err *e,
                          const char *op, const struct oper *ops, int nops)
{
    if (nops != 3) { aerr(e, "%s requires r/m, xmm, imm8", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1];
    if (!(d->type == OT_REG || d->type == OT_MEM) || s->type != OT_XMM ||
        ops[2].type != OT_IMM) {
        aerr(e, "%s requires r/m, xmm, imm8", op); return 1;
    }
    if (!vex_imm8(c, e, op, ops[2].imm, 0)) return 1;
    if (strcmp(op, "vpextrw") == 0 && d->type == OT_REG) {
        if (d->size != 4 && d->size != 8) { aerr(e, "vpextrw destination must be r32/r64"); return 1; }
        enc_vex(c, ab, 0x0F, 1, 0, 0, 0xC5, 0, d, 0, s);
        vex_put_imm8(ab, ops[2].imm);
        return 1;
    }
    const char *p = op + 1;   /* 去掉 v，与 SSE 名称同形 */
    int oc, w = 0;
    if (strcmp(p, "pextrb") == 0) oc = 0x14;
    else if (strcmp(p, "pextrw") == 0) oc = 0x15;
    else if (strcmp(p, "pextrd") == 0) oc = 0x16;
    else if (strcmp(p, "pextrq") == 0) { oc = 0x16; w = 1; }
    else { aerr(e, "unknown %s", op); return 1; }
    if (d->type == OT_REG) {
        if (strcmp(p, "pextrb") == 0) {
            if (d->size != 4 && d->size != 8) { aerr(e, "vpextrb destination must be r32/r64"); return 1; }
        } else if (strcmp(p, "pextrd") == 0) {
            if (d->size != 4) { aerr(e, "vpextrd destination must be r32"); return 1; }
        } else if (strcmp(p, "pextrq") == 0) {
            if (d->size != 8) { aerr(e, "vpextrq destination must be r64"); return 1; }
        }
    }
    g_rip_tail = 1;
    enc_vex(c, ab, 3, 1, w, 0, oc, 0, s, 0, d);
    g_rip_tail = 0;
    vex_put_imm8(ab, ops[2].imm);
    return 1;
}

static int vex_emit_pinsr(struct asctx *c, struct abuf *ab, struct asm_err *e,
                          const char *op, const struct oper *ops, int nops)
{
    if (nops != 4) { aerr(e, "%s requires xmm, xmm, r/m, imm8", op); return 1; }
    const struct oper *d = &ops[0], *s1 = &ops[1], *s2 = &ops[2];
    if (d->type != OT_XMM || s1->type != OT_XMM ||
        !(s2->type == OT_REG || s2->type == OT_MEM) || ops[3].type != OT_IMM) {
        aerr(e, "%s requires xmm, xmm, r/m, imm8", op); return 1;
    }
    if (!vex_imm8(c, e, op, ops[3].imm, 0)) return 1;
    const char *p = op + 1;
    int map, oc, w = 0;
    if (strcmp(p, "pinsrb") == 0) { map = 3; oc = 0x20; }
    else if (strcmp(p, "pinsrw") == 0) { map = 1; oc = 0xC4; }
    else if (strcmp(p, "pinsrd") == 0) { map = 3; oc = 0x22; }
    else if (strcmp(p, "pinsrq") == 0) { map = 3; oc = 0x22; w = 1; }
    else { aerr(e, "unknown %s", op); return 1; }
    if (s2->type == OT_REG) {
        if (strcmp(p, "pinsrb") == 0) {
            if (s2->size != 4 && s2->size != 8) { aerr(e, "vpinsrb source must be r32/r64"); return 1; }
        } else if (strcmp(p, "pinsrw") == 0) {
            if (s2->size != 4 && s2->size != 8) { aerr(e, "vpinsrw source must be r32/r64"); return 1; }
        } else if (strcmp(p, "pinsrd") == 0) {
            if (s2->size != 4) { aerr(e, "vpinsrd source must be r32"); return 1; }
        } else if (s2->size != 8) { aerr(e, "vpinsrq source must be r64"); return 1; }
    }
    g_rip_tail = 1;
    enc_vex(c, ab, map, 1, w, 0, oc, s1->reg, d, 0, s2);
    g_rip_tail = 0;
    vex_put_imm8(ab, ops[3].imm);
    return 1;
}

static int vex_emit_shift(struct asctx *c, struct abuf *ab, struct asm_err *e,
                          const char *op, const struct oper *ops, int nops,
                          const struct sse_shift_ins *sh)
{
    if (nops != 3) { aerr(e, "%s requires dst, src, imm8 or count", op); return 1; }
    const struct oper *d = &ops[0], *s = &ops[1], *cnt = &ops[2];
    if (!vex_is_vec(d)) { aerr(e, "%s requires a vector destination", op); return 1; }
    int l = d->type == OT_YMM;
    if (cnt->type == OT_IMM) {
        if (!(vex_is_vec(s) || s->type == OT_MEM) || (vex_is_vec(s) && s->type != d->type)) {
            aerr(e, "%s requires matching vector operands", op); return 1;
        }
        if (s->type == OT_MEM && s->size && s->size != (l ? 32 : 16)) {
            aerr(e, "%s memory operand width mismatch", op); return 1;
        }
        if (!vex_imm8(c, e, op, cnt->imm, 0)) return 1;
        g_rip_tail = 1;
        enc_vex(c, ab, 0x0F, 1, 0, l, sh->op_imm, d->reg, NULL, sh->ext_imm, s);
        g_rip_tail = 0;
        vex_put_imm8(ab, cnt->imm);
        return 1;
    }
    if (!sh->op_reg) { aerr(e, "%s requires an imm8 count", op); return 1; }
    if (!vex_is_vec(s) || s->type != d->type ||
        !(cnt->type == OT_XMM || cnt->type == OT_MEM)) {
        aerr(e, "%s requires a vector source and xmm/memory count", op); return 1;
    }
    if (cnt->type == OT_MEM && cnt->size && cnt->size != 16) {
        aerr(e, "%s shift count memory operand must be xmmword", op); return 1;
    }
    enc_vex(c, ab, 0x0F, 1, 0, l, sh->op_reg, s->reg, d, 0, cnt);
    return 1;
}

static int vex_emit_fma(struct asctx *c, struct abuf *ab, struct asm_err *e,
                        const char *op, const struct oper *ops, int nops)
{
    static const struct { const char *n; int base; int subadd; } fam[] = {
        {"fmaddsub", 0x96, 1}, {"fmsubadd", 0x97, 1},
        {"fnmadd", 0x9C, 0}, {"fnmsub", 0x9E, 0},
        {"fmadd", 0x98, 0}, {"fmsub", 0x9A, 0},
    };
    const char *p = op + 1;
    int base = -1, subadd = 0;
    const char *rest = NULL;
    for (size_t i = 0; i < sizeof fam / sizeof fam[0]; i++) {
        size_t L = strlen(fam[i].n);
        if (strncmp(p, fam[i].n, L) == 0 && p[L] >= '0' && p[L] <= '9') {
            base = fam[i].base;
            subadd = fam[i].subadd;
            rest = p + L;
            break;
        }
    }
    if (!rest || strlen(rest) != 5) return 0;
    int off;
    if (strncmp(rest, "132", 3) == 0) off = 0;
    else if (strncmp(rest, "213", 3) == 0) off = 0x10;
    else if (strncmp(rest, "231", 3) == 0) off = 0x20;
    else return 0;
    const char *suf = rest + 3;
    int scalar, w;
    if (strcmp(suf, "ps") == 0) { scalar = 0; w = 0; }
    else if (strcmp(suf, "pd") == 0) { scalar = 0; w = 1; }
    else if (strcmp(suf, "ss") == 0) { scalar = 1; w = 0; }
    else if (strcmp(suf, "sd") == 0) { scalar = 1; w = 1; }
    else return 0;
    if (subadd && scalar) return 0;
    if (nops != 3) { aerr(e, "%s requires dst, src1, src2", op); return 1; }
    const struct oper *d = &ops[0], *s1 = &ops[1], *s2 = &ops[2];
    unsigned flags = scalar ? VX_SCALAR : 0;
    if (!vex_triple_ok(d, s1, s2, flags)) {
        aerr(e, "%s requires matching vector operands", op); return 1;
    }
    int l = scalar ? 0 : (d->type == OT_YMM);
    enc_vex(c, ab, 2, 1, w, l, base + off + (scalar ? 1 : 0), s1->reg, d, 0, s2);
    return 1;
}

/* VEX 指令分派：返回 1 表示已识别（含报错），0 表示非 VEX 助记符 */
static int asm_vex(struct asctx *c, struct abuf *ab, struct asm_err *e, const char *op,
                   const struct oper *ops, int nops)
{
    if (strncmp(op, "vfmadd", 6) == 0 || strncmp(op, "vfmsub", 6) == 0 ||
        strncmp(op, "vfnmadd", 7) == 0 || strncmp(op, "vfnmsub", 7) == 0)
        return vex_emit_fma(c, ab, e, op, ops, nops);
    if (strcmp(op, "vmovss") == 0)
        return vex_emit_mov_scalar(c, ab, e, op, ops, nops, 2, 4);
    if (strcmp(op, "vmovsd") == 0)
        return vex_emit_mov_scalar(c, ab, e, op, ops, nops, 3, 8);
    if (strcmp(op, "vmovd") == 0 || strcmp(op, "vmovq") == 0)
        return vex_emit_movdq(c, ab, e, op, ops, nops);
    for (size_t i = 0; i < sizeof vex_cvt / sizeof vex_cvt[0]; i++)
        if (strcmp(op, vex_cvt[i].name) == 0)
            return vex_emit_cvt(c, ab, e, &vex_cvt[i], op, ops, nops);
    if (strcmp(op, "vbroadcastss") == 0 || strcmp(op, "vbroadcastsd") == 0 ||
        strcmp(op, "vpbroadcastb") == 0 || strcmp(op, "vpbroadcastw") == 0 ||
        strcmp(op, "vpbroadcastd") == 0 || strcmp(op, "vpbroadcastq") == 0)
        return vex_emit_broadcast(c, ab, e, op, ops, nops);
    if (strcmp(op, "vmovmskps") == 0 || strcmp(op, "vmovmskpd") == 0 ||
        strcmp(op, "vpmovmskb") == 0)
        return vex_emit_mov_scalar_or_mask(c, ab, e, op, ops, nops);
    if (strcmp(op, "vextractf128") == 0 || strcmp(op, "vextracti128") == 0)
        return vex_emit_extract(c, ab, e, op, ops, nops);
    if (strcmp(op, "vpermilps") == 0 || strcmp(op, "vpermilpd") == 0)
        return vex_emit_permil(c, ab, e, op, ops, nops);
    if (strcmp(op, "vblendvps") == 0 || strcmp(op, "vblendvpd") == 0)
        return vex_emit_blendv(c, ab, e, op, ops, nops);
    if (strcmp(op, "vpextrb") == 0 || strcmp(op, "vpextrw") == 0 ||
        strcmp(op, "vpextrd") == 0 || strcmp(op, "vpextrq") == 0)
        return vex_emit_pextr(c, ab, e, op, ops, nops);
    if (strcmp(op, "vpinsrb") == 0 || strcmp(op, "vpinsrw") == 0 ||
        strcmp(op, "vpinsrd") == 0 || strcmp(op, "vpinsrq") == 0)
        return vex_emit_pinsr(c, ab, e, op, ops, nops);
    if (strcmp(op, "vldmxcsr") == 0 || strcmp(op, "vstmxcsr") == 0) {
        if (nops != 1 || ops[0].type != OT_MEM) {
            aerr(e, "%s requires a memory operand", op); return 1;
        }
        enc_vex(c, ab, 0x0F, 0, 0, 0, 0xAE, 0, NULL,
                strcmp(op, "vldmxcsr") == 0 ? 2 : 3, &ops[0]);
        return 1;
    }
    if (op[0] == 'v') {
        for (size_t i = 0; i < sizeof sse_shift / sizeof sse_shift[0]; i++) {
            if (strcmp(op + 1, sse_shift[i].name) == 0)
                return vex_emit_shift(c, ab, e, op, ops, nops, &sse_shift[i]);
        }
    }
    for (size_t i = 0; i < sizeof vex_nds4 / sizeof vex_nds4[0]; i++)
        if (strcmp(op, vex_nds4[i].name) == 0)
            return vex_emit_nds(c, ab, e, &vex_nds4[i], op, ops, nops);
    for (size_t i = 0; i < sizeof vex_nds3 / sizeof vex_nds3[0]; i++)
        if (strcmp(op, vex_nds3[i].name) == 0)
            return vex_emit_nds(c, ab, e, &vex_nds3[i], op, ops, nops);
    for (size_t i = 0; i < sizeof vex_nd3 / sizeof vex_nd3[0]; i++)
        if (strcmp(op, vex_nd3[i].name) == 0)
            return vex_emit_nd3(c, ab, e, &vex_nd3[i], op, ops, nops);
    for (size_t i = 0; i < sizeof vex_nd2 / sizeof vex_nd2[0]; i++)
        if (strcmp(op, vex_nd2[i].name) == 0)
            return vex_emit_nd2(c, ab, e, &vex_nd2[i], op, ops, nops);
    for (size_t i = 0; i < sizeof vex_mov / sizeof vex_mov[0]; i++)
        if (strcmp(op, vex_mov[i].name) == 0)
            return vex_emit_mov(c, ab, e, &vex_mov[i], op, ops, nops);
    return 0;
}

/* ---------- 节表 ---------- */
static void sec_init(struct asctx *c)
{
    static const struct secinfo base[S_COUNT] = {
        {".text",    0x6, 0, 16},
        {".rodata",  0x2, 0, 8},
        {".data",    0x3, 0, 8},
        {".bss",     0x3, 1, 8},
        {".mortise", 0x2, 0, 1},
    };
    c->nsec = S_COUNT;
    for (int i = 0; i < S_COUNT; i++) c->sinfo[i] = base[i];
}

static int sec_find(struct asctx *c, const char *name)
{
    for (int i = 0; i < c->nsec; i++)
        if (strcmp(c->sinfo[i].name, name) == 0) return i;
    return -1;
}

static int sec_add_custom(struct asctx *c, const char *name, int flags, int nobits,
                          uint64_t align, struct asm_err *e)
{
    if (c->nsec >= AS_MAX_SECTIONS) {
        if (!e->buf[0]) aerr(e, "too many sections (limit %d)", AS_MAX_SECTIONS);
        return -1;
    }
    int idx = c->nsec++;
    char *nm = strdup(name);
    c->sinfo[idx].name = nm ? nm : name;
    c->sinfo[idx].flags = flags;
    c->sinfo[idx].nobits = nobits;
    c->sinfo[idx].align = align < 1 ? 1 : align;
    return idx;
}

/* ---------- 一行处理 ---------- */
static void process_line_inner(struct asctx *c, const char *line, int real, struct asm_err *e)
{
    c->real = real; c->err = e;   /* sym_addr 用：第二遍才能报未定义符号 */
    struct abuf *ab = real ? &c->sec[(int)c->cur] : &c->count[(int)c->cur];
    const char *s = line;
    while (isspace((unsigned char)*s)) s++;
    if (!*s || *s == '#') return;

    /* 标签 */
    if (strchr(s, ':')) {
        /* 找冒号，冒号前为标签名（不含空白） */
        const char *colon = strchr(s, ':');
        if (colon && (colon == s || !isspace((unsigned char)colon[-1]))) {
            /* 确认整行只是一个标签 */
            const char *q = colon + 1; while (*q && isspace((unsigned char)*q)) q++;
            if (!*q) {
                char name[256]; size_t L = (size_t)(colon - s);
                while (L > 0 && isspace((unsigned char)s[L-1])) L--;
                if (L && L < sizeof name) { memcpy(name, s, L); name[L] = 0; def_sym(c, name, here(c, ab), (int)c->cur); }
                return;
            }
        }
    }

    /* 分词（用空白和逗号分隔，保留地址括号整体） */
    char toks[12][256]; int nt = 0; memset(toks, 0, sizeof toks);
    char buf[2048]; strncpy(buf, s, sizeof buf - 1); buf[sizeof buf - 1] = 0;
    char *p = buf;
    while (*p && nt < 12) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (!*p) break;
        char *start = p;
        /* 括号内整体作为一段（避免空格破坏 [rip + sym]） */
        int depth = 0;
        while (*p && !(isspace((unsigned char)*p) && depth == 0) && *p != ',') {
            if (*p == '[') depth++;
            else if (*p == ']') depth--;
            p++;
        }
        size_t L = (size_t)(p - start);
        if (L >= 256) L = 255;
        memcpy(toks[nt], start, L); toks[nt][L] = 0;
        nt++;
    }

    /* 伪指令 */
    if (toks[0][0] == '.') {
        if (strcmp(toks[0], ".file") == 0 && nt >= 2) {
            int idx = atoi(toks[1]);
            const char *q = strchr(s, '"');
            if (q && idx >= 1 && idx <= 64) {
                const char *qend = strrchr(q + 1, '"');
                size_t nlen = qend ? (size_t)(qend - (q + 1)) : strlen(q + 1);
                char *nm = (char *)calloc(1, nlen + 1);
                if (nm) {
                    memcpy(nm, q + 1, nlen);
                    free(c->dbg_files[idx - 1]);
                    c->dbg_files[idx - 1] = nm;
                    if (idx > c->dbg_nfiles) c->dbg_nfiles = idx;
                }
            }
            return;
        }
        if (strcmp(toks[0], ".loc") == 0 && nt >= 3) {
            if (!c->real) {   /* 第一遍记录：偏移与第二遍一致 */
                struct dbgline *d = (struct dbgline *)calloc(1, sizeof *d);
                if (d) {
                    d->off = here(c, ab);
                    d->sec = (int)c->cur;
                    d->file = atoi(toks[1]);
                    d->line = atoi(toks[2]);
                    d->col = nt >= 4 ? atoi(toks[3]) : 0;
                    d->next = c->dlines;
                    c->dlines = d;
                }
            }
            return;
        }
        if (nt >= 2 && strcmp(toks[0], ".section") == 0) {
            const char *nm = toks[1];
            int have_flags = 0, flags = 0, have_type = 0, nobits = 0;
            int ti = 2;
            if (nt >= 3 && toks[2][0] != '@') {
                have_flags = 1;
                const char *fs = toks[2];
                if (*fs == '"') fs++;
                for (; *fs && *fs != '"'; fs++) {
                    switch (*fs) {
                        case 'a': flags |= 0x2; break;
                        case 'w': flags |= 0x1; break;
                        case 'x': flags |= 0x4; break;
                        default:
                            if (!e->buf[0]) aerr(e, "unsupported section flag '%c' in '%s'", *fs, toks[1]);
                            return;
                    }
                }
                ti = 3;
            }
            if (nt > ti) {
                const char *ts = toks[ti];
                if (*ts == '@') ts++;
                if (strcmp(ts, "nobits") == 0) { have_type = 1; nobits = 1; }
                else if (strcmp(ts, "progbits") == 0) { have_type = 1; nobits = 0; }
                else { if (!e->buf[0]) aerr(e, "unsupported section type '%s' in '%s'", toks[ti], toks[1]); return; }
            }
            int idx = sec_find(c, nm);
            if (idx >= 0) {
                if (have_flags && c->sinfo[idx].flags != flags) {
                    if (!e->buf[0]) aerr(e, "section '%s' flags conflict (existing 0x%x, requested 0x%x)",
                                         nm, c->sinfo[idx].flags, flags);
                    return;
                }
                if (have_type && c->sinfo[idx].nobits != nobits) {
                    if (!e->buf[0]) aerr(e, "section '%s' type conflict (existing %s, requested %s)",
                                         nm, c->sinfo[idx].nobits ? "nobits" : "progbits",
                                         nobits ? "nobits" : "progbits");
                    return;
                }
                c->cur = (enum skind)idx;
                return;
            }
            /* 自定义节：缺省的 flags/type 按节名推断（码生路径总是显式给 flags） */
            int dflags = 0, dnobits = 0;
            uint64_t dalign = 8;
            if (strcmp(nm, ".text") == 0 || strncmp(nm, ".text.", 6) == 0) { dflags = 0x6; dalign = 16; }
            else if (strcmp(nm, ".rodata") == 0 || strncmp(nm, ".rodata.", 8) == 0) { dflags = 0x2; }
            else if (strcmp(nm, ".bss") == 0 || strncmp(nm, ".bss.", 5) == 0) { dflags = 0x3; dnobits = 1; }
            else if (strcmp(nm, ".data") == 0 || strncmp(nm, ".data.", 6) == 0) { dflags = 0x3; }
            else { dflags = 0x3; }
            if (!have_flags) flags = dflags;
            if (!have_type) nobits = dnobits;
            if (flags & 0x4) dalign = dalign < 16 ? 16 : dalign;
            int ni = sec_add_custom(c, nm, flags, nobits, dalign, e);
            if (ni >= 0) c->cur = (enum skind)ni;
            return;
        }
        if (strcmp(toks[0], ".intel_syntax") == 0) return;
        if ((strcmp(toks[0], ".globl") == 0 || strcmp(toks[0], ".global") == 0) && nt >= 2) { glob_sym(c, toks[1]); return; }
        if (strcmp(toks[0], ".weak") == 0 && nt >= 2) { weak_sym(c, toks[1]); return; }
        if ((strcmp(toks[0], ".p2align") == 0 || strcmp(toks[0], ".align") == 0) && nt >= 2) {
            int pow = atoi(toks[1]);
            if (pow < 0 || pow > 16) { aerr(e, "unsupported alignment %s", toks[1]); return; }
            size_t al = (size_t)1 << pow;
            if ((uint64_t)al > c->sinfo[(int)c->cur].align) c->sinfo[(int)c->cur].align = (uint64_t)al;
            size_t rem = ab->len % al;
            if (rem) for (size_t i = 0; i < al - rem; i++) apush(ab, 0);
            return;
        }
        if (strcmp(toks[0], ".zero") == 0 && nt >= 2) { int n = atoi(toks[1]); for (int i = 0; i < n; i++) apush(ab, 0); return; }
        if (strcmp(toks[0], ".byte") == 0 && nt >= 2) { apush(ab, (unsigned char)atoi(toks[1])); return; }
        if ((strcmp(toks[0], ".asciz") == 0 || strcmp(toks[0], ".string") == 0 || strcmp(toks[0], ".ascii") == 0)) {
            /* 从**原行**取引号内内容（分词会按空白/逗号切开字符串字面量）：
             * 支持 \n \t \r \0 \\ \" \' \xNN，两种形式都以 NUL 结尾（.asciz/.string） */
            const char *q = strchr(s, '"');
            if (!q) { aerr(e, "expected string literal after %s", toks[0]); return; }
            for (const char *sp = q + 1; *sp && *sp != '"'; sp++) {
                unsigned char ch = (unsigned char)*sp;
                if (ch == '\\' && sp[1]) {
                    sp++;
                    switch (*sp) {
                        case 'n': ch = '\n'; break;
                        case 't': ch = '\t'; break;
                        case 'r': ch = '\r'; break;
                        case '0': ch = 0; break;
                        case '\\': ch = '\\'; break;
                        case '"': ch = '"'; break;
                        case '\'': ch = '\''; break;
                        case 'x': {
                            int v = 0, k = 0;
                            while (k < 2 && isxdigit((unsigned char)sp[1])) {
                                sp++;
                                v = v * 16 + (isdigit((unsigned char)*sp) ? *sp - '0' : (tolower((unsigned char)*sp) - 'a' + 10));
                                k++;
                            }
                            ch = (unsigned char)v; break;
                        }
                        default: ch = (unsigned char)*sp; break;
                    }
                }
                apush(ab, ch);
            }
            apush(ab, 0);
            return;
        }
        if (strcmp(toks[0], ".quad") == 0 && nt >= 2) {
            if (isdigit((unsigned char)toks[1][0]) || toks[1][0] == '-') { int64_t v = strtoll(toks[1], NULL, 10); abytes(ab, &v, 8); }
            else if (c->obj) {
                /* 数据里的符号引用（虚表条目）：ET_REL **一律发 R_X86_64_64 重定位**，
                 * 包括同节（`.data` → `.data`）的引用 —— 同节写「节内偏移」是错的：
                 * 链接/加载后节基址变化，裸偏移会变成野指针；症状：枚举实现接口时
                 * 单例里的虚表指针存的是 0x60（.data 内偏移），`[VT+16]` 取到 0x70 ⇒
                 * SIGSEGV（`docs/05` 的「枚举实现接口」示例因此崩溃） */
                obj_reloc(c, toks[1], R_X86_64_64_, here(c, ab), 0);
                uint64_t z = 0; abytes(ab, &z, 8);
            } else { uint64_t v = sym_addr(c, toks[1]); abytes(ab, &v, 8); }
            return;
        }
        if (strcmp(toks[0], ".double") == 0 && nt >= 2) { double d = strtod(toks[1], NULL); abytes(ab, &d, 8); return; }
        aerr(e, "unknown directive %s", toks[0]); return;
    }

    /* 指令：mnemonic 为第一个词，操作数文本取原行剩余部分（保留逗号） */
    const char *op = toks[0];

    /* `lock` 前缀（原子操作需要）：`lock xadd [mem], reg` 里 `lock` 是独立一个词
     * 这里是**指令解析入口之后再分词**的位置，所以直接在 op 取定后跳过它并把剩余文本
     * 重新当一条指令解析 —— 发 0xF0 后把 s 前移，重新分词即可复用全套既有编码逻辑 */
    if (strcmp(op, "lock") == 0) {
        const char *ls2 = s;
        while (*ls2 && !isspace((unsigned char)*ls2)) ls2++;     /* 跳过 "lock" */
        while (isspace((unsigned char)*ls2)) ls2++;
        if (!*ls2) { aerr(e, "missing instruction after lock"); return; }
        apush(ab, 0xF0);
        s = ls2;
        /* 重新分词（与函数开头同一套规则） */
        process_line_inner(c, s, real, e);
        return;
    }
    /* 全屏障（`mfence`，无操作数） */
    if (strcmp(op, "mfence") == 0) { apush(ab, 0x0F); apush(ab, 0xAE); apush(ab, 0xF0); return; }
    /* 自旋等待提示（自旋锁用）：`pause` = F3 90；无操作数，
     * 位置在「缺操作数就报错」之前；落到那里会被当成 malformed */
    if (strcmp(op, "pause") == 0) { apush(ab, 0xF3); apush(ab, 0x90); return; }
    /* 扩展无操作数指令 */
    for (size_t zi = 0; zi < sizeof zero_ops / sizeof zero_ops[0]; zi++) {
        if (strcmp(op, zero_ops[zi].name) == 0) {
            if (has_rest(s)) { aerr(e, "%s takes no operands", op); return; }
            for (int k = 0; k < zero_ops[zi].n; k++) apush(ab, zero_ops[zi].b[k]);
            return;
        }
    }



    /* 无操作数指令 */
    /* 符号扩展/清零助记符（无操作数） */
    if (strcmp(op, "cdq") == 0) { apush(ab, 0x99); return; }
    if (strcmp(op, "cqo") == 0) { apush(ab, 0x48); apush(ab, 0x99); return; }
    if (strcmp(op, "cwde") == 0) { apush(ab, 0x98); return; }
    if (strcmp(op, "cdqe") == 0) { apush(ab, 0x48); apush(ab, 0x98); return; }
    if (strcmp(op, "cwd") == 0) { apush(ab, 0x66); apush(ab, 0x99); return; }
    if (strcmp(op, "ret") == 0) { apush(ab, 0xC3); return; }
    if (strcmp(op, "leave") == 0) { apush(ab, 0xC9); return; }
    if (strcmp(op, "hlt") == 0) { apush(ab, 0xF4); return; }
    if (strcmp(op, "syscall") == 0) { apush(ab, 0x0F); apush(ab, 0x05); return; }
    if (strcmp(op, "rdmsr") == 0) { apush(ab, 0x0F); apush(ab, 0x32); return; }
    if (strcmp(op, "wrmsr") == 0) { apush(ab, 0x0F); apush(ab, 0x30); return; }
    if (strcmp(op, "cpuid") == 0) { apush(ab, 0x0F); apush(ab, 0xA2); return; }
    if (strcmp(op, "rdtsc") == 0) { apush(ab, 0x0F); apush(ab, 0x31); return; }
    if (strcmp(op, "cli") == 0) { apush(ab, 0xFA); return; }
    if (strcmp(op, "sti") == 0) { apush(ab, 0xFB); return; }
    if (strcmp(op, "swapgs") == 0) { apush(ab, 0x0F); apush(ab, 0x01); apush(ab, 0xF8); return; }
    if (strcmp(op, "sysret") == 0 || strcmp(op, "sysretq") == 0) {
        apush(ab, 0x48); apush(ab, 0x0F); apush(ab, 0x07); return;
    }
    if (strcmp(op, "iretq") == 0) { apush(ab, 0x48); apush(ab, 0xCF); return; }
    if (strcmp(op, "pushfq") == 0) { apush(ab, 0x9C); return; }
    if (strcmp(op, "popfq") == 0) { apush(ab, 0x9D); return; }

    const char *rs = s;
    while (*rs && !isspace((unsigned char)*rs)) rs++;
    while (isspace((unsigned char)*rs)) rs++;
    if (!*rs) { aerr(e, "missing operand for %s", op); return; }
    char oper[1024]; snprintf(oper, sizeof oper, "%s", rs);

    /* 按逗号切操作数 */
    struct oper a, b;
    int has2 = 0;
    char *cm = strchr(oper, ',');
    if (cm) { *cm = 0; has2 = 1; }
    const char *pa = oper;
    int psz_a = strip_ptr(&pa);
    if (parse_oper(pa, &a) != 0) { aerr(e, "bad operand in '%s'", op); return; }
    if (a.type == OT_MEM && psz_a) a.size = psz_a;
    const char *pb = cm ? cm + 1 : "";
    int psz_b = strip_ptr(&pb);
    int b_ok = 0;
    if (has2) {
        if (parse_oper(pb, &b) != 0) { aerr(e, "bad operand2 in '%s'", op); return; }
        if (b.type == OT_MEM && psz_b) b.size = psz_b;
        b_ok = 1;
    }
    /* 宽度传递：mov reg, [mem] / mov [mem], reg */
    if (a.type == OT_REG && b_ok && b.type == OT_MEM && !b.size) b.size = a.size;
    if (a.type == OT_MEM && b_ok && b.type == OT_REG && !a.size) a.size = b.size;
    if (a.type == OT_MEM && !b_ok && !a.size) a.size = 8;   /* inc [mem] 默认 qword */
    if ((strcmp(op, "inc") == 0 || strcmp(op, "dec") == 0) && a.type == OT_MEM && !a.size) a.size = 8;

    /* 第三 / 第四操作数（三操作数指令、SSE imm8 与 VEX FMA / imm8 / blendv） */
    struct oper op3, op4;
    int has3 = 0, has4 = 0;
    char *cm3 = cm ? strchr(cm + 1, ',') : NULL;
    if (cm3) {
        *cm3 = 0;
        char *pc3 = cm3 + 1;
        char *cm4 = strchr(pc3, ',');
        if (cm4) { *cm4 = 0; has4 = 1; }
        const char *pc = pc3;
        int psz_op3 = strip_ptr(&pc);
        if (parse_oper(pc, &op3) != 0) { aerr(e, "bad operand3 in '%s'", op); return; }
        if (op3.type == OT_MEM && psz_op3) op3.size = psz_op3;
        has3 = 1;
        if (cm4) {
            const char *pc4 = cm4 + 1;
            int psz_op4 = strip_ptr(&pc4);
            if (parse_oper(pc4, &op4) != 0) { aerr(e, "bad operand4 in '%s'", op); return; }
            if (op4.type == OT_MEM && psz_op4) op4.size = psz_op4;
        }
    }

    /* AVX / VEX 指令（其余 VEX 助记符落回 unknown instruction） */
    if (op[0] == 'v') {
        struct oper vops[4];
        int vn = 1;
        vops[0] = a;
        if (has2) { vops[1] = b; vn = 2; }
        if (has3) { vops[2] = op3; vn = 3; }
        if (has4) { vops[3] = op4; vn = 4; }
        if (asm_vex(c, ab, e, op, vops, vn)) return;
    }

    /* `int imm8`（CD ib） */
    if (strcmp(op, "int") == 0) {
        if (has2 || a.type != OT_IMM) { aerr(e, "int requires an 8-bit immediate operand"); return; }
        if (a.imm < 0 || a.imm > 255) {
            aerr(e, "int: immediate 0x%llx does not fit in 8 bits", (unsigned long long)a.imm);
            return;
        }
        apush(ab, 0xCD);
        int8_t q = (int8_t)a.imm; abytes(ab, &q, 1);
        return;
    }
    /* `in` / `out`：8/16/32 位，端口为 imm8 或 dx */
    if (strcmp(op, "in") == 0 || strcmp(op, "out") == 0) {
        if (!has2) { aerr(e, "%s requires two operands", op); return; }
        int is_in = strcmp(op, "in") == 0;
        struct oper *dst = is_in ? &a : &b;   /* 数据寄存器 al/ax/eax */
        struct oper *port = is_in ? &b : &a;  /* 端口 imm8 或 dx */
        if (dst->type != OT_REG || dst->reg != 0 ||
            (dst->size != 1 && dst->size != 2 && dst->size != 4)) {
            aerr(e, "%s data operand must be al, ax or eax", op); return;
        }
        if (port->type == OT_IMM) {
            /* 端口立即数按 8 位截断（与 GNU as 的 shortened to 8 bits 一致） */
            if (dst->size == 2) apush(ab, 0x66);
            if (is_in) apush(ab, dst->size == 1 ? 0xE4 : 0xE5);
            else apush(ab, dst->size == 1 ? 0xE6 : 0xE7);
            int8_t q = (int8_t)port->imm; abytes(ab, &q, 1);
            return;
        }
        if (port->type == OT_REG && port->reg == 2 && port->size == 2) {
            if (dst->size == 2) apush(ab, 0x66);
            if (is_in) apush(ab, dst->size == 1 ? 0xEC : 0xED);
            else apush(ab, dst->size == 1 ? 0xEE : 0xEF);
            return;
        }
        aerr(e, "%s port operand must be dx or an 8-bit immediate", op);
        return;
    }
    /* `lgdt` / `lidt` / `invlpg`：内存操作数 */
    if (strcmp(op, "lgdt") == 0 || strcmp(op, "lidt") == 0) {
        if (has2 || a.type != OT_MEM) { aerr(e, "%s requires a memory operand", op); return; }
        emit_rex(ab, 0, NULL, &a);
        apush(ab, 0x0F); apush(ab, 0x01);
        enc_rm(c, ab, strcmp(op, "lgdt") == 0 ? 2 : 3, &a);
        return;
    }
    if (strcmp(op, "invlpg") == 0) {
        if (has2 || a.type != OT_MEM) { aerr(e, "invlpg requires a memory operand"); return; }
        emit_rex(ab, 0, NULL, &a);
        apush(ab, 0x0F); apush(ab, 0x01);
        enc_rm(c, ab, 7, &a);
        return;
    }
    /* `ltr r/m16`（0F 00 /3） */
    if (strcmp(op, "ltr") == 0) {
        if (has2 || (a.type != OT_REG && a.type != OT_MEM)) {
            aerr(e, "ltr requires a register or memory operand"); return;
        }
        emit_rex(ab, 0, NULL, &a);
        apush(ab, 0x0F); apush(ab, 0x00);
        enc_rm(c, ab, 3, &a);
        return;
    }

#define EMIT_OP(x) do { x } while (0)

    if (strcmp(op, "mov") == 0) {
        /* 段寄存器传送：8E /r（写 Sreg）/ 8C /r（读 Sreg）；REX.R 不用于 Sreg */
        if (a.type == OT_SEG || (b_ok && b.type == OT_SEG)) {
            if (a.type == OT_SEG && b_ok && b.type != OT_SEG && b.type != OT_IMM &&
                (b.type == OT_MEM || (b.type == OT_REG && b.size >= 2))) {
                emit_rex(ab, 0, NULL, &b);
                apush(ab, 0x8E);
                enc_rm(c, ab, a.reg, &b);
                return;
            }
            if (a.type != OT_SEG && a.type != OT_IMM && b_ok && b.type == OT_SEG &&
                (a.type == OT_MEM || (a.type == OT_REG && a.size >= 2))) {
                if (a.type == OT_REG && a.size == 2) apush(ab, 0x66);
                emit_rex(ab, 0, NULL, &a);
                apush(ab, 0x8C);
                enc_rm(c, ab, b.reg, &a);
                return;
            }
            aerr(e, "mov segment-register operands require r/m16 or r/m32/r/m64");
            return;
        }
        /* 控制寄存器传送：0F 20 /r（读 CR）/ 0F 22 /r（写 CR），r64 与 CR 同宽 */
        if (a.type == OT_CR || (b_ok && b.type == OT_CR)) {
            if (a.type == OT_CR && b_ok && b.type == OT_REG && b.size == 8) {
                emit_rex(ab, 0, &a, &b);
                apush(ab, 0x0F); apush(ab, 0x22);
                enc_rm(c, ab, a.reg, &b);
                return;
            }
            if (a.type == OT_REG && a.size == 8 && b_ok && b.type == OT_CR) {
                emit_rex(ab, 0, &b, &a);
                apush(ab, 0x0F); apush(ab, 0x20);
                enc_rm(c, ab, b.reg, &a);
                return;
            }
            aerr(e, "mov control-register operands require r64 and cr0..cr15");
            return;
        }
        if (a.type == OT_REG && !a.size) a.size = 8;
        if (b_ok && b.type == OT_REG && !b.size) b.size = a.size ? a.size : 8;
        /* mov reg/mem, imm */
        if (b_ok && b.type == OT_IMM) {
            if (a.type == OT_REG) {
                int64_t v = b.imm;
                if (a.size == 1) { emit_rex(ab, 0, NULL, &a); apush(ab, 0xB0 | (a.reg & 7)); int8_t q=(int8_t)v; abytes(ab,&q,1); }
                else if (a.size == 2) { apush(ab, 0x66); emit_rex(ab, 0, NULL, &a); apush(ab, 0xB8 | (a.reg & 7)); out_imm_le(ab, v, 2); }
                else if (a.size == 4) { emit_rex(ab, 0, NULL, &a); apush(ab, 0xB8 | (a.reg & 7)); out_imm_le(ab, v, 4); }
                else if (v >= -2147483648LL && v <= 2147483647LL) {
                    /* 能放进有符号 32 位的 r64 立即数：用 `C7 /0` + imm32（GNU as 的选择），
                     * 比 movabs（B8+rd + imm64）少 2 字节；一律走 movabs 时两条路径的
                     * 编码不同（指令级等价工具 225 个用例里唯一一处） */
                    emit_rex(ab, 1, NULL, &a); apush(ab, 0xC7); enc_rm(c, ab, 0, &a);
                    out_rel(ab, (int64_t)(int32_t)v);
                }
                else {
                    /* mov r64, imm64（movabs）：REX.W + B8+rd + 8 字节立即数
                     * REX.W 下的 B8+rd 是**10 字节**指令，立即数写满 8 字节 */
                    emit_rex(ab, 1, NULL, &a); apush(ab, 0xB8 | (a.reg & 7)); out_imm64(ab, v);
                }
            } else { /* mov [mem], imm */
                int sz = a.size ? a.size : 8;
                if (sz == 2) apush(ab, 0x66);
                emit_rex(ab, sz == 8, NULL, &a);
                apush(ab, sz == 1 ? 0xC6 : 0xC7);
                /* `[rip + sym]` 的 disp32 是**相对下一条指令**的偏移，而本指令在 disp32
                 * 之后还有立即数字节 ⇒ 需要告诉重定位逻辑「后面还有几个字节」
                 * g_rip_tail 恒为 0 时，`mov dword ptr [rip + sym], imm32` 的偏移
                 * 少算 4 ⇒ 实际写到 `sym + 4`（释放锁时写到锁的 +4，
                 * 真正那把锁永不解 → 第二次分配即死锁）；GNU as 的编码是正确的 */
                g_rip_tail = (sz == 1) ? 1 : (sz == 2) ? 2 : 4;
                enc_rm(c, ab, 0, &a);
                g_rip_tail = 0;
                if (sz == 1) { int8_t q=(int8_t)b.imm; abytes(ab,&q,1); }
                else if (sz == 2) out_imm_le(ab, b.imm, 2);
                else if (sz == 4) out_imm_le(ab, b.imm, 4);
                else { imm32_check(c, e, "mov [mem], imm", b.imm); out_rel(ab, (int64_t)(int32_t)b.imm); }
            }
            return;
        }
        /* mov reg/mem, reg 或 reg, mem */
        if (b_ok && b.type == OT_REG) {
            int sz = (a.type == OT_REG && a.size) ? a.size : (a.type == OT_MEM ? a.size : 8);
            if (sz == 2) apush(ab, 0x66);
            emit_rex(ab, sz == 8, &b, &a);
            apush(ab, sz == 1 ? 0x88 : 0x89);
            enc_rm(c, ab, b.reg, &a);
            return;
        }
        if (b_ok && a.type == OT_REG && (b.type == OT_MEM || b.type == OT_XMM)) {
            /* mov reg, [mem] */
            int sz = a.size ? a.size : 8;
            if (sz == 2) apush(ab, 0x66);
            emit_rex(ab, sz == 8, &a, &b);
            apush(ab, sz == 1 ? 0x8A : 0x8B);
            enc_rm(c, ab, a.reg, &b);
            return;
        }
        aerr(e, "unknown mov operands"); return;
    }
    if (strcmp(op, "movzx") == 0) {
        int sz = (b.type == OT_MEM && b.size) ? b.size : (b.type == OT_REG ? b.size : 1);
        emit_rex(ab, a.size == 8, &a, &b);
        apush(ab, 0x0F); apush(ab, (unsigned char)(sz == 2 ? 0xB7 : 0xB6));
        enc_rm(c, ab, a.reg, &b);
        return;
    }
    /* movsx r32/r64, r/m8|r/m16 ；movsxd r64, r/m32 */
    if (strcmp(op, "movsx") == 0 || strcmp(op, "movsxd") == 0) {
        int sz = (b.type == OT_MEM && b.size) ? b.size : (b.type == OT_REG ? b.size : 1);
        if (strcmp(op, "movsxd") == 0 || sz == 4) {
            emit_rex(ab, a.size == 8, &a, &b);
            apush(ab, 0x63); enc_rm(c, ab, a.reg, &b);
            return;
        }
        emit_rex(ab, a.size == 8, &a, &b);
        apush(ab, 0x0F); apush(ab, (unsigned char)(sz == 2 ? 0xBF : 0xBE));
        enc_rm(c, ab, a.reg, &b);
        return;
    }
    if (strcmp(op, "lea") == 0) {
        emit_rex(ab, 1, &a, &b); apush(ab, 0x8D); enc_rm(c, ab, a.reg, &b); return;
    }
    /* 原子读改写：`xadd`（交换并相加，返回旧值）与 `cmpxchg`（比较并交换）
     * 二者常带 `lock` 前缀（前缀由上面的 lock 分支发出） */
    if (strcmp(op, "xadd") == 0 && b_ok) {
        /* Intel 记法 `xadd r/m, reg`：opcode 0F C1 /r，reg 字段是**源**（第二个操作数） */
        int sz = (a.type == OT_MEM) ? a.size : (b.type == OT_REG ? b.size : 8);
        if (sz == 2) apush(ab, 0x66);
        emit_rex(ab, sz == 8, &b, &a);
        apush(ab, 0x0F); apush(ab, 0xC1);
        enc_rm(c, ab, b.reg, &a);
        return;
    }
    if (strcmp(op, "xchg") == 0 && b_ok) {
        /* `xchg r/m, reg`：opcode 87 /r */
        int sz = (a.type == OT_MEM) ? a.size : (b.type == OT_REG ? b.size : 8);
        if (sz == 2) apush(ab, 0x66);
        emit_rex(ab, sz == 8, &b, &a);
        apush(ab, 0x87);
        enc_rm(c, ab, b.reg, &a);
        return;
    }
    if (strcmp(op, "cmpxchg") == 0 && b_ok) {
        /* `cmpxchg r/m, reg`：opcode 0F B1 /r */
        int sz = (a.type == OT_MEM) ? a.size : (b.type == OT_REG ? b.size : 8);
        if (sz == 2) apush(ab, 0x66);
        emit_rex(ab, sz == 8, &b, &a);
        apush(ab, 0x0F); apush(ab, 0xB1);
        enc_rm(c, ab, b.reg, &a);
        return;
    }
    if (strcmp(op,"add")==0 || strcmp(op,"sub")==0 || strcmp(op,"and")==0 || strcmp(op,"or")==0 ||
        strcmp(op,"xor")==0 || strcmp(op,"cmp")==0) {
        int base_oc, ext;
        if (strcmp(op,"add")==0) { base_oc=0x00; ext=0; }
        else if (strcmp(op,"or")==0) { base_oc=0x08; ext=1; }
        else if (strcmp(op,"and")==0) { base_oc=0x20; ext=4; }
        else if (strcmp(op,"sub")==0) { base_oc=0x28; ext=5; }
        else if (strcmp(op,"xor")==0) { base_oc=0x30; ext=6; }
        else { base_oc=0x38; ext=7; }
        if (b_ok && b.type == OT_IMM) {
            int sz = (a.type == OT_REG && a.size) ? a.size : (a.type == OT_MEM ? a.size : 4);
            int is_acc = (a.type == OT_REG && a.reg == 0);
            int64_t v = b.imm;
            if (sz == 1) {
                if (is_acc) {                     /* AL, imm8（04/0C/24/2C/34/3C ib） */
                    apush(ab, (unsigned char)(base_oc + 4));
                    int8_t q = (int8_t)v;
                    abytes(ab, &q, 1);
                    return;
                }
                emit_rex(ab, 0, NULL, &a);
                /* 8 位形式是 0x80 /ext ib（0x83 是 dword 形式）：
                 * 用 0x83 时 `cmp byte ptr [rcx+rdx], 61` 变成 `cmp dword ptr ..., 0x3d` */
                apush(ab, 0x80);
                g_rip_tail = 1;                 /* disp32 之后还有 imm8 */
                enc_rm(c, ab, ext, &a);
                g_rip_tail = 0;
                int8_t q = (int8_t)v;
                abytes(ab, &q, 1);
                return;
            }
            /* 16/32 位立即数的符号扩展 8 位判定（GNU as 同款）：
             * 值在目标宽度内时按目标宽度取有符号值；16 位超出 16 位但仍在 32 位内时按 32 位取有符号值
             * 超出 32 位的值不做 8 位优化（编码按低 32 位截断） */
            int64_t vv = v;
            if (sz == 2) {
                if (v >= -32768 && v <= 65535) vv = (int64_t)(int16_t)(uint16_t)v;
                else if (v >= -2147483648LL && v <= 4294967295LL) vv = (int64_t)(int32_t)(uint32_t)v;
            } else if (sz == 4) {
                if (v >= -2147483648LL && v <= 4294967295LL) vv = (int64_t)(int32_t)(uint32_t)v;
            }
            int eb = (vv >= -128 && vv <= 127);
            if (sz == 2) apush(ab, 0x66);
            emit_rex(ab, sz == 8, NULL, &a);
            if (eb) {
                apush(ab, 0x83);
                g_rip_tail = 1;
                enc_rm(c, ab, ext, &a);
                g_rip_tail = 0;
                int8_t q = (int8_t)vv; abytes(ab, &q, 1);
                return;
            }
            if (is_acc) {                         /* AX/EAX/RAX, imm（05/0D/25/2D/35/3D） */
                apush(ab, (unsigned char)(base_oc + 5));
                if (sz == 8) { imm32_check(c, e, op, v); out_rel(ab, (int64_t)(int32_t)v); }
                else out_imm_le(ab, v, sz == 2 ? 2 : 4);
                return;
            }
            apush(ab, 0x81);
            g_rip_tail = sz == 2 ? 2 : 4;
            enc_rm(c, ab, ext, &a);
            g_rip_tail = 0;
            if (sz == 8) { imm32_check(c, e, op, v); out_rel(ab, (int64_t)(int32_t)v); }
            else out_imm_le(ab, v, sz == 2 ? 2 : 4);
            return;
        }
        if (a.type == OT_REG && b_ok && b.type == OT_REG) {
            int sz = a.size ? a.size : 8;
            if (sz == 2) apush(ab, 0x66);
            emit_rex(ab, sz == 8, &b, &a);
            /* 8 位形式用 0x00 基码（0x01 是 32 位形式）；用 0x01 时 `and al, cl` 变成
             * `and eax, ecx` */
            apush(ab, (unsigned char)((sz == 1 ? 0x00 : 0x01) | base_oc));   /* r/m, reg */
            enc_rm(c, ab, b.reg, &a);
            return;
        }
        if (a.type == OT_REG && b_ok && b.type == OT_MEM) {
            int sz = a.size ? a.size : 8;
            emit_rex(ab, sz == 8, &a, &b);
            apush(ab, (unsigned char)((sz == 1 ? 0x02 : 0x03) | base_oc));    /* reg, r/m */
            enc_rm(c, ab, a.reg, &b);
            return;
        }
        /* `add/or/and/sub/xor [mem], reg`（`lock` 前缀的原子读改写需要）：
         * 基码 +1 即 r/m←reg 形式（0x00/0x08/0x20/0x28/0x30 的 +1） */
        if (a.type == OT_MEM && b_ok && b.type == OT_REG) {
            int sz = (b.size ? b.size : (a.size ? a.size : 8));
            if (sz == 2) apush(ab, 0x66);
            emit_rex(ab, sz == 8, &b, &a);
            apush(ab, (unsigned char)((sz == 1 ? 0x00 : 0x01) | base_oc));    /* r/m, reg */
            enc_rm(c, ab, b.reg, &a);
            return;
        }
        aerr(e, "unknown alu operands for %s", op); return;
    }
    if (strcmp(op, "test") == 0) {
        int sz = (b_ok && b.type == OT_REG && b.size) ? b.size : (a.size ? a.size : 8);
        if (b_ok && b.type == OT_IMM) {
            int is_acc = (a.type == OT_REG && a.reg == 0);
            if (sz == 1) {
                if (is_acc) {                  /* AL, imm8（A8 ib） */
                    apush(ab, 0xA8);
                    int8_t q = (int8_t)b.imm;
                    abytes(ab, &q, 1);
                    return;
                }
                emit_rex(ab, 0, NULL, &a);
                apush(ab, 0xF6);
                g_rip_tail = 1;
                enc_rm(c, ab, 0, &a);
                g_rip_tail = 0;
                int8_t q = (int8_t)b.imm; abytes(ab, &q, 1);
                return;
            }
            if (is_acc) {                      /* AX/EAX/RAX, imm（A9 iw/id） */
                if (sz == 2) apush(ab, 0x66);
                emit_rex(ab, sz == 8, NULL, &a);
                apush(ab, 0xA9);
                if (sz == 8) { imm32_check(c, e, "test", b.imm); out_rel(ab, (int64_t)(int32_t)b.imm); }
                else out_imm_le(ab, b.imm, sz == 2 ? 2 : 4);
                return;
            }
            if (sz == 2) apush(ab, 0x66);
            emit_rex(ab, sz == 8, NULL, &a);
            apush(ab, 0xF7);
            g_rip_tail = (sz == 2) ? 2 : 4;
            enc_rm(c, ab, 0, &a);
            g_rip_tail = 0;
            if (sz == 8) { imm32_check(c, e, "test", b.imm); out_rel(ab, (int64_t)(int32_t)b.imm); }
            else out_imm_le(ab, b.imm, sz == 2 ? 2 : 4);
            return;
        }
        if (sz == 2) apush(ab, 0x66);
        emit_rex(ab, sz == 8, &b, &a);
        apush(ab, (unsigned char)(sz == 1 ? 0x84 : 0x85));
        enc_rm(c, ab, b.reg, &a);
        return;
    }
    /* 单操作数乘除与一元运算：F7 /ext（64 位加 REX.W） */
    if (strcmp(op, "idiv") == 0 || strcmp(op, "div") == 0 ||
        strcmp(op, "neg") == 0 || strcmp(op, "not") == 0 || strcmp(op, "mul") == 0 ||
        (strcmp(op, "imul") == 0 && strchr(rs, ',') == NULL)) {
        int ext = (strcmp(op, "not") == 0) ? 2 :
                  (strcmp(op, "neg") == 0) ? 3 :
                  (strcmp(op, "mul") == 0) ? 4 :
                  (strcmp(op, "imul") == 0) ? 5 :
                  (strcmp(op, "div") == 0) ? 6 : 7;
        int sz = (a.type == OT_REG && a.size) ? a.size : (a.size ? a.size : 8);
        if (sz == 2) apush(ab, 0x66);
        emit_rex(ab, sz == 8, NULL, &a);
        apush(ab, (unsigned char)(sz == 1 ? 0xF6 : 0xF7)); enc_rm(c, ab, ext, &a); return;
    }
    if (strcmp(op, "imul") == 0) {
        /* 三操作数 imul dest, src, imm（本后端使用） */
        struct oper d, s2, imm;
        char w[1024]; snprintf(w, sizeof w, "%s", rs);
        char *cm1 = strchr(w, ',');
        if (!cm1) return;
        *cm1 = 0; char *p1 = w; char *p2 = cm1 + 1;
        char *cm2 = strchr(p2, ',');
        if (cm2) {
            *cm2 = 0;
            const char *q1 = p1, *q2 = p2, *q3 = cm2 + 1;
            /* 三个操作数都要先剥掉 `dword ptr` 之类宽度前缀 —— 通用路径（约 574 行）
             * 用 strip_ptr 做这件事，这里漏掉时 `imul eax, dword ptr [rip+var], 3`
             * 把 `dword` 当**符号**解析（is_rip=0、base=-1），编出 `imul eax, [rdi], 3`，
             * 运行时读野地址 → SIGSEGV */
            int psz1 = strip_ptr(&q1), psz2 = strip_ptr(&q2);
            (void)strip_ptr(&q3);            /* 立即数上的宽度前缀无意义 */
            if (parse_oper(q1, &d) != 0) return;
            if (parse_oper(q2, &s2) != 0) return;
            if (parse_oper(q3, &imm) != 0) return;
            if (d.type == OT_MEM && psz1) d.size = psz1;
            if (s2.type == OT_MEM && psz2) s2.size = psz2;
            int sz = (d.type == OT_REG && d.size) ? d.size : (s2.size ? s2.size : 8);
            if (sz == 2) apush(ab, 0x66);
            emit_rex(ab, sz == 8, &d, &s2);
            int64_t v = imm.imm;
            if (v >= -128 && v <= 127) { g_rip_tail = 1; apush(ab, 0x6B); enc_rm(c, ab, d.reg, &s2); g_rip_tail = 0; int8_t q=(int8_t)v; abytes(ab,&q,1); }
            else {
                int iw = (sz == 2) ? 2 : 4;
                g_rip_tail = iw; apush(ab, 0x69); enc_rm(c, ab, d.reg, &s2); g_rip_tail = 0;
                if (sz == 8) { imm32_check(c, e, "imul", v); out_imm_le(ab, v, 4); }
                else out_imm_le(ab, v, iw);
            }
            return;
        }
        /* 两操作数 imul r, r/m；第二操作数是**立即数**时为 `imul r, imm`
         * （Intel 写法 `imul eax, 5`），走 0x6B/0x69 —— 按 `0x0F AF` 编时
         * 立即数被当成内存操作数，编出 `imul eax, [rdi]` */
        int sz = (a.type == OT_REG && a.size) ? a.size : 8;
        if (b.type == OT_IMM) {
            int64_t v = b.imm;
            if (sz == 2) apush(ab, 0x66);
            emit_rex(ab, sz == 8, &a, &a);
            if (v >= -128 && v <= 127) { apush(ab, 0x6B); enc_rm(c, ab, a.reg, &a); int8_t q=(int8_t)v; abytes(ab,&q,1); }
            else {
                int iw = (sz == 2) ? 2 : 4;
                apush(ab, 0x69); enc_rm(c, ab, a.reg, &a);
                if (sz == 8) { imm32_check(c, e, "imul", v); out_imm_le(ab, v, 4); }
                else out_imm_le(ab, v, iw);
            }
            return;
        }
        if (sz == 2) apush(ab, 0x66);
        emit_rex(ab, sz == 8, &a, &b);
        apush(ab, 0x0F); apush(ab, 0xAF); enc_rm(c, ab, a.reg, &b); return;
    }
    if (strcmp(op, "inc") == 0 || strcmp(op, "dec") == 0) {
        if (a.size == 2) apush(ab, 0x66);
        emit_rex(ab, a.size == 8, NULL, &a);
        apush(ab, (unsigned char)(a.size == 1 ? 0xFE : 0xFF));
        enc_rm(c, ab, strcmp(op, "inc") == 0 ? 0 : 1, &a); return;
    }
    /* 移位：`shl reg, cl`（D3 /4）与 `shl reg, 1`（D1 /4）两种形式都要区分宽度
     * 只发 D1（隐含移位 1）时，码生的 `shl eax, cl` 变成「左移 1 位」 */
    if (strcmp(op, "shl") == 0 || strcmp(op, "shr") == 0 || strcmp(op, "sar") == 0 ||
        strcmp(op, "sal") == 0 || strcmp(op, "rol") == 0 || strcmp(op, "ror") == 0) {
        int ext = (strcmp(op, "rol") == 0) ? 0 : (strcmp(op, "ror") == 0) ? 1 :
                  (strcmp(op, "shl") == 0 || strcmp(op, "sal") == 0) ? 4 :
                  (strcmp(op, "shr") == 0) ? 5 : 7;
        if (a.type != OT_REG && a.type != OT_MEM) { aerr(e, "unsupported shift operand for %s", op); return; }
        int sz = (a.type == OT_REG && a.size) ? a.size : (a.size ? a.size : 8);
        int by_cl = (b_ok && b.type == OT_REG && b.reg == 1 && b.size == 1);
        int by_imm = (b_ok && b.type == OT_IMM);
        if (!by_cl && !by_imm) { aerr(e, "unsupported shift form for %s", op); return; }
        if (sz == 2) apush(ab, 0x66);
        emit_rex(ab, sz == 8, NULL, &a);
        if (by_cl) {
            apush(ab, (unsigned char)(sz == 1 ? 0xD2 : 0xD3));   /* 8 位是 D2 */
            enc_rm(c, ab, ext, &a);
        } else if (b.imm == 1) {
            apush(ab, (unsigned char)(sz == 1 ? 0xD0 : 0xD1)); enc_rm(c, ab, ext, &a);   /* 短形式（GNU as 同款） */
        } else {
            imm8_check(c, e, op, b.imm);
            apush(ab, sz == 1 ? 0xC0 : 0xC1);
            g_rip_tail = 1;                  /* disp32 之后还有 imm8 */
            enc_rm(c, ab, ext, &a);
            g_rip_tail = 0;
            int8_t q = (int8_t)b.imm; abytes(ab, &q, 1);
        }
        return;
    }
    if (strcmp(op, "push") == 0) {
        if (a.type == OT_IMM) {
            /* push imm：把立即数当寄存器时一律编成 `push rax`（静默错码）
             * imm8 用 0x6A /5；imm32 用 0x68 */
            if (a.imm >= -128 && a.imm <= 127) { apush(ab, 0x6A); int8_t q = (int8_t)a.imm; abytes(ab, &q, 1); }
            else { apush(ab, 0x68); imm32_check(c, e, "push", a.imm); out_rel(ab, (int64_t)(int32_t)a.imm); }
            return;
        }
        if (a.type == OT_MEM) {
            if (a.size == 2) apush(ab, 0x66);
            emit_rex(ab, 0, NULL, &a); apush(ab, 0xFF); enc_rm(c, ab, 6, &a); return;
        }
        if (a.type != OT_REG) { aerr(e, "unsupported push operand"); return; }
        if (a.size == 2) apush(ab, 0x66);
        emit_rex(ab, 0, NULL, &a);
        apush(ab, (unsigned char)(0x50 | (a.reg & 7))); return;
    }
    if (strcmp(op, "pop") == 0) {
        if (has2) { aerr(e, "pop takes one operand"); return; }
        if (a.type == OT_MEM) {
            if (a.size == 2) apush(ab, 0x66);
            emit_rex(ab, 0, NULL, &a); apush(ab, 0x8F); enc_rm(c, ab, 0, &a); return;
        }
        if (a.type != OT_REG) { aerr(e, "unsupported pop operand"); return; }
        if (a.size != 2 && a.size != 4 && a.size != 8) { aerr(e, "unsupported pop operand"); return; }
        if (a.size == 2) apush(ab, 0x66);
        emit_rex(ab, 0, NULL, &a);
        apush(ab, (unsigned char)(0x58 | (a.reg & 7))); return;
    }
    if (strcmp(op, "call") == 0) {
        if (a.type == OT_REG || a.type == OT_MEM) { emit_rex(ab, 0, NULL, &a); apush(ab, 0xFF); enc_rm(c, ab, 2, &a); }
        else { apush(ab, 0xE8); emit_rel32_sym(c, ab, a.sym, R_X86_64_PLT32_, 0); }
        return;
    }
    if (strcmp(op, "jmp") == 0) {
        /* `jmp r/m64`（FF /4）：`jmp rax` 这类**间接跳转**落到 else 分支会当成
         * 符号引用 ⇒ 生成空符号名，汇编期报 `undefined symbol ''`（线程 trampoline 的 `jmp rax`）
         * GNU as 两种形式都支持 */
        if (a.type == OT_REG || a.type == OT_MEM) {
            /* GNU as 对 `jmp rax` 发 `FF /4` **不带** REX.W（`ff e0`）——
             * 与之保持一致；两条码生路径的编码长度不同（parity 报不一致） */
            emit_rex(ab, 0, NULL, &a); apush(ab, 0xFF); enc_rm(c, ab, 4, &a);
        }
        else { apush(ab, 0xE9); emit_rel32_sym(c, ab, a.sym, R_X86_64_PC32_, 0); }
        return;
    }
    if (op[0] == 'j' && op[1]) {
        int ccj = cc_code(op + 1);
        if (ccj >= 0) {
            apush(ab, 0x0F); apush(ab, (unsigned char)(0x80 | ccj));
            emit_rel32_sym(c, ab, a.sym, R_X86_64_PC32_, 0);
            return;
        }
    }
    if (op[0] == 's' && op[1] == 'e' && op[2] == 't' && op[3]) {
        int ccs = cc_code(op + 3);
        if (ccs >= 0) {
            if (a.type != OT_REG && a.type != OT_MEM) { aerr(e, "setcc requires a register or memory operand"); return; }
            emit_rex(ab, 0, NULL, &a);
            apush(ab, 0x0F); apush(ab, (unsigned char)(0x90 | ccs));
            enc_rm(c, ab, 0, &a);
            return;
        }
    }
    if (strcmp(op,"ret")==0){ apush(ab,0xC3); return; }
    if (strcmp(op,"leave")==0){ apush(ab,0xC9); return; }
    if (strcmp(op,"hlt")==0){ apush(ab,0xF4); return; }

    /* ---- 通用扩展：字节交换、双精度移位、条件传送、位测试、位计数 ---- */
    if (strcmp(op, "bswap") == 0) {
        if (has2 || a.type != OT_REG || (a.size != 4 && a.size != 8)) { aerr(e, "bswap requires r32 or r64"); return; }
        emit_rex(ab, a.size == 8, NULL, &a);
        apush(ab, 0x0F); apush(ab, (unsigned char)(0xC8 | (a.reg & 7)));
        return;
    }
    if (strcmp(op, "shld") == 0 || strcmp(op, "shrd") == 0) {
        if (!has3 || !b_ok || (a.type != OT_REG && a.type != OT_MEM) || b.type != OT_REG) {
            aerr(e, "%s requires r/m, r, imm8 or cl", op); return;
        }
        int is_imm = (op3.type == OT_IMM);
        int is_cl = (op3.type == OT_REG && op3.reg == 1 && op3.size == 1);
        if (!is_imm && !is_cl) { aerr(e, "%s count must be imm8 or cl", op); return; }
        if (is_imm) imm8_check(c, e, op, op3.imm);
        int sz = (a.type == OT_REG) ? a.size : (a.size ? a.size : b.size);
        if (sz != 2 && sz != 4 && sz != 8) { aerr(e, "unsupported width for %s", op); return; }
        if (sz == 2) apush(ab, 0x66);
        emit_rex(ab, sz == 8, &b, &a);
        int base = (strcmp(op, "shld") == 0) ? (is_imm ? 0xA4 : 0xA5) : (is_imm ? 0xAC : 0xAD);
        apush(ab, 0x0F); apush(ab, (unsigned char)base);
        if (is_imm) g_rip_tail = 1;
        enc_rm(c, ab, b.reg, &a);
        g_rip_tail = 0;
        if (is_imm) { int8_t q = (int8_t)op3.imm; abytes(ab, &q, 1); }
        return;
    }
    if (strncmp(op, "cmov", 4) == 0) {
        int ccm = cc_code(op + 4);
        if (ccm >= 0) {
            if (!has2 || has3 || a.type != OT_REG || !b_ok || (b.type != OT_REG && b.type != OT_MEM) ||
                (a.size != 2 && a.size != 4 && a.size != 8)) {
                aerr(e, "cmovcc requires r16/r32/r64, r/m"); return;
            }
            if (a.size == 2) apush(ab, 0x66);
            emit_rex(ab, a.size == 8, &a, &b);
            apush(ab, 0x0F); apush(ab, (unsigned char)(0x40 | ccm));
            enc_rm(c, ab, a.reg, &b);
            return;
        }
    }
    if (strcmp(op, "bt") == 0 || strcmp(op, "bts") == 0 || strcmp(op, "btr") == 0 || strcmp(op, "btc") == 0) {
        if (has3 || (a.type != OT_REG && a.type != OT_MEM) || !b_ok) {
            aerr(e, "%s requires r/m, r or r/m, imm8", op); return;
        }
        int ext = (strcmp(op, "bt") == 0) ? 4 : (strcmp(op, "bts") == 0) ? 5 :
                  (strcmp(op, "btr") == 0) ? 6 : 7;
        int oc = (strcmp(op, "bt") == 0) ? 0xA3 : (strcmp(op, "bts") == 0) ? 0xAB :
                 (strcmp(op, "btr") == 0) ? 0xB3 : 0xBB;
        if (a.type == OT_MEM && !a.size) { aerr(e, "%s memory operand requires a width qualifier", op); return; }
        int sz = a.size;
        if (sz != 2 && sz != 4 && sz != 8) { aerr(e, "unsupported width for %s", op); return; }
        int is_imm = (b.type == OT_IMM);
        if (is_imm) imm8_check(c, e, op, b.imm);
        else if (b.type != OT_REG) { aerr(e, "%s bit index must be a register or imm8", op); return; }
        if (sz == 2) apush(ab, 0x66);
        if (is_imm) {
            emit_rex(ab, sz == 8, NULL, &a);
            apush(ab, 0x0F); apush(ab, 0xBA);
            g_rip_tail = 1;
            enc_rm(c, ab, ext, &a);
            g_rip_tail = 0;
            int8_t q = (int8_t)b.imm; abytes(ab, &q, 1);
        } else {
            emit_rex(ab, sz == 8, &b, &a);
            apush(ab, 0x0F); apush(ab, (unsigned char)oc);
            enc_rm(c, ab, b.reg, &a);
        }
        return;
    }
    for (size_t i = 0; i < sizeof sse_gpr / sizeof sse_gpr[0]; i++) {
        if (strcmp(op, sse_gpr[i].name) == 0) {
            if (!has2 || has3 || a.type != OT_REG || !b_ok ||
                (b.type != OT_REG && b.type != OT_MEM) || (a.size != 2 && a.size != 4 && a.size != 8)) {
                aerr(e, "%s requires r16/r32/r64, r/m", op); return;
            }
            if (a.size == 2) apush(ab, 0x66);
            enc_sse(c, ab, sse_gpr[i].prefix, sse_gpr[i].map, sse_gpr[i].op, &a, 0, &b, a.size == 8);
            return;
        }
    }
    if (strcmp(op, "rdrand") == 0 || strcmp(op, "rdseed") == 0) {
        if (has2 || a.type != OT_REG || (a.size != 4 && a.size != 8)) {
            aerr(e, "%s requires r32 or r64", op); return;
        }
        emit_rex(ab, a.size == 8, NULL, &a);
        apush(ab, 0x0F); apush(ab, 0xC7);
        enc_rm(c, ab, (strcmp(op, "rdrand") == 0) ? 6 : 7, &a);
        return;
    }
    if (strcmp(op, "movnti") == 0) {
        if (has3 || a.type != OT_MEM || !b_ok || b.type != OT_REG || (b.size != 4 && b.size != 8)) {
            aerr(e, "movnti requires m32/m64, r32/r64"); return;
        }
        enc_sse(c, ab, 0, 0x0F, 0xC3, &b, 0, &a, b.size == 8);
        return;
    }
    if (strcmp(op, "movbe") == 0) {
        if (!has2 || has3) { aerr(e, "movbe requires r, m or m, r operands"); return; }
        if (a.type == OT_REG && b.type == OT_MEM) {
            int sz = a.size;
            if (sz != 2 && sz != 4 && sz != 8) { aerr(e, "unsupported width for movbe"); return; }
            enc_sse(c, ab, sz == 2 ? 0x66 : 0, 0x38, 0xF0, &a, 0, &b, sz == 8);
            return;
        }
        if (a.type == OT_MEM && b.type == OT_REG) {
            int sz = b.size;
            if (sz != 2 && sz != 4 && sz != 8) { aerr(e, "unsupported width for movbe"); return; }
            enc_sse(c, ab, sz == 2 ? 0x66 : 0, 0x38, 0xF1, &b, 0, &a, sz == 8);
            return;
        }
        aerr(e, "movbe requires r, m or m, r operands"); return;
    }

    /* ---- 整数 ↔ 浮点转换、掩码提取 ---- */
    for (size_t i = 0; i < sizeof sse_cvtreg / sizeof sse_cvtreg[0]; i++) {
        if (strcmp(op, sse_cvtreg[i].name) == 0) {
            if (!has2 || has3 || a.type != OT_REG || !b_ok || (b.type != OT_XMM && b.type != OT_MEM) ||
                (a.size != 4 && a.size != 8)) {
                aerr(e, "%s requires r32/r64, xmm/m", op); return;
            }
            enc_sse(c, ab, sse_cvtreg[i].prefix, sse_cvtreg[i].map, sse_cvtreg[i].op, &a, 0, &b, a.size == 8);
            return;
        }
    }
    for (size_t i = 0; i < sizeof sse_cvt2xmm / sizeof sse_cvt2xmm[0]; i++) {
        if (strcmp(op, sse_cvt2xmm[i].name) == 0) {
            if (!has2 || has3 || a.type != OT_XMM || !b_ok || (b.type != OT_REG && b.type != OT_MEM)) {
                aerr(e, "%s requires xmm, r/m", op); return;
            }
            if (b.type == OT_REG && b.size != 4 && b.size != 8) { aerr(e, "%s integer operand must be r32 or r64", op); return; }
            if (b.size != 0 && b.size != 4 && b.size != 8) { aerr(e, "unsupported memory width for %s", op); return; }
            enc_sse(c, ab, sse_cvt2xmm[i].prefix, sse_cvt2xmm[i].map, sse_cvt2xmm[i].op, &a, 0, &b, b.size == 8);
            return;
        }
    }
    for (size_t i = 0; i < sizeof sse_msk / sizeof sse_msk[0]; i++) {
        if (strcmp(op, sse_msk[i].name) == 0) {
            if (!has2 || has3 || a.type != OT_REG || !b_ok || b.type != OT_XMM) {
                aerr(e, "%s requires r32/r64, xmm", op); return;
            }
            enc_sse(c, ab, sse_msk[i].prefix, sse_msk[i].map, sse_msk[i].op, &a, 0, &b, 0);
            return;
        }
    }

    /* ---- xmm ↔ 通用寄存器传送（movd / movq） ---- */
    if (strcmp(op, "movd") == 0 || strcmp(op, "movq") == 0) {
        int is64 = (strcmp(op, "movq") == 0);
        if (!has2 || has3) { aerr(e, "%s requires two operands", op); return; }
        if (a.type == OT_XMM && b.type == OT_XMM) {
            if (!is64) { aerr(e, "movd requires r/m32, xmm or xmm, r/m32"); return; }
            enc_sse(c, ab, 0xF3, 0x0F, 0x7E, &a, 0, &b, 0);
            return;
        }
        if (a.type == OT_XMM && b.type == OT_MEM) {
            if (is64) {
                if (b.size && b.size != 8) { aerr(e, "movq memory operand must be qword"); return; }
                enc_sse(c, ab, 0xF3, 0x0F, 0x7E, &a, 0, &b, 0);
                return;
            }
            enc_sse(c, ab, 0x66, 0x0F, 0x6E, &a, 0, &b, b.size == 8);
            return;
        }
        if (a.type == OT_MEM && b.type == OT_XMM) {
            if (is64) {
                if (a.size && a.size != 8) { aerr(e, "movq memory operand must be qword"); return; }
                enc_sse(c, ab, 0x66, 0x0F, 0xD6, &b, 0, &a, 0);
                return;
            }
            enc_sse(c, ab, 0x66, 0x0F, 0x7E, &b, 0, &a, a.size == 8);
            return;
        }
        if (a.type == OT_XMM && b.type == OT_REG) {
            if (is64 && b.size != 8) { aerr(e, "movq requires r64, xmm or xmm, r64"); return; }
            if (b.size != 4 && b.size != 8) { aerr(e, "%s integer operand must be r32 or r64", op); return; }
            enc_sse(c, ab, 0x66, 0x0F, 0x6E, &a, 0, &b, b.size == 8);
            return;
        }
        if (a.type == OT_REG && b.type == OT_XMM) {
            if (is64 && a.size != 8) { aerr(e, "movq requires r64, xmm or xmm, r64"); return; }
            if (a.size != 4 && a.size != 8) { aerr(e, "%s integer operand must be r32 or r64", op); return; }
            enc_sse(c, ab, 0x66, 0x0F, 0x7E, &b, 0, &a, a.size == 8);
            return;
        }
        aerr(e, "unknown %s operands", op); return;
    }

    /* ---- SSE 传送（load/store 操作码不同） ---- */
    for (size_t i = 0; i < sizeof sse_mov / sizeof sse_mov[0]; i++) {
        if (strcmp(op, sse_mov[i].name) == 0) {
            if (has3) { aerr(e, "too many operands for %s", op); return; }
            if (a.type == OT_XMM && b_ok && (b.type == OT_XMM || b.type == OT_MEM)) {
                enc_sse(c, ab, sse_mov[i].prefix, 0x0F, sse_mov[i].load, &a, 0, &b, 0);
                return;
            }
            if (a.type == OT_MEM && b_ok && b.type == OT_XMM) {
                enc_sse(c, ab, sse_mov[i].prefix, 0x0F, sse_mov[i].store, &b, 0, &a, 0);
                return;
            }
            aerr(e, "%s requires xmm, xmm/m128 or m128, xmm", op); return;
        }
    }
    /* ---- 仅写内存的 SSE 传送 ---- */
    for (size_t i = 0; i < sizeof sse_store / sizeof sse_store[0]; i++) {
        if (strcmp(op, sse_store[i].name) == 0) {
            if (has3 || a.type != OT_MEM || !b_ok || b.type != OT_XMM) {
                aerr(e, "%s requires m128, xmm", op); return;
            }
            enc_sse(c, ab, sse_store[i].prefix, sse_store[i].map, sse_store[i].op, &b, 0, &a, 0);
            return;
        }
    }
    /* ---- 内存单操作数：MXCSR / FXSAVE / 预取 / 行刷新 ---- */
    for (size_t i = 0; i < sizeof sse_ext / sizeof sse_ext[0]; i++) {
        if (strcmp(op, sse_ext[i].name) == 0) {
            if (has2 || has3 || a.type != OT_MEM) { aerr(e, "%s requires a memory operand", op); return; }
            enc_sse(c, ab, sse_ext[i].prefix, sse_ext[i].map, sse_ext[i].op, NULL, sse_ext[i].ext, &a, 0);
            return;
        }
    }
    /* ---- xmm, xmm/m128 双操作数 ---- */
    for (size_t i = 0; i < sizeof sse_bin / sizeof sse_bin[0]; i++) {
        if (strcmp(op, sse_bin[i].name) == 0) {
            int blendv = (strcmp(op, "blendvps") == 0 || strcmp(op, "blendvpd") == 0);
            if (a.type != OT_XMM || !b_ok || (b.type != OT_XMM && b.type != OT_MEM)) {
                aerr(e, "%s requires xmm, xmm/m128", op); return;
            }
            if (has3) {
                if (!blendv || op3.type != OT_XMM || op3.reg != 0) { aerr(e, "too many operands for %s", op); return; }
            }
            if ((sse_bin[i].flags & SSE_REG_ONLY) && b.type != OT_XMM) { aerr(e, "%s requires an xmm source", op); return; }
            if ((sse_bin[i].flags & SSE_MEM_ONLY) && b.type != OT_MEM) { aerr(e, "%s requires a memory source", op); return; }
            enc_sse(c, ab, sse_bin[i].prefix, sse_bin[i].map, sse_bin[i].op, &a, 0, &b, 0);
            return;
        }
    }
    /* ---- xmm, xmm/m128, imm8 ---- */
    for (size_t i = 0; i < sizeof sse_imm / sizeof sse_imm[0]; i++) {
        if (strcmp(op, sse_imm[i].name) == 0) {
            if (!has3 || a.type != OT_XMM || !b_ok || (b.type != OT_XMM && b.type != OT_MEM) || op3.type != OT_IMM) {
                aerr(e, "%s requires xmm, xmm/m128, imm8", op); return;
            }
            /* 混排立即数接受有符号 8 位（-128..255），其余 imm8 操作数只接受 0..255（GNU as 同款） */
            if (strcmp(op, "shufps") == 0 || strcmp(op, "shufpd") == 0 ||
                strcmp(op, "pshufd") == 0 || strcmp(op, "pshufhw") == 0 || strcmp(op, "pshuflw") == 0) {
                if (op3.imm < -128 || op3.imm > 255) {
                    if (!e->buf[0]) aerr(e, "%s: immediate 0x%llx does not fit in 8 bits", op, (unsigned long long)op3.imm);
                    c->err = e;
                }
            } else imm8_check(c, e, op, op3.imm);
            g_rip_tail = 1;
            enc_sse(c, ab, sse_imm[i].prefix, sse_imm[i].map, sse_imm[i].op, &a, 0, &b, 0);
            g_rip_tail = 0;
            int8_t q = (int8_t)op3.imm; abytes(ab, &q, 1);
            return;
        }
    }
    /* ---- packed 移位：xmm 计数与 imm8 两种形式 ---- */
    for (size_t i = 0; i < sizeof sse_shift / sizeof sse_shift[0]; i++) {
        if (strcmp(op, sse_shift[i].name) == 0) {
            if (has3 || a.type != OT_XMM || !b_ok) { aerr(e, "%s requires xmm, xmm/m128 or xmm, imm8", op); return; }
            if (b.type == OT_IMM) {
                imm8_check(c, e, op, b.imm);
                enc_sse(c, ab, sse_shift[i].prefix, 0x0F, sse_shift[i].op_imm, NULL, sse_shift[i].ext_imm, &a, 0);
                int8_t q = (int8_t)b.imm; abytes(ab, &q, 1);
                return;
            }
            if (b.type != OT_XMM && b.type != OT_MEM) { aerr(e, "%s requires a shift count operand", op); return; }
            if (!sse_shift[i].op_reg) { aerr(e, "%s requires an imm8 count", op); return; }
            enc_sse(c, ab, sse_shift[i].prefix, 0x0F, sse_shift[i].op_reg, &a, 0, &b, 0);
            return;
        }
    }
    /* ---- 提取 / 插入 lane（第三操作数 imm8） ---- */
    if (strcmp(op, "pextrb") == 0 || strcmp(op, "pextrw") == 0 || strcmp(op, "pextrd") == 0 || strcmp(op, "pextrq") == 0) {
        if (!has3 || !b_ok || b.type != OT_XMM || (a.type != OT_REG && a.type != OT_MEM) || op3.type != OT_IMM) {
            aerr(e, "%s requires r/m, xmm, imm8", op); return;
        }
        imm8_check(c, e, op, op3.imm);
        g_rip_tail = 1;
        if (strcmp(op, "pextrw") == 0 && a.type == OT_REG) {
            if (a.size != 4 && a.size != 8) { aerr(e, "pextrw destination must be r32/r64"); g_rip_tail = 0; return; }
            enc_sse(c, ab, 0x66, 0x0F, 0xC5, &a, 0, &b, 0);
        } else if (strcmp(op, "pextrb") == 0) {
            enc_sse(c, ab, 0x66, 0x3A, 0x14, &b, 0, &a, 0);
        } else if (strcmp(op, "pextrw") == 0) {
            enc_sse(c, ab, 0x66, 0x3A, 0x15, &b, 0, &a, 0);
        } else if (strcmp(op, "pextrd") == 0) {
            if (a.type == OT_REG && a.size != 4) { aerr(e, "pextrd destination must be r32/m32"); g_rip_tail = 0; return; }
            enc_sse(c, ab, 0x66, 0x3A, 0x16, &b, 0, &a, 0);
        } else {
            if (a.type == OT_REG && a.size != 8) { aerr(e, "pextrq destination must be r64/m64"); g_rip_tail = 0; return; }
            enc_sse(c, ab, 0x66, 0x3A, 0x16, &b, 0, &a, 1);
        }
        g_rip_tail = 0;
        int8_t q = (int8_t)op3.imm; abytes(ab, &q, 1);
        return;
    }
    if (strcmp(op, "pinsrb") == 0 || strcmp(op, "pinsrw") == 0 || strcmp(op, "pinsrd") == 0 || strcmp(op, "pinsrq") == 0) {
        if (!has3 || a.type != OT_XMM || !b_ok || (b.type != OT_REG && b.type != OT_MEM) || op3.type != OT_IMM) {
            aerr(e, "%s requires xmm, r/m, imm8", op); return;
        }
        imm8_check(c, e, op, op3.imm);
        g_rip_tail = 1;
        if (strcmp(op, "pinsrw") == 0) {
            enc_sse(c, ab, 0x66, 0x0F, 0xC4, &a, 0, &b, 0);
        } else if (strcmp(op, "pinsrb") == 0) {
            if (b.type == OT_REG && b.size != 4 && b.size != 8) { aerr(e, "pinsrb source must be r32/r64/m8"); g_rip_tail = 0; return; }
            enc_sse(c, ab, 0x66, 0x3A, 0x20, &a, 0, &b, 0);
        } else if (strcmp(op, "pinsrd") == 0) {
            if (b.type == OT_REG && b.size != 4) { aerr(e, "pinsrd source must be r32/m32"); g_rip_tail = 0; return; }
            enc_sse(c, ab, 0x66, 0x3A, 0x22, &a, 0, &b, 0);
        } else {
            if (b.type == OT_REG && b.size != 8) { aerr(e, "pinsrq source must be r64/m64"); g_rip_tail = 0; return; }
            enc_sse(c, ab, 0x66, 0x3A, 0x22, &a, 0, &b, 1);
        }
        g_rip_tail = 0;
        int8_t q = (int8_t)op3.imm; abytes(ab, &q, 1);
        return;
    }
    aerr(e, "unknown instruction %s", op);
}

/* ---------- 两遍主流程 ---------- */
static void asm_err_line(struct asctx *c, struct asm_err *e)
{
    if (!e->buf[0] || strstr(e->buf, "(line ")) return;
    size_t l = strlen(e->buf);
    if (l < sizeof e->buf - 1)
        snprintf(e->buf + l, sizeof e->buf - l, " (line %d)", c->asm_line);
}

/* 一行可含多条以 ';' 分隔的语句（#asm 原文常见写法）；'#' 起为行注释，
 * C 风格块注释可跨行；字符串字面量与方括号内的 ';'、'#'、注释符按原文保留 */
static void process_line(struct asctx *c, const char *line, int real, struct asm_err *e)
{
    if (!c->block_comment) {
        const char *lp = line;
        while (*lp == ' ' || *lp == '\t' || *lp == '\r') lp++;
        if (lp[0] == '/' && lp[1] == '/') return;   /* 行首 // 整行注释 */
    }
    char buf[2048];
    size_t bn = 0; int q = 0;
    for (const char *p = line; *p && bn < sizeof buf - 1; p++) {
        if (c->block_comment) {
            if (*p == '*' && p[1] == '/') { c->block_comment = 0; p++; }
            continue;
        }
        if (q) {
            buf[bn++] = *p;
            if (*p == '\\' && p[1] && bn < sizeof buf - 1) { buf[bn++] = p[1]; p++; }
            else if (*p == '"') q = 0;
            continue;
        }
        if (*p == '"') { q = 1; buf[bn++] = *p; continue; }
        if (*p == '/' && p[1] == '*') { c->block_comment = 1; p++; continue; }
        if (*p == '#') break;
        buf[bn++] = *p;
    }
    buf[bn] = 0;
    const char *lead = buf;
    while (*lead && isspace((unsigned char)*lead)) lead++;
    if (*lead == '#') {
        g_imm_overflow = 0;
        process_line_inner(c, buf, real, e);
        if (g_imm_overflow && !e->buf[0]) { aerr(e, "immediate exceeds 64 bits"); c->err = e; }
        asm_err_line(c, e);
        return;
    }
    char seg[2048]; size_t sn = 0; int q2 = 0, depth = 0;
    for (size_t i = 0;; i++) {
        char ch = buf[i];
        int split = (ch == 0) || (ch == ';' && !q2 && depth == 0);
        if (split) {
            seg[sn] = 0;
            const char *t = seg;
            while (*t && isspace((unsigned char)*t)) t++;
            if (*t) {
                g_imm_overflow = 0;
                process_line_inner(c, t, real, e);
                if (e->buf[0]) { asm_err_line(c, e); return; }
                if (g_imm_overflow) { aerr(e, "immediate exceeds 64 bits"); c->err = e; asm_err_line(c, e); return; }
            }
            sn = 0;
            if (!ch) break;
            continue;
        }
        if (q2) {
            if (sn < sizeof seg - 1) seg[sn++] = ch;
            if (ch == '\\' && buf[i + 1]) { if (sn < sizeof seg - 1) seg[sn++] = buf[i + 1]; i++; continue; }
            if (ch == '"') q2 = 0;
            continue;
        }
        if (ch == '"') { q2 = 1; if (sn < sizeof seg - 1) seg[sn++] = ch; continue; }
        if (ch == '[') depth++;
        else if (ch == ']' && depth > 0) depth--;
        if (sn < sizeof seg - 1) seg[sn++] = ch;
    }
}

/* 一遍扫描：real=0 计量 / real=1 编码；分出来供 PE 写入器在自定义布局后复用 */
static int run_pass(struct asctx *c, const char *src, int real, struct asm_err *e)
{
    c->cur = S_TEXT;   /* 每遍都从 .text 开始（上一遍结束时停留在最后一个 .section） */
    c->block_comment = 0;
    const char *p = src; char line[2048];
    int lineno = 1;
    while (*p) {
        size_t i = 0; while (*p && *p != '\n' && i < sizeof line - 1) line[i++] = *p++; line[i] = 0;
        if (*p == '\n') p++;
        c->asm_line = lineno++;
        process_line(c, line, real, e); if (e->buf[0]) return -1;
    }
    return 0;
}

static int run_passes(struct asctx *c, const char *src, struct asm_err *e)
{
    /* 第一遍计量 */
    if (run_pass(c, src, 0, e) != 0) return -1;
    /* 对象模式（ET_REL）：不做段基址布局，所有段基址保持 0 ——
     * 于是 `here()` 返回**段内偏移**，符号 addr 也是段内偏移，重定位记录可直接用 */
    if (c->obj) {
        if (run_pass(c, src, 1, e) != 0) return -1;
        return 0;
    }
    /* 布局段基址：RX 组（.text + 自定义可执行节）在 0x401000 起，
     * RW 组（.rodata/.data/自定义数据节/.bss/自定义 NOBITS）从新页面开始
     * 与文本页重叠会令内核把该页降为 NX（SEGV_ACCERR） */
    uint64_t base = 0x00401000;
    c->base[S_TEXT] = base;
    base += c->count[S_TEXT].len;
    for (int i = S_COUNT; i < c->nsec; i++) {
        if (!(c->sinfo[i].flags & 0x4)) continue;
        uint64_t al = c->sinfo[i].align > 16 ? c->sinfo[i].align : 16;
        base = (base + al - 1) & ~(al - 1);
        c->base[i] = base;
        base += c->count[i].len;
    }
    base = (base + 0xFFF) & ~0xFFFull;    /* 翻到下一页 */
    c->base[S_RODATA] = base;
    {
        uint64_t al = c->sinfo[S_RODATA].align > 16 ? c->sinfo[S_RODATA].align : 16;
        base = (base + c->count[S_RODATA].len + al - 1) & ~(al - 1);
    }
    c->base[S_DATA] = base;
    {
        uint64_t al = c->sinfo[S_DATA].align > 16 ? c->sinfo[S_DATA].align : 16;
        base = (base + c->count[S_DATA].len + al - 1) & ~(al - 1);
    }
    for (int i = S_COUNT; i < c->nsec; i++) {
        if ((c->sinfo[i].flags & 0x4) || c->sinfo[i].nobits) continue;
        uint64_t al = c->sinfo[i].align < 1 ? 1 : c->sinfo[i].align;
        base = (base + al - 1) & ~(al - 1);
        c->base[i] = base;
        base += c->count[i].len;
    }
    c->base[S_BSS] = base;
    {
        uint64_t al = c->sinfo[S_BSS].align > 16 ? c->sinfo[S_BSS].align : 16;
        base = (base + c->count[S_BSS].len + al - 1) & ~(al - 1);
    }
    for (int i = S_COUNT; i < c->nsec; i++) {
        if ((c->sinfo[i].flags & 0x4) || !c->sinfo[i].nobits) continue;
        uint64_t al = c->sinfo[i].align < 1 ? 1 : c->sinfo[i].align;
        base = (base + al - 1) & ~(al - 1);
        c->base[i] = base;
        base += c->count[i].len;
    }
    c->base[S_META] = 0;
    /* 符号：地址为段基址 + 段内偏移 */
    for (struct asym *s = c->syms; s; s = s->next) {
        if (s->defined) s->addr = c->base[s->sec] + s->addr;
    }
    /* 第二遍编码 */
    if (run_pass(c, src, 1, e) != 0) return -1;
    return 0;
}

/* ---------- DWARF 行号（-g） ---------- */
static void dput8(struct abuf *b, unsigned v) { unsigned char c = (unsigned char)v; abytes(b, &c, 1); }
static void dput16(struct abuf *b, unsigned v) { unsigned char t[2] = {(unsigned char)v, (unsigned char)(v >> 8)}; abytes(b, t, 2); }
static void dput32(struct abuf *b, unsigned v) { unsigned char t[4] = {(unsigned char)v,(unsigned char)(v>>8),(unsigned char)(v>>16),(unsigned char)(v>>24)}; abytes(b, t, 4); }
static void dput64(struct abuf *b, uint64_t v) { unsigned char t[8]; for (int i = 0; i < 8; i++) t[i] = (unsigned char)(v >> (8*i)); abytes(b, t, 8); }
static void w32at(struct abuf *b, size_t off, unsigned v)
{
    if (off + 4 > b->len) return;
    b->d[off+0]=(unsigned char)v; b->d[off+1]=(unsigned char)(v>>8);
    b->d[off+2]=(unsigned char)(v>>16); b->d[off+3]=(unsigned char)(v>>24);
}
static void duleb(struct abuf *b, uint64_t v)
{
    while (v >= 0x80) { dput8(b, (unsigned)(v & 0x7f) | 0x80); v >>= 7; }
    dput8(b, (unsigned)v);
}
static void dsleb(struct abuf *b, int64_t v)
{
    int more = 1;
    while (more) {
        unsigned char c = (unsigned char)(v & 0x7f);
        v >>= 7;
        if ((v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40))) more = 0;
        else c |= 0x80;
        dput8(b, c);
    }
}
/* ET_REL 里的调试地址字段：值写 0、登记 R_X86_64_64 重定位（目标 .text 节符号 + 加数） */
struct dbgrel {
    int debug_sec;             /* 0 = .debug_line，1 = .debug_info */
    size_t off;                /* 在目标 debug 节内的偏移 */
    int64_t addend;
    struct dbgrel *next;
};

/* 生成 .debug_line（DWARF v4，64 位地址）与最小 .debug_info/.debug_abbrev（CU 只带行号表引用，
 * 让 gdb 能按 `file:line` 断点）；reloc=1（ET_REL）时地址字段写 0 并登记重定位 */
static void build_debug_dwarf(struct asctx *c, struct abuf *line, struct abuf *info, struct abuf *abbrev,
                              uint64_t text_base, int reloc, struct dbgrel **rels)
{
    /* 事件按 text 偏移排序（记录时是逆序链表） */
    size_t nev = 0;
    for (struct dbgline *d = c->dlines; d; d = d->next) if (d->sec == S_TEXT) nev++;
    struct dbgline **ev = (struct dbgline **)calloc(nev ? nev : 1, sizeof *ev);
    size_t k = 0;
    for (struct dbgline *d = c->dlines; d; d = d->next) if (d->sec == S_TEXT) ev[k++] = d;
    for (size_t i = 1; i < nev; i++) {   /* 插入排序 */
        struct dbgline *x = ev[i];
        size_t j = i;
        while (j > 0 && ev[j-1]->off > x->off) { ev[j] = ev[j-1]; j--; }
        ev[j] = x;
    }
    /* ---- .debug_line ---- */
    size_t unit_start = line->len;
    dput32(line, 0);                       /* unit_length 占位 */
    dput16(line, 4);                       /* version */
    size_t hdr_len_at = line->len;
    dput32(line, 0);                       /* header_length 占位 */
    dput8(line, 1);                        /* min_inst_length */
    dput8(line, 1);                        /* max_ops_per_inst（v4） */
    dput8(line, 1);                        /* default_is_stmt */
    dput8(line, 0xfb);                     /* line_base = -5 */
    dput8(line, 14);                       /* line_range */
    dput8(line, 13);                       /* opcode_base */
    { static const unsigned char sl[12] = {0,1,1,1,1,0,0,0,1,0,0,1};
      for (int i = 0; i < 12; i++) dput8(line, sl[i]); }
    dput8(line, 0);                        /* include_directories 结束 */
    for (int i = 1; i <= c->dbg_nfiles; i++) {
        const char *nm = c->dbg_files[i-1] ? c->dbg_files[i-1] : "<unknown>";
        abytes(line, nm, strlen(nm) + 1);
        duleb(line, 0); duleb(line, 0); duleb(line, 0);
    }
    dput8(line, 0);                        /* file_names 结束 */
    w32at(line, hdr_len_at, (unsigned)(line->len - (hdr_len_at + 4)));
    /* 程序：每条事件 set_address + 行/列推进 + copy */
    uint64_t addr = 0, file = 1, lnum = 1, col = 0;
    for (size_t i = 0; i < nev; i++) {
        struct dbgline *d = ev[i];
        uint64_t a = text_base + d->off;
        if (a != 0 || addr != 0) {   /* reloc 模式下首地址也发（值 0 + 重定位） */
            dput8(line, 0); duleb(line, 9); dput8(line, 0x02);
            if (reloc) {
                struct dbgrel *r = (struct dbgrel *)calloc(1, sizeof *r);
                if (r) { r->debug_sec = 0; r->off = line->len; r->addend = (int64_t)d->off; r->next = *rels; *rels = r; }
                dput64(line, 0);
            } else dput64(line, a);
            addr = a;
        }
        if (d->line > 0 && (uint64_t)d->line != lnum) {
            dput8(line, 3); dsleb(line, (int64_t)d->line - (int64_t)lnum);
            lnum = (uint64_t)d->line;
        }
        if (d->file > 0 && (uint64_t)d->file != file) { dput8(line, 4); duleb(line, (uint64_t)d->file); file = (uint64_t)d->file; }
        if (d->col > 0 && (uint64_t)d->col != col) { dput8(line, 5); duleb(line, (uint64_t)d->col); col = (uint64_t)d->col; }
        dput8(line, 1);                    /* DW_LNS_copy */
    }
    dput8(line, 0); duleb(line, 1); dput8(line, 0x01);   /* DW_LNE_end_sequence */
    w32at(line, unit_start, (unsigned)(line->len - unit_start - 4));
    /* ---- .debug_abbrev：1 = compile_unit（无子节点） ---- */
    duleb(abbrev, 1); duleb(abbrev, 0x11); duleb(abbrev, 0);   /* DW_TAG_compile_unit, no children */
    duleb(abbrev, 0x03); duleb(abbrev, 0x08);   /* DW_AT_name string */
    duleb(abbrev, 0x1b); duleb(abbrev, 0x08);   /* DW_AT_comp_dir string */
    duleb(abbrev, 0x25); duleb(abbrev, 0x08);   /* DW_AT_producer string */
    duleb(abbrev, 0x11); duleb(abbrev, 0x01);   /* DW_AT_low_pc addr */
    duleb(abbrev, 0x12); duleb(abbrev, 0x01);   /* DW_AT_high_pc addr */
    duleb(abbrev, 0x10); duleb(abbrev, 0x17);   /* DW_AT_stmt_list sec_offset */
    duleb(abbrev, 0); duleb(abbrev, 0);
    duleb(abbrev, 0);                           /* 结束 */
    /* ---- .debug_info ---- */
    size_t iu = info->len;
    dput32(info, 0);                       /* unit_length 占位 */
    dput16(info, 4);                       /* version */
    dput32(info, 0);                       /* abbrev offset 0 */
    dput8(info, 8);                        /* address_size */
    duleb(info, 1);                        /* DIE: CU */
    const char *nm = (c->dbg_nfiles > 0 && c->dbg_files[0]) ? c->dbg_files[0] : "<unit>";
    abytes(info, nm, strlen(nm) + 1);
    abytes(info, "", 1);                   /* comp_dir */
    abytes(info, "mortisec", 9);           /* producer */
    if (reloc) {
        struct dbgrel *r = (struct dbgrel *)calloc(1, sizeof *r);
        if (r) { r->debug_sec = 1; r->off = info->len; r->addend = 0; r->next = *rels; *rels = r; }
        dput64(info, 0);
        r = (struct dbgrel *)calloc(1, sizeof *r);
        if (r) { r->debug_sec = 1; r->off = info->len; r->addend = (int64_t)c->sec[S_TEXT].len; r->next = *rels; *rels = r; }
        dput64(info, 0);
    } else {
        dput64(info, text_base);
        dput64(info, text_base + c->sec[S_TEXT].len);
    }
    dput32(info, 0);                       /* stmt_list = 0（.debug_line 只有一个单元） */
    w32at(info, iu, (unsigned)(info->len - iu - 4));
    free(ev);
}

/* ---------- ELF64 输出 ---------- */
int mc_elf_assemble(const char *asm_src, size_t srclen,
                    char **out, size_t *outlen,
                    char *errbuf, size_t errlen)
{
    if (!errbuf || !errlen) return -1;
    errbuf[0] = 0;
    char *src = (char *)malloc(srclen + 1);
    if (!src) { snprintf(errbuf, errlen, "out of memory"); return -1; }
    memcpy(src, asm_src, srclen); src[srclen] = 0;

    src = replace_hlt(src, srclen);
    srclen = strlen(src);

    struct asctx *c = (struct asctx *)calloc(1, sizeof *c);
    sec_init(c);
    struct asm_err e = {{0}};
    if (run_passes(c, src, &e) != 0) {
        if (errbuf) snprintf(errbuf, errlen, "%s", e.buf);
        free(src); free(c); return -1;
    }
    free(src);

    /* 调试信息（-g 且汇编里出现过 .loc）：.debug_line + 最小 .debug_info/.debug_abbrev，追加在
     * shstrtab 之后（非 alloc 节） */
    struct abuf dbg_line = {0}, dbg_info = {0}, dbg_abbrev = {0};
    int nd = 0;
    if (c->dlines) { build_debug_dwarf(c, &dbg_line, &dbg_info, &dbg_abbrev, c->base[S_TEXT], 0, NULL); nd = (dbg_line.len ? 3 : 0); }

    /* ---- 文件布局 ----
       文件偏移 = 虚拟地址 - 0x400000（保持 p_vaddr 与 p_offset 页面对齐一致） */
    uint64_t delta = 0x400000;
    int content_sec[AS_MAX_SECTIONS];
    int sec_shndx[AS_MAX_SECTIONS];
    int ncontent = 0;
    memset(sec_shndx, 0, sizeof sec_shndx);
    for (int i = 0; i < c->nsec; i++) {
        if (i == S_META) continue;   /* 元数据段只在 --obj/--shared 发射 */
        content_sec[ncontent] = i;
        sec_shndx[i] = 1 + ncontent;
        ncontent++;
    }

    /* shstrtab 内容：内容节 + symtab/strtab/shstrtab + 调试节 */
    struct abuf strtab = {0}, shstr = {0}, symtab = {0};
    size_t sh_name_content[AS_MAX_SECTIONS];
    abytes(&shstr, "", 1);
    for (int k = 0; k < ncontent; k++) {
        int i = content_sec[k];
        sh_name_content[k] = shstr.len;
        abytes(&shstr, c->sinfo[i].name, strlen(c->sinfo[i].name) + 1);
    }
    size_t sh_name_symtab = shstr.len; abytes(&shstr, ".symtab", 8);
    size_t sh_name_strtab = shstr.len; abytes(&shstr, ".strtab", 8);
    size_t sh_name_shstr = shstr.len; abytes(&shstr, ".shstrtab", 10);
    static const char *dbg_names[3] = {".debug_line", ".debug_info", ".debug_abbrev"};
    size_t sh_name_dbg[3] = {0};
    for (int i = 0; i < nd; i++) {
        sh_name_dbg[i] = shstr.len;
        abytes(&shstr, dbg_names[i], strlen(dbg_names[i]) + 1);
    }

    /* 符号表：收集 defined 或 global 符号；ELF 约定局部符号在前、全局在后
     * 符号类型按所在节的可执行标志区分（.text 与自定义可执行节 = FUNC，数据节 = OBJECT） */
    abytes(&strtab, "", 1);
    unsigned char nul[24] = {0}; abytes(&symtab, nul, 24);   /* null 符号 */
    int nlocal_syms = 0;
    for (struct asym *s = c->syms; s; s = s->next)
        if ((s->defined || s->global) && !s->global) nlocal_syms++;
    for (int pass = 0; pass < 2; pass++) {
        for (struct asym *s = c->syms; s; s = s->next) {
            if (!(s->defined || s->global)) continue;
            if ((s->global ? 1 : 0) != pass) continue;
            unsigned char ent[24] = {0};
            wr32_le(ent, (uint32_t)strtab.len);
            abytes(&strtab, s->name, strlen(s->name) + 1);
            int ssec = s->sec;
            unsigned char type = s->defined ? 0x01 : 0x00;
            if (s->defined && ssec >= 0 && ssec < c->nsec &&
                (c->sinfo[ssec].flags & 0x4)) type = 0x02;
            ent[4] = (unsigned char)((s->weak ? 0x20 : (s->global ? 0x10 : 0x00)) | type);   /* bind | type */
            ent[5] = 0;                        /* other */
            if (s->defined && ssec >= 0 && ssec < c->nsec)
                wr16_le(ent + 6, (uint16_t)sec_shndx[ssec]);
            wr64_le(ent + 8, s->defined ? s->addr : 0);
            wr64_le(ent + 16, 0);
            abytes(&symtab, ent, 24);
        }
    }
    int first_global_sym = 1 + nlocal_syms;   /* null 符号占 0 号 */

    size_t symtab_off = 0;
    for (int k = 0; k < ncontent; k++) {
        int i = content_sec[k];
        if (c->sinfo[i].nobits) continue;
        uint64_t endv = c->base[i] - delta + c->sec[i].len;
        if (endv > symtab_off) symtab_off = endv;
    }
    if (symtab_off < 0x1000) symtab_off = 0x1000;

    size_t strtab_off_r = symtab_off + symtab.len;
    size_t shstr_off = strtab_off_r + strtab.len;
    size_t dbg_off = shstr_off + shstr.len;
    size_t dbg_line_off = dbg_off;
    size_t dbg_info_off = dbg_line_off + dbg_line.len;
    size_t dbg_abbrev_off = dbg_info_off + dbg_info.len;
    size_t shoff = dbg_abbrev_off + dbg_abbrev.len;
    int symtab_idx = 1 + ncontent;
    int strtab_idx = symtab_idx + 1;
    int shstr_idx = symtab_idx + 2;
    int dbg_idx = shstr_idx + 1;
    int nsec_total = dbg_idx + nd;
    size_t file_len = shoff + (size_t)nsec_total * 64;
    unsigned char *elf = (unsigned char *)calloc(1, file_len);
    if (!elf) return -1;

    /* ELF header */
    unsigned char *h = elf;
    h[0]=0x7f; h[1]='E'; h[2]='L'; h[3]='F';
    h[4]=2; h[5]=1; h[6]=1;       /* 64-bit, little-endian, version1 */
    h[7]=0;                        /* System V */
    wr16_le(h+16, 2);             /* ET_EXEC */
    wr16_le(h+18, 62);            /* EM_X86_64 */
    wr32_le(h+20, 1);             /* version */
    /* e_entry = _start address */
    { struct asym *st = find_sym(c, "_start"); wr64_le(h+24, st ? st->addr : c->base[S_TEXT]); }
    wr64_le(h+32, 64);            /* e_phoff */
    wr64_le(h+40, shoff);         /* e_shoff */
    wr32_le(h+48, 0);             /* e_flags */
    wr16_le(h+52, 64);            /* e_ehsize */
    wr16_le(h+54, 56);            /* e_phentsize */
    wr16_le(h+56, 2);             /* e_phnum */
    wr16_le(h+58, 64);            /* e_shentsize */
    wr16_le(h+60, (uint16_t)nsec_total);   /* e_shnum */
    wr16_le(h+62, (uint16_t)shstr_idx);    /* e_shstrndx */

    /* Program headers：RX 组（.text + 自定义可执行节）与 RW 组（其余 alloc 节 + .bss） */
    unsigned char *ph = elf + 64;
    uint64_t rx_end = c->base[S_TEXT] + c->sec[S_TEXT].len;
    for (int i = S_COUNT; i < c->nsec; i++) {
        if (!(c->sinfo[i].flags & 0x4)) continue;
        uint64_t endv = c->base[i] + c->sec[i].len;
        if (endv > rx_end) rx_end = endv;
    }
    uint64_t rw_start = c->base[S_RODATA];
    uint64_t rw_file_end = rw_start, rw_mem_end = rw_start;
    for (int k = 0; k < ncontent; k++) {
        int i = content_sec[k];
        if (i == S_TEXT) continue;
        if (i >= S_COUNT && (c->sinfo[i].flags & 0x4)) continue;
        uint64_t endv = c->base[i] + c->sec[i].len;
        if (endv > rw_mem_end) rw_mem_end = endv;
        if (!c->sinfo[i].nobits && endv > rw_file_end) rw_file_end = endv;
    }
    /* PH[0]: text RX */
    wr32_le(ph+0, 1);                               /* PT_LOAD */
    wr32_le(ph+4, 5);                               /* flags R+X */
    wr64_le(ph+8, 0x1000); wr64_le(ph+16, 0x401000);/* p_offset, p_vaddr */
    wr64_le(ph+24, 0x401000);                        /* p_paddr */
    wr64_le(ph+32, rx_end - 0x401000); wr64_le(ph+40, rx_end - 0x401000);
    wr64_le(ph+48, 0x1000);                          /* align */
    /* PH[1]: rodata+data+自定义数据节+bss RW
     * 段大小用结束地址减段起始地址（各段基址按对齐计算，存在对齐间隙） */
    unsigned char *ph1 = ph + 56;
    wr32_le(ph1+0, 1); wr32_le(ph1+4, 6);
    wr64_le(ph1+8, rw_start - delta); wr64_le(ph1+16, rw_start);
    wr64_le(ph1+24, rw_start);
    wr64_le(ph1+32, rw_file_end - rw_start);
    wr64_le(ph1+40, rw_mem_end - rw_start);
    wr64_le(ph1+48, 0x1000);

    /* 写入各节文件字节（NOBITS 不占文件字节） */
    for (int k = 0; k < ncontent; k++) {
        int i = content_sec[k];
        if (c->sinfo[i].nobits || c->sec[i].len == 0) continue;
        memcpy(elf + (c->base[i] - delta), c->sec[i].d, c->sec[i].len);
    }

    /* symtab / strtab / shstrtab / debug */
    memcpy(elf + symtab_off, symtab.d, symtab.len);
    memcpy(elf + strtab_off_r, strtab.d, strtab.len);
    memcpy(elf + shstr_off, shstr.d, shstr.len);
    if (dbg_line.len) memcpy(elf + dbg_line_off, dbg_line.d, dbg_line.len);
    if (dbg_info.len) memcpy(elf + dbg_info_off, dbg_info.d, dbg_info.len);
    if (dbg_abbrev.len) memcpy(elf + dbg_abbrev_off, dbg_abbrev.d, dbg_abbrev.len);

    /* 节头表 */
    struct exec_shd { const char *name; int type; int flags; uint64_t addr; size_t off, sz, al; };
    struct exec_shd shd[AS_MAX_SECTIONS + 8];
    size_t shn[AS_MAX_SECTIONS + 8];
    int nsh = 0;
    for (int k = 0; k < ncontent; k++) {
        int i = content_sec[k];
        shd[nsh].name = c->sinfo[i].name;
        shd[nsh].type = c->sinfo[i].nobits ? 8 : 1;
        shd[nsh].flags = c->sinfo[i].flags;
        shd[nsh].addr = c->base[i];
        shd[nsh].off = c->base[i] - delta;
        shd[nsh].sz = c->sec[i].len;
        shd[nsh].al = c->sinfo[i].align;
        shn[nsh] = sh_name_content[k];
        nsh++;
    }
    shd[nsh].name = ".symtab"; shd[nsh].type = 2; shd[nsh].flags = 0; shd[nsh].addr = 0;
    shd[nsh].off = symtab_off; shd[nsh].sz = symtab.len; shd[nsh].al = 8; shn[nsh] = sh_name_symtab; nsh++;
    shd[nsh].name = ".strtab"; shd[nsh].type = 3; shd[nsh].flags = 0; shd[nsh].addr = 0;
    shd[nsh].off = strtab_off_r; shd[nsh].sz = strtab.len; shd[nsh].al = 1; shn[nsh] = sh_name_strtab; nsh++;
    shd[nsh].name = ".shstrtab"; shd[nsh].type = 3; shd[nsh].flags = 0; shd[nsh].addr = 0;
    shd[nsh].off = shstr_off; shd[nsh].sz = shstr.len; shd[nsh].al = 1; shn[nsh] = sh_name_shstr; nsh++;
    {
        size_t dbg_off_t[3] = {dbg_line_off, dbg_info_off, dbg_abbrev_off};
        size_t dbg_len_t[3] = {dbg_line.len, dbg_info.len, dbg_abbrev.len};
        for (int i = 0; i < nd; i++) {
            shd[nsh].name = dbg_names[i]; shd[nsh].type = 1; shd[nsh].flags = 0; shd[nsh].addr = 0;
            shd[nsh].off = dbg_off_t[i]; shd[nsh].sz = dbg_len_t[i]; shd[nsh].al = 1;
            shn[nsh] = sh_name_dbg[i];
            nsh++;
        }
    }
    unsigned char *sh = elf + shoff;
    memset(sh, 0, 64);   /* sh[0]: null */
    for (int i = 0; i < nsh; i++) {
        unsigned char *shx = sh + (i + 1) * 64;
        wr32_le(shx+0, (uint32_t)shn[i]);
        wr32_le(shx+4, (uint32_t)shd[i].type);
        wr64_le(shx+8, shd[i].flags);
        wr64_le(shx+16, shd[i].addr);
        wr64_le(shx+24, shd[i].off);
        wr64_le(shx+32, shd[i].sz);
        wr64_le(shx+48, shd[i].al);
        wr64_le(shx+56, (uint64_t)(shd[i].type == 2 ? 24 : 0));   /* symtab entsize=24 */
    }
    {   /* symtab 的 sh_link / sh_info */
        unsigned char *shx = sh + (size_t)(1 + ncontent) * 64;
        wr32_le(shx+40, (uint32_t)strtab_idx);       /* link = .strtab */
        wr32_le(shx+44, (uint32_t)first_global_sym); /* info = 第一个全局符号下标 */
    }

    if (out) *out = (char *)elf; else free(elf);
    if (outlen) *outlen = file_len;

    free(dbg_line.d); free(dbg_info.d); free(dbg_abbrev.d);
    free(c->sec[S_TEXT].d); free(c->sec[S_RODATA].d); free(c->sec[S_DATA].d); free(c->sec[S_BSS].d);
    for (struct asym *s = c->syms; s; s = s->next) free(s->name);
    /* 释放符号链表 */
    { struct asym *s = c->syms; while (s) { struct asym *nx = s->next; free(s); s = nx; } }
    free(c);
    return 0;
}

/* 后端发射 `    hlt`（裸机 halt）；为在当前宿主系统直接运行测试，把 hlt 替换为退出系统调用
 * （与 Makefile 回归把 hlt→exit 一致）；目标文件模式同样替换：链接出的可执行文件也要能在宿主上跑 */
static char *replace_hlt(char *src, size_t srclen)
{
    const char *pat = "    hlt\n";
    /* host：Linux 宿主 exit(60)；tenon：SYS_EXIT(28)，后面跟 hlt 在 ring3 下 #GP */
    const char *rep = g_elf_target == 1
        ? "    mov edi, eax\n    mov eax, 28\n    syscall\n"
        : "    mov edi, eax\n    mov eax, 60\n    syscall\n";
    size_t pl = strlen(pat), rl = strlen(rep);
    /* 统计需替换处（# 标记区间内的 #asm 原文不替换：源文本的 hlt 保持原编码） */
    int in_asm = 0; size_t cnt = 0;
    for (size_t p = 0; p < srclen;) {
        size_t e = p; while (e < srclen && src[e] != '\n') e++;
        size_t ll = e - p;
        if (ll >= 19 && strncmp(src + p, "# MORTISE_ASM_BEGIN", 19) == 0) in_asm = 1;
        else if (ll >= 17 && strncmp(src + p, "# MORTISE_ASM_END", 17) == 0) in_asm = 0;
        else if (!in_asm && ll == 7 && e < srclen && strncmp(src + p, pat, 8) == 0) cnt++;
        p = e + (e < srclen ? 1 : 0);
    }
    if (!cnt) return src;
    size_t cap = srclen + 1 + cnt * (rl > pl ? rl - pl : 0) + 1;
    char *tmp = (char *)malloc(cap);
    size_t o = 0;
    in_asm = 0;
    for (size_t p = 0; p < srclen;) {
        size_t e = p; while (e < srclen && src[e] != '\n') e++;
        size_t ll = e - p;
        if (ll >= 19 && strncmp(src + p, "# MORTISE_ASM_BEGIN", 19) == 0) in_asm = 1;
        else if (ll >= 17 && strncmp(src + p, "# MORTISE_ASM_END", 17) == 0) in_asm = 0;
        else if (!in_asm && ll == 7 && e < srclen && strncmp(src + p, pat, 8) == 0) {
            memcpy(tmp + o, rep, rl); o += rl; p = e + 1; continue;
        }
        size_t n = e - p + (e < srclen ? 1 : 0);
        memcpy(tmp + o, src + p, n); o += n;
        p = e + (e < srclen ? 1 : 0);
    }
    free(src);
    tmp[o] = 0;
    return tmp;
}


/* ---------- PE32+ 输出（--target windows，docs/14 P2/P3）----------
 * 输入与 ELF 路径相同：codegen 发射的 Intel 语法汇编文本；固定 5 个节：
 *   .text(RX) .rdata(R) .data(RW) .bss(RW，仅 VirtualSize) .idata(RW，导入表)
 * 镜像基址 0x140000000；DllCharacteristics 只置 NX_COMPAT，不置 DYNAMIC_BASE ——
 * 固定基址即无重定位，故不产 .reloc
 * 导入表只含 KERNEL32（单个 DLL）：入口/退出、控制台输出、堆、时钟、进程标识、
 * 命令行与环境块；每项与 codegen 里的 `__imp_<名>` 引用一一对应 */
#define PE_IMAGE_BASE     0x140000000ull
#define PE_SECTION_ALIGN  0x1000u
#define PE_FILE_ALIGN     0x200u
#define PE_HEADERS_SIZE   0x400u

#define PE_IMPORT_COUNT 12
static const char *const pe_import_names[PE_IMPORT_COUNT] = {
    "ExitProcess",                    /* 进程退出 */
    "GetStdHandle",                   /* 控制台句柄 */
    "WriteFile",                      /* stdout/stderr 输出 */
    "VirtualAlloc",                   /* 堆块（MEM_COMMIT|MEM_RESERVE） */
    "GetSystemTimePreciseAsFileTime", /* 墙钟（100ns，1601 起） */
    "QueryPerformanceCounter",        /* 单调钟计数 */
    "QueryPerformanceFrequency",      /* 单调钟频率 */
    "Sleep",                          /* 毫秒睡眠 */
    "GetCurrentProcessId",            /* sys::getpid */
    "GetCommandLineW",                /* 命令行（UTF-16） */
    "GetEnvironmentStringsW",         /* 环境块（UTF-16，双 NUL 结尾） */
    "FreeEnvironmentStringsW"         /* 释放环境块 */
};
static const char *const pe_import_syms[PE_IMPORT_COUNT] = {
    "__imp_ExitProcess", "__imp_GetStdHandle", "__imp_WriteFile", "__imp_VirtualAlloc",
    "__imp_GetSystemTimePreciseAsFileTime", "__imp_QueryPerformanceCounter",
    "__imp_QueryPerformanceFrequency", "__imp_Sleep", "__imp_GetCurrentProcessId",
    "__imp_GetCommandLineW", "__imp_GetEnvironmentStringsW", "__imp_FreeEnvironmentStringsW"
};

static uint32_t pe_align(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

int mc_pe_assemble(const char *asm_src, size_t srclen,
                   char **out, size_t *outlen,
                   char *errbuf, size_t errlen)
{
    if (!errbuf || !errlen) return -1;
    errbuf[0] = 0;
    char *src = (char *)malloc(srclen + 1);
    if (!src) { snprintf(errbuf, errlen, "out of memory"); return -1; }
    memcpy(src, asm_src, srclen); src[srclen] = 0;

    struct asctx *c = (struct asctx *)calloc(1, sizeof *c);
    sec_init(c);
    struct asm_err e = {{0}};
    /* Windows 目标不替换 hlt：入口与运行时退出序列直接发 ExitProcess */
    if (run_pass(c, src, 0, &e) != 0) {
        snprintf(errbuf, errlen, "%s", e.buf);
        free(src); free(c); return -1;
    }
    if (c->nsec > S_COUNT) {
        snprintf(errbuf, errlen, "PE output does not support custom section '%s' "
                                 "(use --obj or --emit on a non-Windows target)",
                 c->sinfo[S_COUNT].name);
        free(src); free(c); return -1;
    }

    /* ---- .idata 布局 ---- */
    uint32_t ilt_off = 40;                                   /* 两个 20 字节导入描述符 */
    uint32_t iat_off = ilt_off + (PE_IMPORT_COUNT + 1) * 8;
    uint32_t hn_off = iat_off + (PE_IMPORT_COUNT + 1) * 8;
    uint32_t hn[PE_IMPORT_COUNT];
    uint32_t cur = hn_off;
    for (int i = 0; i < PE_IMPORT_COUNT; i++) {
        hn[i] = cur;
        cur += 2 + (uint32_t)strlen(pe_import_names[i]) + 1;  /* Hint(2) + 名字 + NUL */
        if (cur & 1) cur++;                                  /* 名字按偶地址对齐 */
    }
    uint32_t dll_off = cur;
    cur += (uint32_t)strlen("KERNEL32.dll") + 1;
    if (cur & 1) cur++;
    uint32_t idata_size = cur;

    uint32_t text_size = (uint32_t)c->count[S_TEXT].len;
    uint32_t rdata_size = (uint32_t)c->count[S_RODATA].len;
    uint32_t data_size = (uint32_t)c->count[S_DATA].len;
    uint32_t bss_size = (uint32_t)c->count[S_BSS].len;

    /* ---- 节清单：VirtualSize 为 0 的节不产（Windows 加载器拒绝空节，
     * 实测「非有效的 Win32 应用程序」）；.idata 恒有内容，总在末尾 ---- */
    struct pe_sec {
        const char *name;
        int kind;            /* S_TEXT..S_BSS；-1 = .idata */
        uint32_t vsize, chars;
        uint32_t rva, raw_size, raw_off;
    } secs[5];
    int nsec = 0;
    if (text_size)  secs[nsec++] = (struct pe_sec){".text",  S_TEXT,   text_size,  0x60000020u, 0, 0, 0};
    if (rdata_size) secs[nsec++] = (struct pe_sec){".rdata", S_RODATA, rdata_size, 0x40000040u, 0, 0, 0};
    if (data_size)  secs[nsec++] = (struct pe_sec){".data",  S_DATA,   data_size,  0xC0000040u, 0, 0, 0};
    if (bss_size)   secs[nsec++] = (struct pe_sec){".bss",   S_BSS,    bss_size,   0xC0000080u, 0, 0, 0};
    secs[nsec++] = (struct pe_sec){".idata", -1, idata_size, 0xC0000040u, 0, 0, 0};

    /* ---- 节 RVA 与文件偏移（bss 只有 VirtualSize）---- */
    uint32_t rva = PE_SECTION_ALIGN, off = PE_HEADERS_SIZE;
    for (int i = 0; i < nsec; i++) {
        secs[i].rva = rva;
        if (secs[i].kind == S_BSS) {
            secs[i].raw_size = 0;
            secs[i].raw_off = 0;
        } else {
            secs[i].raw_size = pe_align(secs[i].vsize, PE_FILE_ALIGN);
            secs[i].raw_off = off;
            off += secs[i].raw_size;
        }
        rva = pe_align(rva + secs[i].vsize, PE_SECTION_ALIGN);
    }
    uint32_t image_size = rva;
    uint32_t file_len = off;
    uint32_t idata_rva = secs[nsec - 1].rva;
    uint32_t idata_off = secs[nsec - 1].raw_off;
    uint32_t code_raw = 0, init_raw = 0, base_code = PE_SECTION_ALIGN;
    for (int i = 0; i < nsec; i++) {
        if (secs[i].kind == S_TEXT) { code_raw = secs[i].raw_size; base_code = secs[i].rva; }
        else if (secs[i].kind != S_BSS) init_raw += secs[i].raw_size;
    }

    /* ---- 段基址与符号地址 ---- */
    c->base[S_TEXT] = c->base[S_RODATA] = c->base[S_DATA] = c->base[S_BSS] = c->base[S_META] = 0;
    for (int i = 0; i < nsec; i++)
        if (secs[i].kind >= 0) c->base[secs[i].kind] = PE_IMAGE_BASE + secs[i].rva;
    for (struct asym *s = c->syms; s; s = s->next)
        if (s->defined) s->addr = c->base[s->sec] + s->addr;
    /* IAT 槽位：码生里的 call qword ptr [rip + __imp_*] 解析到 IAT 表项地址 */
    for (int i = 0; i < PE_IMPORT_COUNT; i++)
        def_sym(c, pe_import_syms[i], PE_IMAGE_BASE + idata_rva + iat_off + (uint64_t)i * 8, -1);

    if (run_pass(c, src, 1, &e) != 0) {
        snprintf(errbuf, errlen, "%s", e.buf);
        free(src);
        free(c->sec[S_TEXT].d); free(c->sec[S_RODATA].d); free(c->sec[S_DATA].d);
        free(c->sec[S_BSS].d); free(c->sec[S_META].d);
        { struct asym *s = c->syms; while (s) { struct asym *nx = s->next; free(s->name); free(s); s = nx; } }
        free(c); return -1;
    }
    free(src);

    struct asym *start = find_sym(c, "_start");
    if (!start || !start->defined) {
        snprintf(errbuf, errlen, "undefined symbol '_start'");
        free(c->sec[S_TEXT].d); free(c->sec[S_RODATA].d); free(c->sec[S_DATA].d);
        free(c->sec[S_BSS].d); free(c->sec[S_META].d);
        { struct asym *s = c->syms; while (s) { struct asym *nx = s->next; free(s->name); free(s); s = nx; } }
        free(c); return -1;
    }
    uint32_t entry_rva = (uint32_t)(start->addr - PE_IMAGE_BASE);

    unsigned char *pe = (unsigned char *)calloc(1, file_len);
    if (!pe) {
        free(c->sec[S_TEXT].d); free(c->sec[S_RODATA].d); free(c->sec[S_DATA].d);
        free(c->sec[S_BSS].d); free(c->sec[S_META].d);
        { struct asym *s = c->syms; while (s) { struct asym *nx = s->next; free(s->name); free(s); s = nx; } }
        free(c); snprintf(errbuf, errlen, "out of memory"); return -1;
    }

    /* ---- DOS 头（无 stub）与 NT 头 ---- */
    pe[0] = 'M'; pe[1] = 'Z';
    wr32_le(pe + 0x3C, 0x40);                       /* e_lfanew */
    pe[0x40] = 'P'; pe[0x41] = 'E'; pe[0x42] = 0; pe[0x43] = 0;   /* PE signature */
    unsigned char *coff = pe + 0x40 + 4;
    wr16_le(coff + 0, 0x8664);                      /* IMAGE_FILE_MACHINE_AMD64 */
    wr16_le(coff + 2, (uint16_t)nsec);              /* 非空节数（.idata 恒在） */
    wr32_le(coff + 4, 0);                           /* TimeDateStamp */
    wr32_le(coff + 8, 0);                           /* PointerToSymbolTable */
    wr32_le(coff + 12, 0);                          /* NumberOfSymbols */
    wr16_le(coff + 16, 0xF0);                       /* PE32+ 可选头 240 字节 */
    wr16_le(coff + 18, 0x0022);                     /* EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE */

    unsigned char *opt = coff + 20;
    wr16_le(opt + 0, 0x20B);                        /* PE32+ */
    opt[2] = 1;                                     /* MajorLinkerVersion */
    opt[3] = 0;                                     /* MinorLinkerVersion */
    wr32_le(opt + 4, code_raw);                     /* SizeOfCode */
    wr32_le(opt + 8, init_raw);                     /* SizeOfInitializedData */
    wr32_le(opt + 12, bss_size);                    /* SizeOfUninitializedData */
    wr32_le(opt + 16, entry_rva);                   /* AddressOfEntryPoint（RVA） */
    wr32_le(opt + 20, base_code);                   /* BaseOfCode */
    wr64_le(opt + 24, PE_IMAGE_BASE);               /* ImageBase */
    wr32_le(opt + 32, PE_SECTION_ALIGN);
    wr32_le(opt + 36, PE_FILE_ALIGN);
    wr16_le(opt + 40, 6); wr16_le(opt + 42, 0);     /* Major/MinorOperatingSystemVersion */
    wr16_le(opt + 44, 0); wr16_le(opt + 46, 0);     /* Major/MinorImageVersion */
    wr16_le(opt + 48, 6); wr16_le(opt + 50, 0);     /* Major/MinorSubsystemVersion */
    wr32_le(opt + 52, 0);                           /* Win32VersionValue */
    wr32_le(opt + 56, image_size);                  /* SizeOfImage */
    wr32_le(opt + 60, PE_HEADERS_SIZE);             /* SizeOfHeaders */
    wr32_le(opt + 64, 0);                           /* CheckSum */
    wr16_le(opt + 68, 3);                           /* IMAGE_SUBSYSTEM_WINDOWS_CUI */
    wr16_le(opt + 70, 0x0100);                      /* NX_COMPAT；无 DYNAMIC_BASE */
    wr64_le(opt + 72, 0x100000);                    /* SizeOfStackReserve */
    wr64_le(opt + 80, 0x1000);                      /* SizeOfStackCommit */
    wr64_le(opt + 88, 0x100000);                    /* SizeOfHeapReserve */
    wr64_le(opt + 96, 0x1000);                      /* SizeOfHeapCommit */
    wr32_le(opt + 104, 0);                          /* LoaderFlags */
    wr32_le(opt + 108, 16);                         /* NumberOfRvaAndSizes */
    wr32_le(opt + 112 + 1 * 8, idata_rva);          /* 导入表 */
    wr32_le(opt + 112 + 1 * 8 + 4, 40);
    wr32_le(opt + 112 + 12 * 8, idata_rva + iat_off);      /* IAT */
    wr32_le(opt + 112 + 12 * 8 + 4, (PE_IMPORT_COUNT + 1) * 8);

    /* ---- 节表 ---- */
    unsigned char *sh = opt + 0xF0;
    for (int i = 0; i < nsec; i++) {
        unsigned char *p = sh + i * 40;
        size_t nl = strlen(secs[i].name);
        if (nl > 8) nl = 8;
        memcpy(p, secs[i].name, nl);
        wr32_le(p + 8, secs[i].vsize);
        wr32_le(p + 12, secs[i].rva);
        wr32_le(p + 16, secs[i].raw_size);
        wr32_le(p + 20, secs[i].raw_off);
        wr32_le(p + 36, secs[i].chars);
    }

    /* ---- 节内容 ---- */
    for (int i = 0; i < nsec; i++)
        if (secs[i].kind >= 0 && secs[i].raw_size)
            memcpy(pe + secs[i].raw_off, c->sec[secs[i].kind].d, secs[i].vsize);

    /* ---- 导入表 ---- */
    {
        unsigned char *id = pe + idata_off;
        /* 导入描述符 0：OriginalFirstThunk / TimeDateStamp / ForwarderChain / Name / FirstThunk */
        wr32_le(id + 0, idata_rva + ilt_off);
        wr32_le(id + 4, 0);
        wr32_le(id + 8, 0);
        wr32_le(id + 12, idata_rva + dll_off);
        wr32_le(id + 16, idata_rva + iat_off);
        /* 描述符 1 全 0（calloc 已保证） */
        for (int i = 0; i < PE_IMPORT_COUNT; i++) {
            uint64_t hint_rva = idata_rva + hn[i];
            wr64_le(id + ilt_off + i * 8, hint_rva);
            wr64_le(id + iat_off + i * 8, hint_rva);
            unsigned char *h = id + hn[i];
            wr16_le(h + 0, 0);                       /* Hint */
            memcpy(h + 2, pe_import_names[i], strlen(pe_import_names[i]) + 1);
        }
        memcpy(id + dll_off, "KERNEL32.dll", strlen("KERNEL32.dll") + 1);
    }

    free(c->sec[S_TEXT].d); free(c->sec[S_RODATA].d); free(c->sec[S_DATA].d);
    free(c->sec[S_BSS].d); free(c->sec[S_META].d);
    { struct asym *s = c->syms; while (s) { struct asym *nx = s->next; free(s->name); free(s); s = nx; } }
    free(c);

    if (out) *out = (char *)pe; else free(pe);
    if (outlen) *outlen = file_len;
    return 0;
}

/* ---------- ET_REL 目标文件（规范 15.4）----------
 * 供 `ld` 链接：.text/.rodata/.data/.bss + `.mortise` 元数据段 + .symtab/.strtab/.shstrtab
 * + .rela.<段> 重定位；库单元的运行时符号（__alloc/__free/...）是**未定义外部符号**，
 * 由应用单元（或 loader）提供 —— 于是链接后全局只有一个堆与清理链
 * 段内引用（控制流标签等本地符号）在汇编期解析，不产生重定位 */
/* 共享汇编器的实现：`dyn == 0` → ET_REL 目标文件（`--obj`）；`dyn == 1` → ET_DYN 共享对象（`--shared`，
 * 规范 15.4.3 的产物形态：`.text/.rodata/.data/.bss/.dynsym/.dynstr/.mortise` + `.rela.dyn`）
 * 两条路径共用绝大部分代码；**所有差异都用 `if (dyn)` 分支** */
static int assemble_obj(const char *asm_src, size_t srclen, int dyn,
                        char **out, size_t *outlen,
                        char *errbuf, size_t errlen)
{
    if (!errbuf || !errlen || !out || !outlen) return -1;
    errbuf[0] = 0;
    char *src = (char *)malloc(srclen + 1);
    if (!src) { snprintf(errbuf, errlen, "out of memory"); return -1; }
    memcpy(src, asm_src, srclen); src[srclen] = 0;
    src = replace_hlt(src, srclen);

    struct asctx *c = (struct asctx *)calloc(1, sizeof *c);
    c->obj = 1;
    sec_init(c);
    struct asm_err e = {{0}};
    if (run_passes(c, src, &e) != 0) { snprintf(errbuf, errlen, "%s", e.buf); free(src); return -1; }
    free(src);

    /* dyn：给**被加载的节**分配虚拟地址（ET_DYN 以 0 为基址、各 alloc 节按对齐连续排布）
     * 非 alloc 节（.dynsym/.dynstr/.rela.dyn/.shstrtab）不参与加载 → sh_addr = 0
     * 符号的 `st_value` 也要用这个基址（H7），故在构造符号表**之前**算出 */
    uint64_t sec_vaddr[AS_MAX_SECTIONS] = {0};
    if (dyn) {
        uint64_t va = 0;
        for (int i = 0; i < c->nsec; i++) {
            uint64_t al = c->sinfo[i].align < 1 ? 1 : c->sinfo[i].align;
            va = (va + al - 1) & ~(al - 1);
            sec_vaddr[i] = va;
            va += c->sec[i].len;      /* NOBITS 节也占内存 */
        }
    }

    /* ---- 调试信息（-g 且出现过 .loc）：ET_REL 用 R_X86_64_64 重定位，ET_DYN 用已分配 vaddr ---- */
    struct abuf dbg_line = {0}, dbg_info = {0}, dbg_abbrev = {0}, dbg_rel_line = {0}, dbg_rel_info = {0};
    struct dbgrel *drels = NULL;
    int nd_dbg = 0;
    if (c->dlines) {
        build_debug_dwarf(c, &dbg_line, &dbg_info, &dbg_abbrev,
                          dyn ? sec_vaddr[S_TEXT] : 0, dyn ? 0 : 1, &drels);
        nd_dbg = dbg_line.len ? 3 : 0;
        if (nd_dbg && !dyn) {
            for (struct dbgrel *r = drels; r; r = r->next) {
                unsigned char ent[24] = {0};
                wr64_le(ent, (uint64_t)r->off);
                wr64_le(ent + 8, (((uint64_t)(1 + S_TEXT)) << 32) | 1);   /* R_X86_64_64，目标 .text 节符号 */
                wr64_le(ent + 16, (uint64_t)r->addend);
                if (r->debug_sec == 0) abytes(&dbg_rel_line, ent, 24);
                else abytes(&dbg_rel_info, ent, 24);
            }
        }
    }
    int ndbg_extra = nd_dbg ? 3 + (dyn ? 0 : 2) : 0;

    /* ---- 符号表：null + 各段节符号（本地） + 全局/未定义符号 ---- */
    /* 需要进入符号表的全局名：已定义的 global，以及重定位引用到（或 .global 声明过）的名字 */
    struct { const char *name; int sec; uint64_t off; int defined; int global; int weak; } ents[4096];
    int nent = 0;
    /* 0 号是 null；1..S_COUNT 是节符号 */
    for (struct asym *y = c->syms; y; y = y->next) {
        if (nent >= 4000) break;
        if (!y->global) {
            /* **本地符号不进符号表**：`.L*` 与 __bsc_/__fc_/__heap_* 这类标签由重定位用
             * 「节符号 + 加数」引用（与 GNU as 的做法一致）；若把它们当全局导出，
             * 链接多个目标文件时会互相冲突（duplicate symbol） */
            if (y->defined) continue;
            /* 未定义的非全局符号不存在：`.globl` 建的是全局；引用未定义符号时第一遍只记
             * 重定位（`obj_reloc` 不建 asym），由下方「重定位引用但无 asym」循环补成外部符号 */
        }
        ents[nent].name = y->name; ents[nent].sec = y->sec;
        ents[nent].off = y->addr; ents[nent].defined = y->defined; ents[nent].global = y->global;
        ents[nent].weak = y->weak;
        nent++;
    }
    /* 重定位引用但连 asym 都没有的名字（理论不发生）→ 补成未定义外部符号
     * 同一符号常被多个重定位引用（`__cleanup_top` 等运行时符号），按名字去重
     * 不去重时 `.symtab`/`.dynsym` 里每条重定位一条重复项（nm/readelf 噪音，loader 也白解析） */
    for (struct areloc *r = c->relocs; r; r = r->next) {
        if (!r->sym) continue;
        int found = 0;
        for (struct asym *y = c->syms; y && !found; y = y->next) if (strcmp(y->name, r->sym) == 0) found = 1;
        for (int k = 0; k < nent && !found; k++)
            if (ents[k].name && strcmp(ents[k].name, r->sym) == 0) found = 1;
        if (!found && nent < 4000) {
            ents[nent].name = r->sym; ents[nent].sec = 0; ents[nent].off = 0;
            ents[nent].defined = 0; ents[nent].global = 1;
            ents[nent].weak = 0;
            nent++;
        }
    }

    struct abuf strtab = {0}, symtab = {0}, shstr = {0};
    abytes(&strtab, "", 1);
    unsigned char nul24[24] = {0};
    abytes(&symtab, nul24, 24);                       /* 0: null */
    for (int i = 0; i < c->nsec; i++) {               /* 1..nsec: 节符号（本地，STT_SECTION） */
        unsigned char ent[24] = {0};
        ent[4] = 0x03;                                /* STB_LOCAL | STT_SECTION */
        wr16_le(ent + 6, (uint16_t)(1 + i));
        /* ET_DYN 里 alloc 节已有虚拟地址：节符号的 `st_value` 是节基址，
         * 按 0 算会让 `.rela.dyn` 的「节符号 + 加数」目标算错（常量池/字符串全指到 0）
         * ET_REL 里节地址未知，保持 0（由链接器补） */
        if (dyn) wr64_le(ent + 8, sec_vaddr[i]);
        abytes(&symtab, ent, 24);
    }
    int first_global = (int)(symtab.len / 24);
    int symidx[4096];
    for (int i = 0; i < nent; i++) {
        unsigned char ent[24] = {0};
        symidx[i] = (int)(symtab.len / 24);
        if (ents[i].name) {
            wr32_le(ent, (uint32_t)strtab.len);
            abytes(&strtab, ents[i].name, strlen(ents[i].name) + 1);
        }
        ent[4] = ents[i].weak ? 0x20 : 0x10;          /* STB_WEAK / STB_GLOBAL | STT_NOTYPE */
        if (ents[i].defined) wr16_le(ent + 6, (uint16_t)(1 + ents[i].sec));
        /* dyn 的 `st_value` = 虚拟地址（节基址 + 段内偏移）；段内偏移会让 `.rela.dyn` 的目标指到段首 */
        wr64_le(ent + 8, ents[i].defined ? (dyn ? sec_vaddr[ents[i].sec] + ents[i].off : ents[i].off) : 0);
        abytes(&symtab, ent, 24);
    }

    /* ---- 重定位节：按引用所在段分组（.rela.<节名>） ---- */
    struct abuf rela[AS_MAX_SECTIONS];
    memset(rela, 0, sizeof rela);
    int nrela[AS_MAX_SECTIONS] = {0};
    for (struct areloc *r = c->relocs; r; r = r->next) {
        int si = -1;
        if (r->sym) {
            for (int i = 0; i < nent; i++)
                if (ents[i].name && strcmp(ents[i].name, r->sym) == 0) { si = symidx[i]; break; }
        } else {
            si = 1 + r->tsec;                         /* 节符号 */
        }
        if (si < 0) continue;
        unsigned char ent[24] = {0};
        wr64_le(ent, r->off);
        wr64_le(ent + 8, ((uint64_t)(uint32_t)si << 32) | (uint32_t)r->type);
        wr64_le(ent + 16, (uint64_t)r->addend);
        abytes(&rela[r->sec], ent, 24);
        nrela[r->sec]++;
    }

    /* ---- 文件布局 ---- */
    size_t off = 64;
    size_t sec_off[AS_MAX_SECTIONS] = {0};

    for (int i = 0; i < c->nsec; i++) {
        size_t a = c->sinfo[i].align < 1 ? 1 : (size_t)c->sinfo[i].align;
        off = (off + a - 1) & ~(a - 1);
        sec_off[i] = off;
        if (!c->sinfo[i].nobits) off += c->sec[i].len;   /* NOBITS：不占文件字节 */
    }
    /* dyn：给**被加载的节**分配虚拟地址（ET_DYN 以 0 为基址、各 alloc 节按对齐连续排布）
     * 非 alloc 节（.dynsym/.dynstr/.rela.dyn/.shstrtab）不参与加载 → sh_addr = 0 */
    struct abuf reladyn = {0};
    if (dyn) {
        /* 把所有重定位合成 `.rela.dyn`，r_offset 换成**虚拟偏移**（节基址 + 段内偏移）：
         * 这是 ELF 对 .rela.dyn 的约定（相对节内的偏移只适用于 .rela.<节>） */
        for (int i = 0; i < c->nsec; i++) {
            for (size_t k = 0; k + 24 <= rela[i].len; k += 24) {
                unsigned char ent[24];
                memcpy(ent, rela[i].d + k, 24);
                wr64_le(ent, rd64_le(ent) + sec_vaddr[i]);
                abytes(&reladyn, ent, 24);
            }
        }
    }

    size_t rela_off[AS_MAX_SECTIONS] = {0};
    if (dyn) {
        off = (off + 7) & ~7ull;
        rela_off[0] = off;                      /* [0] 借用来记 .rela.dyn 的文件偏移 */
        off += reladyn.len;
    } else {
        for (int i = 0; i < c->nsec; i++) {
            off = (off + 7) & ~7ull;
            rela_off[i] = off;
            off += rela[i].len;
        }
    }
    size_t dbg_line_off = 0, dbg_info_off = 0, dbg_abbrev_off = 0, dbg_rl_off = 0, dbg_ri_off = 0;
    if (nd_dbg) {
        off = (off + 7) & ~7ull;
        dbg_line_off = off; off += dbg_line.len;
        dbg_info_off = off; off += dbg_info.len;
        dbg_abbrev_off = off; off += dbg_abbrev.len;
        if (!dyn) {
            off = (off + 7) & ~7ull;
            dbg_rl_off = off; off += dbg_rel_line.len;
            dbg_ri_off = off; off += dbg_rel_info.len;
        }
    }
    off = (off + 7) & ~7ull;
    size_t symtab_off = off; off += symtab.len;
    size_t strtab_off = off; off += strtab.len;

    /* 节名表 + 节头表（节数动态：nsec + 非空 rela 数 + debug + symtab/strtab/shstrtab） */
    int rela_list[AS_MAX_SECTIONS], nrela_sec = 0;
    for (int i = 0; i < c->nsec; i++) if (rela[i].len) rela_list[nrela_sec++] = i;
    /* dyn：所有重定位合成**一个** `.rela.dyn`（SHT_RELA、sh_info=0、r_offset 用虚拟偏移） */
    int nrela_out = dyn ? (reladyn.len ? 1 : 0) : nrela_sec;
    int nsec = 1 + c->nsec + nrela_out + ndbg_extra + 3;
    int dbg_sec_idx = 1 + c->nsec + nrela_out;
    int symtab_idx = dbg_sec_idx + ndbg_extra, strtab_idx = symtab_idx + 1, shstr_idx = symtab_idx + 2;

    char shname[AS_MAX_SECTIONS][256];
    abytes(&shstr, "", 1);
    size_t sh_name_content[AS_MAX_SECTIONS] = {0};
    for (int i = 0; i < c->nsec; i++) {
        sh_name_content[i] = shstr.len;
        abytes(&shstr, c->sinfo[i].name, strlen(c->sinfo[i].name) + 1);
    }
    size_t sh_name_rela[AS_MAX_SECTIONS] = {0};
    if (dyn) {
        sh_name_rela[0] = shstr.len; abytes(&shstr, ".rela.dyn", 10);
    } else {
        for (int k = 0; k < nrela_sec; k++) {
            snprintf(shname[k], sizeof shname[k], ".rela%s", c->sinfo[rela_list[k]].name);
            sh_name_rela[k] = shstr.len;
            abytes(&shstr, shname[k], strlen(shname[k]) + 1);
        }
    }
    size_t sh_name_dbg[5] = {0};
    if (nd_dbg) {
        static const char *dbgn[5] = {".debug_line", ".debug_info", ".debug_abbrev",
                                      ".rela.debug_line", ".rela.debug_info"};
        for (int i = 0; i < ndbg_extra; i++) {
            sh_name_dbg[i] = shstr.len;
            abytes(&shstr, dbgn[i], strlen(dbgn[i]) + 1);
        }
    }
    size_t sh_name_symtab = shstr.len; abytes(&shstr, dyn ? ".dynsym" : ".symtab", 8);
    size_t sh_name_strtab = shstr.len; abytes(&shstr, dyn ? ".dynstr" : ".strtab", 8);
    size_t sh_name_shstr = shstr.len; abytes(&shstr, ".shstrtab", 10);

    /* 节头表本身占 shstrtab 的偏移记录，先算 shstrtab 偏移 */
    off = (off + 7) & ~7ull;
    size_t shstr_off = off; off += shstr.len;
    size_t shoff = (off + 7) & ~7ull;
    size_t file_len = shoff + (size_t)nsec * 64;

    unsigned char *elf = (unsigned char *)calloc(1, file_len ? file_len : 1);
    if (!elf) { snprintf(errbuf, errlen, "out of memory"); return -1; }

    /* ELF 头（ET_REL：无程序头、无入口） */
    unsigned char *h = elf;
    h[0]=0x7f; h[1]='E'; h[2]='L'; h[3]='F';
    h[4]=2; h[5]=1; h[6]=1; h[7]=0;
    wr16_le(h+16, dyn ? 3 : 1);    /* ET_DYN（共享对象）/ ET_REL（可链接目标文件） */
    wr16_le(h+18, 62);             /* EM_X86_64 */
    wr32_le(h+20, 1);
    wr64_le(h+24, 0);              /* e_entry = 0 */
    wr64_le(h+32, 0);              /* e_phoff */
    wr64_le(h+40, shoff);          /* e_shoff */
    wr32_le(h+48, 0);
    wr16_le(h+52, 64);
    wr16_le(h+54, 0);              /* e_phentsize */
    wr16_le(h+56, 0);              /* e_phnum */
    wr16_le(h+58, 64);             /* e_shentsize */
    wr16_le(h+60, (uint16_t)nsec);
    wr16_le(h+62, (uint16_t)shstr_idx);          /* e_shstrndx = .shstrtab 的节索引 */

    /* 段内容 */
    for (int i = 0; i < c->nsec; i++)
        if (!c->sinfo[i].nobits && c->sec[i].len) memcpy(elf + sec_off[i], c->sec[i].d, c->sec[i].len);
    if (dyn) {
        if (reladyn.len) memcpy(elf + rela_off[0], reladyn.d, reladyn.len);
    } else {
        for (int k = 0; k < nrela_sec; k++) {
            int i = rela_list[k];
            if (rela[i].len) memcpy(elf + rela_off[i], rela[i].d, rela[i].len);
        }
    }
    if (nd_dbg) {
        memcpy(elf + dbg_line_off, dbg_line.d, dbg_line.len);
        memcpy(elf + dbg_info_off, dbg_info.d, dbg_info.len);
        memcpy(elf + dbg_abbrev_off, dbg_abbrev.d, dbg_abbrev.len);
        if (!dyn) {
            if (dbg_rel_line.len) memcpy(elf + dbg_rl_off, dbg_rel_line.d, dbg_rel_line.len);
            if (dbg_rel_info.len) memcpy(elf + dbg_ri_off, dbg_rel_info.d, dbg_rel_info.len);
        }
    }
    memcpy(elf + symtab_off, symtab.d, symtab.len);
    memcpy(elf + strtab_off, strtab.d, strtab.len);
    memcpy(elf + shstr_off, shstr.d, shstr.len);

    /* 节头表 */
    unsigned char *sh = elf + shoff;
    memset(sh, 0, 64);                                  /* 0: null */
    for (int i = 0; i < c->nsec; i++) {
        unsigned char *x = sh + (size_t)(1 + i) * 64;
        wr32_le(x+0, (uint32_t)sh_name_content[i]);
        wr32_le(x+4, (uint32_t)(c->sinfo[i].nobits ? 8 : 1));   /* SHT_NOBITS / SHT_PROGBITS */
        wr64_le(x+8, (uint64_t)c->sinfo[i].flags);
        if (dyn) wr64_le(x+16, sec_vaddr[i]);   /* 被加载的节带虚拟地址 */
        wr64_le(x+24, sec_off[i]);
        wr64_le(x+32, c->sec[i].len);
        wr64_le(x+48, c->sinfo[i].align < 1 ? 1 : c->sinfo[i].align);
    }
    for (int k = 0; k < nrela_out; k++) {
        int i = dyn ? 0 : rela_list[k];
        unsigned char *x = sh + (size_t)(1 + c->nsec + k) * 64;
        wr32_le(x+0, (uint32_t)sh_name_rela[k]);
        wr32_le(x+4, 4);                                /* SHT_RELA */
        wr64_le(x+24, rela_off[i]);
        wr64_le(x+32, dyn ? reladyn.len : rela[i].len);
        wr32_le(x+40, (uint32_t)symtab_idx);            /* sh_link → dynsym / symtab */
        wr32_le(x+44, dyn ? 0 : (uint32_t)(1 + rela_list[k]));   /* sh_info：.rela.dyn 用 0，其余为目标节 */
        wr64_le(x+48, 8);
        wr64_le(x+56, 24);                              /* entsize */
    }
    if (nd_dbg) {
        size_t dbg_off_t[3] = {dbg_line_off, dbg_info_off, dbg_abbrev_off};
        size_t dbg_len_t[3] = {dbg_line.len, dbg_info.len, dbg_abbrev.len};
        struct abuf *dbg_rel_t[2] = {&dbg_rel_line, &dbg_rel_info};
        size_t dbg_rel_off_t[2] = {dbg_rl_off, dbg_ri_off};
        for (int i = 0; i < ndbg_extra; i++) {
            unsigned char *x = sh + (size_t)(dbg_sec_idx + i) * 64;
            wr32_le(x + 0, (uint32_t)sh_name_dbg[i]);
            if (i < 3) {
                wr32_le(x + 4, 1);                       /* SHT_PROGBITS */
                wr64_le(x + 24, dbg_off_t[i]);
                wr64_le(x + 32, dbg_len_t[i]);
                wr64_le(x + 48, 1);
            } else {
                int k = i - 3;
                wr32_le(x + 4, 4);                       /* SHT_RELA */
                wr64_le(x + 24, dbg_rel_off_t[k]);
                wr64_le(x + 32, dbg_rel_t[k]->len);
                wr32_le(x + 40, (uint32_t)symtab_idx);    /* sh_link → .symtab */
                wr32_le(x + 44, (uint32_t)(dbg_sec_idx + k));   /* sh_info → 目标 debug 节 */
                wr64_le(x + 48, 8);
                wr64_le(x + 56, 24);
            }
        }
    }
    {   /* .symtab */
        unsigned char *x = sh + (size_t)symtab_idx * 64;
        wr32_le(x+0, (uint32_t)sh_name_symtab);
        wr32_le(x+4, dyn ? 11 : 2);   /* SHT_DYNSYM / SHT_SYMTAB */
        wr64_le(x+24, symtab_off); wr64_le(x+32, symtab.len);
        wr32_le(x+40, (uint32_t)strtab_idx);
        wr32_le(x+44, (uint32_t)first_global);          /* 首个全局符号索引 */
        wr64_le(x+48, 8); wr64_le(x+56, 24);
    }
    {   /* .strtab */
        unsigned char *x = sh + (size_t)strtab_idx * 64;
        wr32_le(x+0, (uint32_t)sh_name_strtab);
        wr32_le(x+4, 3); wr64_le(x+24, strtab_off); wr64_le(x+32, strtab.len);
        wr64_le(x+48, 1);
    }
    {   /* .shstrtab */
        unsigned char *x = sh + (size_t)shstr_idx * 64;
        wr32_le(x+0, (uint32_t)sh_name_shstr);
        wr32_le(x+4, 3); wr64_le(x+24, shstr_off); wr64_le(x+32, shstr.len);
        wr64_le(x+48, 1);
    }

    free(symtab.d); free(strtab.d); free(shstr.d);
    for (int i = 0; i < c->nsec; i++) free(rela[i].d);
    free(reladyn.d);
    free(dbg_line.d); free(dbg_info.d); free(dbg_abbrev.d); free(dbg_rel_line.d); free(dbg_rel_info.d);
    for (struct dbgrel *r = drels; r; ) { struct dbgrel *nx = r->next; free(r); r = nx; }
    free(c);
    *out = (char *)elf;
    *outlen = file_len;
    return 0;
}

int mc_elf_assemble_obj(const char *asm_src, size_t srclen,
                        char **out, size_t *outlen,
                        char *errbuf, size_t errlen)
{
    return assemble_obj(asm_src, srclen, 0, out, outlen, errbuf, errlen);
}

/* 规范 15.4.3：`.lib` 的产物形态是**单一 ET_DYN 共享对象** + `.mortise` 元数据段
 * 本函数产出这一形态（`.text/.rodata/.data/.bss/.dynsym/.dynstr/.mortise/.rela.dyn`）
 * 运行期动态绑定由 loader 完成（不在本仓库），故这里只保证**结构合法 + 元数据可读 + 导出符号齐全** */
int mc_elf_assemble_shared(const char *asm_src, size_t srclen,
                           char **out, size_t *outlen,
                           char *errbuf, size_t errlen)
{
    return assemble_obj(asm_src, srclen, 1, out, outlen, errbuf, errlen);
}
