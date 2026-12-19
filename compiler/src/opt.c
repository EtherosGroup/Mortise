/* SPDX-License-Identifier: Apache-2.0 */
/* opt.c — 汇编文本层的窥孔优化（实现见 opt.h 的规则清单）
 *
 * 结构：把文本切成行（item），只在 .text 段内工作；以标签/跳转切出基本块后建 CFG，
 * 用「寄存器 + 条件码」位图做活跃性分析（call 读全部寄存器，未知指令读全部并断块）
 * 局部改写（复制传播 / 存储转发 / push-pop / 清理帧）保持顺序不变
 * 全局改写（死定义删除、比较→分支融合、装载→比较融合）以活跃性为前提
 * 所有改写只动操作数文本或删掉整条指令，不新增标签、不重排指令
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opt.h"

/* ---------- 寄存器表 ---------- */
struct regdef { const char *name; int reg; int bits; };
static const struct regdef REGS[] = {
    {"rax", 0, 64}, {"eax", 0, 32}, {"ax", 0, 16}, {"al", 0, 8}, {"ah", 0, 8},
    {"rcx", 1, 64}, {"ecx", 1, 32}, {"cx", 1, 16}, {"cl", 1, 8}, {"ch", 1, 8},
    {"rdx", 2, 64}, {"edx", 2, 32}, {"dx", 2, 16}, {"dl", 2, 8}, {"dh", 2, 8},
    {"rbx", 3, 64}, {"ebx", 3, 32}, {"bx", 3, 16}, {"bl", 3, 8}, {"bh", 3, 8},
    {"rsp", 4, 64}, {"esp", 4, 32}, {"sp", 4, 16}, {"spl", 4, 8},
    {"rbp", 5, 64}, {"ebp", 5, 32}, {"bp", 5, 16}, {"bpl", 5, 8},
    {"rsi", 6, 64}, {"esi", 6, 32}, {"si", 6, 16}, {"sil", 6, 8},
    {"rdi", 7, 64}, {"edi", 7, 32}, {"di", 7, 16}, {"dil", 7, 8},
    {"r8", 8, 64}, {"r8d", 8, 32}, {"r8w", 8, 16}, {"r8b", 8, 8},
    {"r9", 9, 64}, {"r9d", 9, 32}, {"r9w", 9, 16}, {"r9b", 9, 8},
    {"r10", 10, 64}, {"r10d", 10, 32}, {"r10w", 10, 16}, {"r10b", 10, 8},
    {"r11", 11, 64}, {"r11d", 11, 32}, {"r11w", 11, 16}, {"r11b", 11, 8},
    {"r12", 12, 64}, {"r12d", 12, 32}, {"r12w", 12, 16}, {"r12b", 12, 8},
    {"r13", 13, 64}, {"r13d", 13, 32}, {"r13w", 13, 16}, {"r13b", 13, 8},
    {"r14", 14, 64}, {"r14d", 14, 32}, {"r14w", 14, 16}, {"r14b", 14, 8},
    {"r15", 15, 64}, {"r15d", 15, 32}, {"r15w", 15, 16}, {"r15b", 15, 8},
};

static int reg_lookup(const char *s, int *reg, int *bits)
{
    for (size_t i = 0; i < sizeof REGS / sizeof REGS[0]; i++)
        if (strcmp(REGS[i].name, s) == 0) { *reg = REGS[i].reg; *bits = REGS[i].bits; return 1; }
    return 0;
}

static const char *reg_name(int reg, int bits)
{
    for (size_t i = 0; i < sizeof REGS / sizeof REGS[0]; i++)
        if (REGS[i].reg == reg && REGS[i].bits == bits) return REGS[i].name;
    return NULL;
}

/* ---------- 行 / 指令 ---------- */
enum { OP_NONE, OP_REG, OP_MEM, OP_IMM, OP_SYM };
enum { IK_RAW, IK_LABEL, IK_INSN };

struct opnd {
    int kind;
    int reg;
    int bits;       /* 寄存器宽度；内存 = 限定词宽度（未知 0） */
    char text[80];  /* 操作数原文（去首尾空白） */
    char mem[80];   /* 内存操作数的 [..] 部分：同址判定的键 */
};

struct insn {
    char mnem[16];
    struct opnd op[3];
    int nop;
    int known;      /* 1 = 效果已建模 */
    unsigned rd, wr;    /* 读 / 写寄存器集合（按族 0..15） */
    unsigned char wb[16]; /* 写入宽度：0 未写；8/16/32/64 */
    int barrier;    /* 1 = 基本块边界（控制流 / 未知指令） */
    int flags_rd;   /* 1 = 读条件码（jcc / setcc / adc / sbb / cmovcc） */
    int flags_wr;   /* 1 = 写条件码 */
    int flow;       /* FLOW_*：控制流形态（活跃性分析用） */
};

struct item {
    int kind;
    char *text;
    int deleted;
    struct insn in;
};

struct opt {
    struct item *v;
    int n;
    int cap;
    int in_text;
    int fail;
};

/* 活跃性位图：0..15 为寄存器族，16 为条件码 */
#define FLAG_BIT 16u
#define REG_ALL  0xFFFFu
#define USE_ALL  (REG_ALL | (1u << FLAG_BIT))
enum { FLOW_NEXT, FLOW_JMP, FLOW_JCC, FLOW_RET, FLOW_HLT };

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    return p;
}

static int item_push(struct opt *o, int kind, const char *text, size_t len)
{
    if (o->n == o->cap) {
        int cap = o->cap ? o->cap * 2 : 512;
        struct item *nv = (struct item *)realloc(o->v, (size_t)cap * sizeof *nv);
        if (!nv) { o->fail = 1; return 0; }
        o->v = nv;
        o->cap = cap;
    }
    char *copy = (char *)xmalloc(len + 1);
    if (!copy) { o->fail = 1; return 0; }
    memcpy(copy, text, len);
    copy[len] = '\0';
    struct item *it = &o->v[o->n++];
    memset(it, 0, sizeof *it);
    it->kind = kind;
    it->text = copy;
    return 1;
}

/* ---------- 操作数解析 ---------- */
static void trim_copy(const char *s, char *out, size_t cap)
{
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = '\0';
}

static int is_ident(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '.' || c == '$' || c == '@';
}

static void parse_opnd(const char *raw, struct opnd *o)
{
    memset(o, 0, sizeof *o);
    trim_copy(raw, o->text, sizeof o->text);
    int reg = 0, bits = 0;
    if (reg_lookup(o->text, &reg, &bits)) {
        o->kind = OP_REG;
        o->reg = reg;
        o->bits = bits;
        return;
    }
    const char *br = strchr(o->text, '[');
    if (br) {
        /* 宽度限定词：byte / word / dword / qword / xmmword / ymmword */
        const char *q = o->text;
        o->bits = 0;
        if (strncmp(q, "byte", 4) == 0) o->bits = 8;
        else if (strncmp(q, "word", 4) == 0) o->bits = 16;
        else if (strncmp(q, "dword", 5) == 0) o->bits = 32;
        else if (strncmp(q, "qword", 5) == 0) o->bits = 64;
        else if (strncmp(q, "tword", 5) == 0) o->bits = 80;
        else if (strncmp(q, "xmmword", 7) == 0 || strncmp(q, "oword", 5) == 0) o->bits = 128;
        else if (strncmp(q, "ymmword", 7) == 0) o->bits = 256;
        o->kind = OP_MEM;
        const char *e = strchr(br, ']');
        size_t n = e ? (size_t)(e - br + 1) : strlen(br);
        if (n >= sizeof o->mem) n = sizeof o->mem - 1;
        memcpy(o->mem, br, n);
        o->mem[n] = '\0';
        return;
    }
    if ((o->text[0] >= '0' && o->text[0] <= '9') || o->text[0] == '-' || o->text[0] == '+') {
        char *end = NULL;
        long long v = strtoll(o->text, &end, 0);
        if (end && *end == '\0') { o->kind = OP_IMM; o->bits = (v >= -2147483648LL && v <= 2147483647LL) ? 32 : 64; return; }
    }
    o->kind = OP_SYM;
}

static void regs_in_text(const char *s, unsigned *mask)
{
    char tok[32];
    size_t n = 0;
    for (size_t i = 0; ; i++) {
        char c = s[i];
        if (is_ident(c)) {
            if (n + 1 < sizeof tok) tok[n++] = c;
        } else {
            if (n) {
                tok[n] = '\0';
                int reg = 0, bits = 0;
                if (reg_lookup(tok, &reg, &bits)) *mask |= 1u << reg;
                n = 0;
            }
            if (!c) break;
        }
    }
}

static void addr_regs(const struct opnd *o, unsigned *mask)
{
    if (o->kind == OP_MEM) regs_in_text(o->mem, mask);
}

/* 控制/段寄存器：不在寄存器模型里，含它们的 mov 保守整函数跳过 */
static int sys_reg_name(const char *t)
{
    if (!t) return 0;
    if (t[0] == 'c' && t[1] == 'r' && t[2] >= '0' && t[2] <= '9') return 1;
    return strcmp(t, "es") == 0 || strcmp(t, "cs") == 0 || strcmp(t, "ss") == 0 ||
           strcmp(t, "ds") == 0 || strcmp(t, "fs") == 0 || strcmp(t, "gs") == 0;
}

/* ---------- 指令效果模型 ---------- */
static void classify(struct insn *in)
{
    const char *m = in->mnem;
    in->known = 1;
    in->barrier = 0;
    in->flags_rd = 0;
    in->flags_wr = 0;
    in->flow = FLOW_NEXT;
    if (strcmp(m, "mov") == 0 || strcmp(m, "movzx") == 0 || strcmp(m, "movsx") == 0 ||
        strcmp(m, "movsxd") == 0) {
        if (in->nop != 2) { in->known = 0; in->barrier = 1; return; }
        /* mov r64, crN / mov crN, r64 / 段寄存器：不在寄存器模型里，保守整函数跳过 */
        if (sys_reg_name(in->op[0].text) || sys_reg_name(in->op[1].text)) {
            in->known = 0; in->barrier = 1; return;
        }
        addr_regs(&in->op[0], &in->rd);
        if (in->op[0].kind == OP_REG) {
            in->wr |= 1u << in->op[0].reg;
            in->wb[in->op[0].reg] = (unsigned char)in->op[0].bits;
        }
        if (in->op[1].kind == OP_REG) in->rd |= 1u << in->op[1].reg;
        addr_regs(&in->op[1], &in->rd);
        return;
    }
    if (strcmp(m, "lea") == 0) {
        if (in->nop != 2 || in->op[0].kind != OP_REG) { in->known = 0; in->barrier = 1; return; }
        in->wr |= 1u << in->op[0].reg;
        in->wb[in->op[0].reg] = (unsigned char)in->op[0].bits;
        addr_regs(&in->op[1], &in->rd);
        return;
    }
    static const char *const alu2[] = { "add", "sub", "and", "or", "xor", "cmp", "test" };
    for (size_t k = 0; k < sizeof alu2 / sizeof alu2[0]; k++) {
        if (strcmp(m, alu2[k]) == 0) {
            if (in->nop != 2) { in->known = 0; in->barrier = 1; return; }
            addr_regs(&in->op[0], &in->rd);
            if (in->op[0].kind == OP_REG) in->rd |= 1u << in->op[0].reg;
            addr_regs(&in->op[1], &in->rd);
            if (in->op[1].kind == OP_REG) in->rd |= 1u << in->op[1].reg;
            if (strcmp(m, "cmp") != 0 && strcmp(m, "test") != 0 && in->op[0].kind == OP_REG) {
                in->wr |= 1u << in->op[0].reg;
                in->wb[in->op[0].reg] = (unsigned char)in->op[0].bits;
            }
            in->flags_wr = 1;
            return;
        }
    }
    if (strcmp(m, "inc") == 0 || strcmp(m, "dec") == 0 || strcmp(m, "neg") == 0 ||
        strcmp(m, "not") == 0) {
        if (in->nop != 1) { in->known = 0; in->barrier = 1; return; }
        addr_regs(&in->op[0], &in->rd);
        if (in->op[0].kind == OP_REG) {
            in->rd |= 1u << in->op[0].reg;
            in->wr |= 1u << in->op[0].reg;
            in->wb[in->op[0].reg] = (unsigned char)in->op[0].bits;
        }
        in->flags_wr = 1;
        return;
    }
    if (strcmp(m, "shl") == 0 || strcmp(m, "shr") == 0 || strcmp(m, "sar") == 0) {
        if (in->nop != 2) { in->known = 0; in->barrier = 1; return; }
        addr_regs(&in->op[0], &in->rd);
        if (in->op[0].kind == OP_REG) {
            in->rd |= 1u << in->op[0].reg;
            in->wr |= 1u << in->op[0].reg;
            in->wb[in->op[0].reg] = (unsigned char)in->op[0].bits;
        }
        if (in->op[1].kind == OP_REG) in->rd |= 1u << in->op[1].reg;
        in->flags_wr = 1;
        return;
    }
    if (m[0] == 's' && m[1] == 'e' && m[2] == 't') {
        if (in->nop != 1 || in->op[0].kind != OP_REG) { in->known = 0; in->barrier = 1; return; }
        in->wr |= 1u << in->op[0].reg;
        in->wb[in->op[0].reg] = (unsigned char)in->op[0].bits;
        in->flags_rd = 1;
        return;
    }
    if (strcmp(m, "push") == 0) {
        if (in->nop != 1) { in->known = 0; in->barrier = 1; return; }
        if (in->op[0].kind == OP_REG) in->rd |= 1u << in->op[0].reg;
        addr_regs(&in->op[0], &in->rd);
        return;
    }
    if (strcmp(m, "pop") == 0) {
        if (in->nop != 1 || in->op[0].kind != OP_REG) { in->known = 0; in->barrier = 1; return; }
        in->wr |= 1u << in->op[0].reg;
        in->wb[in->op[0].reg] = 64;
        return;
    }
    if (strcmp(m, "cdq") == 0) { in->rd |= 1u << 0; in->wr |= 1u << 2; in->wb[2] = 32; return; }
    if (strcmp(m, "cqo") == 0) { in->rd |= 1u << 0; in->wr |= 1u << 2; in->wb[2] = 64; return; }
    if (strcmp(m, "cdqe") == 0) { in->rd |= 1u << 0; in->wr |= 1u << 0; in->wb[0] = 64; return; }
    if (strcmp(m, "nop") == 0) return;
    if (strcmp(m, "imul") == 0) {
        if (in->nop == 2 && in->op[0].kind == OP_REG) {
            in->rd |= 1u << in->op[0].reg;
            if (in->op[1].kind == OP_REG) in->rd |= 1u << in->op[1].reg;
            addr_regs(&in->op[1], &in->rd);
            in->wr |= 1u << in->op[0].reg;
            in->wb[in->op[0].reg] = (unsigned char)in->op[0].bits;
            in->flags_wr = 1;
            return;
        }
        if (in->nop == 3 && in->op[0].kind == OP_REG) {
            if (in->op[1].kind == OP_REG) in->rd |= 1u << in->op[1].reg;
            addr_regs(&in->op[1], &in->rd);
            if (in->op[2].kind == OP_REG) in->rd |= 1u << in->op[2].reg;
            in->wr |= 1u << in->op[0].reg;
            in->wb[in->op[0].reg] = (unsigned char)in->op[0].bits;
            in->flags_wr = 1;
            return;
        }
        in->known = 0; in->barrier = 1; return;
    }
    /* 控制流 / 系统调用 / 未知指令 */
    if (strcmp(m, "jmp") == 0) {
        in->barrier = 1;
        in->flow = FLOW_JMP;
        return;
    }
    if (m[0] == 'j' && m[1]) {
        in->barrier = 1;
        in->flow = FLOW_JCC;
        in->flags_rd = 1;
        return;
    }
    if (strcmp(m, "leave") == 0) {
        in->rd |= 1u << 5;                    /* 读 rbp */
        in->wr |= (1u << 4) | (1u << 5);      /* 写 rsp / rbp */
        in->wb[4] = in->wb[5] = 64;
        return;
    }
    if (strcmp(m, "ret") == 0) { in->barrier = 1; in->flow = FLOW_RET; in->rd |= 1u << 0; return; }
    if (strcmp(m, "hlt") == 0) { in->barrier = 1; in->flow = FLOW_HLT; return; }
    if (strncmp(m, "set", 3) == 0 && m[3] && m[4] == 0) {
        /* setcc: 读条件码，写 8 位目标（保留该寄存器其余位） */
        const char *cc = m + 3;
        static const char *const CCS[] = { "e", "z", "ne", "nz", "l", "le", "g", "ge", "b", "c",
                                           "be", "a", "ae", "nc", "s", "ns", "p", "np", "o", "no" };
        int ok = 0;
        for (size_t ci = 0; ci < sizeof CCS / sizeof CCS[0]; ci++)
            if (strcmp(cc, CCS[ci]) == 0) ok = 1;
        if (ok && in->nop == 1 && in->op[0].kind == OP_REG) {
            in->rd |= 1u << in->op[0].reg;
            in->wr |= 1u << in->op[0].reg;
            in->wb[in->op[0].reg] = 8;
            in->flags_rd = 1;
            return;
        }
    }
    if (strcmp(m, "idiv") == 0 || strcmp(m, "div") == 0) {
        int w = (in->nop >= 1 && in->op[0].bits) ? in->op[0].bits : 32;
        in->rd |= (1u << 0) | (1u << 2);
        if (in->nop >= 1) {
            if (in->op[0].kind == OP_REG) in->rd |= 1u << in->op[0].reg;
            addr_regs(&in->op[0], &in->rd);
        }
        in->wr |= (1u << 0) | (1u << 2);
        in->wb[0] = in->wb[2] = (unsigned char)w;
        in->flags_wr = 1;
        return;
    }
    if (strcmp(m, "pause") == 0 || strcmp(m, "mfence") == 0 || strcmp(m, "lfence") == 0 ||
        strcmp(m, "sfence") == 0 || strcmp(m, "endbr64") == 0) {
        return;
    }
    /* 系统/串口/特权指令：读写不可建模的状态、或依赖处理器副作用，一律保守
     * （未知指令：不改写、不重排、不删，所在函数由码生标记整段跳过） */
    if (strcmp(m, "in") == 0 || strcmp(m, "out") == 0 || strcmp(m, "rdmsr") == 0 ||
        strcmp(m, "wrmsr") == 0 || strcmp(m, "cpuid") == 0 || strcmp(m, "rdtsc") == 0 ||
        strcmp(m, "cli") == 0 || strcmp(m, "sti") == 0 || strcmp(m, "lgdt") == 0 ||
        strcmp(m, "lidt") == 0 || strcmp(m, "ltr") == 0 || strcmp(m, "iretq") == 0 ||
        strcmp(m, "int") == 0 || strcmp(m, "invlpg") == 0 || strcmp(m, "swapgs") == 0 ||
        strcmp(m, "sysret") == 0 || strcmp(m, "sysretq") == 0 ||
        strcmp(m, "pushfq") == 0 || strcmp(m, "popfq") == 0) {
        in->known = 0;
        in->barrier = 1;
        return;
    }
    if (strcmp(m, "call") == 0) {
        /* 实参 rdi/rsi/rdx/rcx/r8/r9 被读（本语言不用 SysV 的 al 变参计数：变参打包成数组传参）
         * 返回后 rax/rcx/rdx/rsi/rdi/r8..r11 均可能被破坏；rbx/r12..r15/rbp/rsp 由被调方保存 */
        in->rd = (1u << 1) | (1u << 2) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9);
        if (in->nop >= 1 && in->op[0].kind == OP_REG) in->rd |= 1u << in->op[0].reg;  /* 间接调用目标 */
        /* 只对「用户函数」放宽：运行期入口是手写汇编，可能用 rax 传值（如 __throw） */
        if (!(in->nop == 1 && in->op[0].kind == OP_SYM && strncmp(in->op[0].text, "__", 2) != 0))
            in->rd |= 1u << 0;
        in->wr = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 6) | (1u << 7) |
                 (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11);
        for (int r = 0; r < 16; r++)
            if (in->wr & (1u << r)) in->wb[r] = 64;
        in->flags_wr = 1;
        return;
    }

    in->known = 0;
    in->barrier = 1;
}

static void parse_insn(const char *line, struct insn *in)
{
    memset(in, 0, sizeof *in);
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    int n = 0;
    while (*p && *p != ' ' && *p != '\t' && n < (int)sizeof in->mnem - 1) in->mnem[n++] = *p++;
    in->mnem[n] = '\0';
    if (strcmp(in->mnem, "lock") == 0 || strcmp(in->mnem, "rep") == 0) {
        in->known = 0;
        in->barrier = 1;
        return;
    }
    while (*p == ' ' || *p == '\t') p++;
    /* 操作数按逗号切分（方括号内的逗号不存在） */
    while (*p && in->nop < 3) {
        char buf[80];
        int depth = 0, k = 0;
        while (*p) {
            char c = *p;
            if (c == '[') depth++;
            else if (c == ']') depth--;
            else if (c == ',' && depth == 0) break;
            if (k < (int)sizeof buf - 1) buf[k++] = c;
            p++;
        }
        buf[k] = '\0';
        if (*p == ',') p++;
        parse_opnd(buf, &in->op[in->nop++]);
        while (*p == ' ' || *p == '\t') p++;
    }
    classify(in);
}

/* ---------- 工具 ---------- */
static int next_live(struct opt *o, int i)
{
    while (i < o->n && o->v[i].deleted) i++;
    return i < o->n ? i : -1;
}

static void rewrite(struct opt *o, int idx, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    char *copy = (char *)xmalloc(strlen(buf) + 1);
    if (!copy) { o->fail = 1; return; }
    strcpy(copy, buf);
    free(o->v[idx].text);
    o->v[idx].text = copy;
    parse_insn(copy, &o->v[idx].in);
}

static void format_insn(char *buf, size_t cap, const struct insn *in)
{
    int n = snprintf(buf, cap, "    %s", in->mnem);
    for (int i = 0; i < in->nop && n > 0 && (size_t)n < cap; i++)
        n += snprintf(buf + n, cap - (size_t)n, "%s%s", i ? ", " : " ", in->op[i].text);
}

/* ---------- 复制传播 ---------- */
/* mov A, X 之后紧跟把 A 当只读源的操作数 → 源换成 X */
static int source_ok(const char *mnem, const struct opnd *src)
{
    if (strcmp(mnem, "mov") == 0 || strcmp(mnem, "add") == 0 || strcmp(mnem, "sub") == 0 ||
        strcmp(mnem, "and") == 0 || strcmp(mnem, "or") == 0 || strcmp(mnem, "xor") == 0 ||
        strcmp(mnem, "cmp") == 0 || strcmp(mnem, "test") == 0)
        return 1;
    if (strcmp(mnem, "shl") == 0 || strcmp(mnem, "shr") == 0 || strcmp(mnem, "sar") == 0)
        return src->kind == OP_IMM || (src->kind == OP_REG && strcmp(src->text, "cl") == 0);
    if (strcmp(mnem, "imul") == 0)
        return src->kind == OP_REG || src->kind == OP_MEM;
    return 0;
}

static void copy_text(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memmove(dst, src, n);
    dst[n] = '\0';
}

static int imm_value(const char *text, long long *out)
{
    char *end = NULL;
    long long v = strtoll(text, &end, 0);
    if (!end || *end != '\0') return 0;
    *out = v;
    return 1;
}

/* 内存操作数里的 64 位寄存器记号替换
 * 返回 1 表示至少替换一处 */
static int replace_reg64_in_text(char *buf, size_t cap, int from_reg, const char *to_name)
{
    char out[128];
    size_t o = 0;
    int did = 0;
    const char *p = buf;
    while (*p) {
        char pc = p == buf ? '\0' : p[-1];
        if (*p >= 'a' && *p <= 'z' && !(pc >= 'a' && pc <= 'z') &&
            !(pc >= '0' && pc <= '9') && pc != '_' && pc != '.') {
            const char *q = p;
            while ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '_') q++;
            size_t n = (size_t)(q - p);
            if (n > 0 && n < 16) {
                char tok[16];
                memcpy(tok, p, n);
                tok[n] = '\0';
                int r = -1, bits = 0;
                if (reg_lookup(tok, &r, &bits) && r == from_reg && bits == 64) {
                    size_t tn = strlen(to_name);
                    if (o + tn >= sizeof out) return did;
                    memcpy(out + o, to_name, tn);
                    o += tn;
                    did = 1;
                    p = q;
                    continue;
                }
            }
        }
        if (o + 1 >= sizeof out) return did;
        out[o++] = *p++;
    }
    if (!did) return 0;
    if (o + 1 > cap) return 0;
    memcpy(buf, out, o);
    buf[o] = '\0';
    return 1;
}

static int pass_copy_prop(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || a->nop != 2) continue;
        /* lea A, [addr]; mov B, A → lea B, [addr]（B/A 都是 64 位寄存器）
         * 原规则只认 mov 定义，lea 进入不了这里；call 前装载字符串地址等模式
         * 因此一直保留 mov rax, ... + mov rdi, rax 两条 */
        if (strcmp(a->mnem, "lea") == 0) {
            if (a->op[0].kind != OP_REG || a->op[0].bits != 64 ||
                a->op[1].kind != OP_MEM) continue;
            int A = a->op[0].reg;
            if (A == 4 || A == 5 || A == 14) continue;
            unsigned amask = 0;
            regs_in_text(a->op[1].mem, &amask);
            if (amask & (1u << A)) continue;   /* lea A, [..A..]：地址用执行前的 A，不能推迟 */
            if (amask & (1u << 4)) continue;   /* 地址依赖 rsp：栈可能在中间变化 */
            int j = next_live(o, i + 1);
            if (j < 0 || o->v[j].kind != IK_INSN) continue;
            struct insn *b = &o->v[j].in;
            if (!b->known || strcmp(b->mnem, "mov") != 0 || b->nop != 2) continue;
            if (b->op[0].kind != OP_REG || b->op[0].bits != 64 ||
                b->op[1].kind != OP_REG || b->op[1].reg != A || b->op[1].bits != 64) continue;
            int B = b->op[0].reg;
            if (B == A || B == 4 || B == 5 || B == 14) continue;
            rewrite(o, j, "    lea %s, %s", b->op[0].text, a->op[1].text);
            changed = 1;
            i = j;
            continue;
        }
        if (strcmp(a->mnem, "mov") != 0) continue;
        if (a->op[0].kind != OP_REG) continue;
        int A = a->op[0].reg;
        if (A == 4 || A == 5 || A == 14) continue;
        int j = next_live(o, i + 1);
        if (j < 0 || o->v[j].kind != IK_INSN) continue;
        struct insn *b = &o->v[j].in;
        if (!b->known) continue;
        /* mov A, X（X 为 64 位寄存器）后一条指令在内存操作数地址里读 A：
         * 地址里的 A 可以直接换成 X（例如 mov rax, rdi; mov rsi, [rax-8]
         * → mov rsi, [rdi-8]）；要求 A/X 64 位、该指令不写 A */
        if (A != 4 && A != 5 && A != 14 && a->op[0].bits == 64 &&
            a->op[1].kind == OP_REG && a->op[1].bits == 64 && !(b->wr & (1u << A))) {
            const char *xn = reg_name(a->op[1].reg, 64);
            if (xn) {
                int did = 0;
                for (int q = 0; q < b->nop; q++) {
                    if (b->op[q].kind != OP_MEM) continue;
                    char tx[80], tm[80];
                    copy_text(tx, sizeof tx, b->op[q].text);
                    copy_text(tm, sizeof tm, b->op[q].mem);
                    if (replace_reg64_in_text(tx, sizeof tx, A, xn)) {
                        replace_reg64_in_text(tm, sizeof tm, A, xn);
                        copy_text(b->op[q].text, sizeof b->op[q].text, tx);
                        copy_text(b->op[q].mem, sizeof b->op[q].mem, tm);
                        did = 1;
                    }
                }
                if (did) {
                    char mline[256];
                    format_insn(mline, sizeof mline, b);
                    rewrite(o, j, "%s", mline);
                    changed = 1;
                    i = j;
                    continue;
                }
            }
        }
        if (b->nop < 2) continue;
        if (b->op[1].kind != OP_REG || b->op[1].reg != A) continue;
        if (b->op[0].kind != OP_REG || b->op[0].reg == A) continue;
        if (!source_ok(b->mnem, &a->op[1])) continue;
        char srcbuf[80];
        int bits = b->op[1].bits;
        int wa = a->op[0].bits;
        if (bits > wa) continue;                         /* 消费端比定义宽：高位的值不确定 */
        int narrow_mov = 0;
        if (a->op[1].kind == OP_REG) {
            if (a->op[1].bits < bits) continue;          /* 窄源不能填宽位 */
            const char *rn = reg_name(a->op[1].reg, bits);
            if (!rn) continue;
            copy_text(srcbuf, sizeof srcbuf, rn);
        } else if (a->op[1].kind == OP_IMM) {
            if (strcmp(b->mnem, "mov") != 0) {
                /* 其余指令的立即数编码范围与寄存器不同：x86-64 只接受 imm8/imm32
                 * （64 位形式按 imm32 符号扩展），超范围就保留寄存器形式 */
                long long v = 0;
                if (!imm_value(a->op[1].text, &v)) continue;
                if (strcmp(b->mnem, "imul") == 0) continue;
                if (bits == 64) { if (v < -2147483648LL || v > 2147483647LL) continue; }
                else if (bits == 32) { if (v < -2147483648LL || v > 4294967295LL) continue; }
                else if (bits == 16) { if (v < -32768 || v > 65535) continue; }
                else { if (v < -128 || v > 255) continue; }
            }
            copy_text(srcbuf, sizeof srcbuf, a->op[1].text);
        } else if (a->op[1].kind == OP_MEM) {
            unsigned addr = 0;
            addr_regs(&a->op[1], &addr);
            if (addr & (1u << A)) continue;              /* 装载会改写基址寄存器，地址无法复现 */
            if (a->op[1].bits != 0 && a->op[1].bits != bits)
                copy_text(srcbuf, sizeof srcbuf, a->op[1].mem);
            else
                copy_text(srcbuf, sizeof srcbuf, a->op[1].text);
        } else {
            continue;
        }
        struct opnd nw;
        memset(&nw, 0, sizeof nw);
        if (narrow_mov) {
            const char *dn = reg_name(b->op[0].reg, 32);
            if (!dn) continue;
            copy_text(b->op[0].text, sizeof b->op[0].text, dn);
            b->op[0].bits = 32;
        }
        nw.kind = a->op[1].kind == OP_REG ? OP_REG : (a->op[1].kind == OP_IMM ? OP_IMM : OP_MEM);
        nw.reg = a->op[1].reg;
        nw.bits = bits;
        copy_text(nw.text, sizeof nw.text, srcbuf);
        if (nw.kind == OP_MEM) copy_text(nw.mem, sizeof nw.mem, a->op[1].mem);
        b->op[1] = nw;
        char line[256];
        if (strcmp(a->mnem, "lea") == 0) {
            /* mov B, A（A 来自 lea）→ lea B, [addr] */
            if (b->op[0].kind != OP_REG) continue;
            snprintf(line, sizeof line, "    lea %s, %s", b->op[0].text, srcbuf);
        } else {
            format_insn(line, sizeof line, b);
        }
        rewrite(o, j, "%s", line);
        changed = 1;
        i = j;
    }
    return changed;
}

/* ---------- 存储→装载转发 ---------- */
/* mov [M], S 之后紧跟 mov D, [M] → mov D, S（同宽或收窄） */
static int mem_width(const struct opnd *m, const struct opnd *src)
{
    if (m->bits) return m->bits;
    if (src->kind == OP_REG) return src->bits;
    if (src->kind == OP_IMM) return 32;
    return 0;
}

static int pass_store_load(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || strcmp(a->mnem, "mov") != 0 || a->nop != 2) continue;
        if (a->op[0].kind != OP_MEM) continue;
        int j = next_live(o, i + 1);
        if (j < 0 || o->v[j].kind != IK_INSN) continue;
        struct insn *b = &o->v[j].in;
        if (!b->known) continue;
        /* 扩展装载（movzx/movsx）读到刚写进去的槽：直接读源寄存器的低字节/低字 */
        if (strcmp(b->mnem, "movzx") == 0 || strcmp(b->mnem, "movsx") == 0) {
            if (b->nop != 2 || b->op[1].kind != OP_MEM || b->op[0].kind != OP_REG) continue;
            if (strcmp(a->op[0].mem, b->op[1].mem) != 0) continue;
            int wsx = mem_width(&a->op[0], &a->op[1]);
            int wlx = b->op[1].bits;
            if (wlx != 8 && wlx != 16) continue;
            if (wsx < wlx || a->op[1].kind != OP_REG) continue;
            const char *sx = reg_name(a->op[1].reg, wlx);
            if (!sx) continue;
            rewrite(o, j, "    %s %s, %s", b->mnem, b->op[0].text, sx);
            changed = 1;
            i = j;
            continue;
        }
        if (strcmp(b->mnem, "mov") != 0 || b->nop != 2) continue;
        if (b->op[1].kind != OP_MEM || b->op[0].kind != OP_REG) continue;
        if (strcmp(a->op[0].mem, b->op[1].mem) != 0) continue;
        int ws = mem_width(&a->op[0], &a->op[1]);
        int wl = b->op[0].bits;
        if (ws < wl) continue;
        if (a->op[1].kind == OP_REG) {
            const char *src = reg_name(a->op[1].reg, wl);
            if (!src) continue;
            if (a->op[1].reg == b->op[0].reg && ws == wl) {
                o->v[j].deleted = 1;
                changed = 1;
            } else if (strcmp(b->op[0].text, src) != 0) {
                rewrite(o, j, "    mov %s, %s", b->op[0].text, src);
                changed = 1;
            }
        } else if (a->op[1].kind == OP_IMM) {
            if (wl < 32 && a->op[1].bits > wl) continue;
            rewrite(o, j, "    mov %s, %s", b->op[0].text, a->op[1].text);
            changed = 1;
        }
        i = j;
    }
    return changed;
}

/* ---------- 基本块与活跃性 ---------- */
/* 只服务两件事：全局死定义删除与比较→分支融合；CFG 只连直接跳转边
 * call 视为读全部寄存器（实参不可知），未知指令视为读全部并切断块 */
struct cblk {
    int first, last;      /* item 下标（含两端） */
    int succ[2];
    int nsucc;
    unsigned fixed_out;   /* 非边固定 live-out（ret=rax / 未知或外部目标=USE_ALL / hlt=0） */
    unsigned live_in;
};

struct cgraph {
    struct cblk *b;
    int nb, cap;
    unsigned *after;      /* 每条指令之后的活跃集合（按 item 下标） */
    int *blk_of;          /* item 下标 → 块号（-1 = 非指令/已删） */
};

struct lmap { const char *label; int block; };

static void cg_free(struct cgraph *g)
{
    free(g->b);
    free(g->after);
    free(g->blk_of);
    memset(g, 0, sizeof *g);
}

static int cg_add(struct cgraph *g, int first)
{
    if (g->nb == g->cap) {
        int cap = g->cap ? g->cap * 2 : 128;
        struct cblk *nb = (struct cblk *)realloc(g->b, (size_t)cap * sizeof *nb);
        if (!nb) return -1;
        g->b = nb;
        g->cap = cap;
    }
    struct cblk *b = &g->b[g->nb];
    memset(b, 0, sizeof *b);
    b->first = b->last = first;
    b->succ[0] = b->succ[1] = -1;
    return g->nb++;
}

static int prev_live(struct opt *o, int i)
{
    for (i--; i >= 0; i--)
        if (!o->v[i].deleted) return i;
    return -1;
}

static int has_raw_between(struct opt *o, int a, int b)
{
    for (int i = a + 1; i < b; i++)
        if (!o->v[i].deleted && o->v[i].kind == IK_RAW) return 1;
    return 0;
}

static unsigned lhash_n(const char *s, size_t n)
{
    unsigned h = 5381;
    for (size_t i = 0; i < n; i++) h = h * 33u + (unsigned char)s[i];
    return h;
}

/* 标签名 = item 文本去掉末尾冒号；lmap 存 item 文本指针 */
static int lmap_find(struct lmap *m, int cap, const char *name)
{
    if (!cap) return -1;
    size_t n = strlen(name);
    unsigned h = lhash_n(name, n) & (unsigned)(cap - 1);
    for (int probe = 0; probe < cap; probe++) {
        struct lmap *e = &m[(h + (unsigned)probe) & (unsigned)(cap - 1)];
        if (!e->label) return -1;
        size_t ln = strlen(e->label);
        if (ln && e->label[ln - 1] == ':') ln--;
        if (ln == n && strncmp(e->label, name, n) == 0) return e->block;
    }
    return -1;
}

static void lmap_put(struct lmap *m, int cap, const char *label, int block)
{
    if (!cap) return;
    size_t n = strlen(label);
    if (n && label[n - 1] == ':') n--;
    unsigned h = lhash_n(label, n) & (unsigned)(cap - 1);
    for (int probe = 0; probe < cap; probe++) {
        struct lmap *e = &m[(h + (unsigned)probe) & (unsigned)(cap - 1)];
        if (!e->label) { e->label = label; e->block = block; return; }
        size_t ln = strlen(e->label);
        if (ln && e->label[ln - 1] == ':') ln--;
        if (ln == n && strncmp(e->label, label, n) == 0) return;
    }
}

static void insn_use_def(const struct insn *in, unsigned *use, unsigned *def)
{
    if (!in->known) { *use = USE_ALL; *def = 0; return; }
    unsigned u = in->rd, d = 0;
    for (int r = 0; r < 16; r++) {
        if (!(in->wr & (1u << r))) continue;
        if (in->wb[r] >= 32) d |= 1u << r;   /* 32 位写零扩展：视为完整定义 */
        else u |= 1u << r;                   /* 8/16 位写读旧值 */
    }
    if (in->flags_rd) u |= 1u << FLAG_BIT;
    if (in->flags_wr) d |= 1u << FLAG_BIT;
    *use = u;
    *def = d;
}

static int build_cfg(struct opt *o, struct cgraph *g)
{
    memset(g, 0, sizeof *g);
    g->after = (unsigned *)calloc((size_t)(o->n ? o->n : 1), sizeof(unsigned));
    g->blk_of = (int *)malloc((size_t)(o->n ? o->n : 1) * sizeof(int));
    if (!g->after || !g->blk_of) return 0;
    for (int i = 0; i < o->n; i++) g->blk_of[i] = -1;
    int cur = -1, after_term = 1;
    for (int i = 0; i < o->n; i++) {
        struct item *it = &o->v[i];
        if (it->deleted) continue;
        if (it->kind == IK_RAW) { cur = -1; after_term = 1; continue; }
        if (it->kind == IK_LABEL) {
            cur = cg_add(g, i);
            if (cur < 0) { cg_free(g); return 0; }
            g->blk_of[i] = cur;
            after_term = 0;
            continue;
        }
        struct insn *in = &it->in;
        if (cur < 0 || after_term) {
            cur = cg_add(g, i);
            if (cur < 0) { cg_free(g); return 0; }
        }
        g->b[cur].last = i;
        g->blk_of[i] = cur;
        after_term = (in->barrier || !in->known || in->flow != FLOW_NEXT) ? 1 : 0;
    }
    if (g->nb == 0) return 1;
    int cap = 1;
    while (cap < g->nb * 2 + 2) cap <<= 1;
    struct lmap *lm = (struct lmap *)calloc((size_t)cap, sizeof *lm);
    if (!lm) { cg_free(g); return 0; }
    for (int b = 0; b < g->nb; b++) {
        int f = g->b[b].first;
        if (o->v[f].kind == IK_LABEL) lmap_put(lm, cap, o->v[f].text, b);
    }
    for (int b = 0; b < g->nb; b++) {
        struct cblk *cb = &g->b[b];
        int fall = (b + 1 < g->nb && !has_raw_between(o, cb->last, g->b[b + 1].first)) ? b + 1 : -1;
        /* 只有标签、没有指令的块（连续两个标签）：无副作用，直接落到下一块
         * 不这么处理时 last 是 LABEL 项、known=0，会被当成未知指令标 USE_ALL，
         * 把整条活跃性链污染成「全部寄存器活跃」 */
        if (o->v[cb->last].kind != IK_INSN) {
            if (fall >= 0) cb->succ[cb->nsucc++] = fall;
            continue;
        }
        struct insn *last = &o->v[cb->last].in;
        if (last->flow == FLOW_JMP) {
            int t = (last->nop == 1 && last->op[0].kind == OP_SYM) ? lmap_find(lm, cap, last->op[0].text) : -1;
            if (t >= 0) cb->succ[cb->nsucc++] = t;
            else cb->fixed_out |= USE_ALL;     /* 外部目标：寄存器状态未知 */
        } else if (last->flow == FLOW_JCC) {
            int t = (last->nop == 1 && last->op[0].kind == OP_SYM) ? lmap_find(lm, cap, last->op[0].text) : -1;
            if (t >= 0) cb->succ[cb->nsucc++] = t;
            else cb->fixed_out |= USE_ALL;
            if (fall >= 0) cb->succ[cb->nsucc++] = fall;
            else cb->fixed_out |= USE_ALL;
        } else if (last->flow == FLOW_RET) {
            /* 返回值：rax；__iteration 双返回值的第二值在 rdx */
            cb->fixed_out |= (1u << 0) | (1u << 2);
        } else if (last->flow == FLOW_HLT) {
            /* 无活跃 */
        } else if (!last->known || last->barrier) {
            cb->fixed_out |= USE_ALL;          /* 未知指令：不删它前面的定义 */
            if (last->known && last->flow == FLOW_NEXT && fall >= 0) cb->succ[cb->nsucc++] = fall;
        } else if (fall >= 0) {
            cb->succ[cb->nsucc++] = fall;
        } else {
            cb->fixed_out |= USE_ALL;
        }
    }
    free(lm);
    return 1;
}

static int compute_liveness(struct opt *o, struct cgraph *g)
{
    for (int round = 0; round < 200; round++) {
        int changed = 0;
        for (int b = g->nb - 1; b >= 0; b--) {
            struct cblk *cb = &g->b[b];
            unsigned out = cb->fixed_out;
            for (int s = 0; s < cb->nsucc; s++) out |= g->b[cb->succ[s]].live_in;
            unsigned live = out;
            for (int i = cb->last; i >= cb->first; i--) {
                if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
                unsigned use, def;
                insn_use_def(&o->v[i].in, &use, &def);
                live = (live & ~def) | use;
            }
            if (live != cb->live_in) { cb->live_in = live; changed = 1; }
        }
        if (!changed) {
            for (int b = g->nb - 1; b >= 0; b--) {
                struct cblk *cb = &g->b[b];
                unsigned out = cb->fixed_out;
                for (int s = 0; s < cb->nsucc; s++) out |= g->b[cb->succ[s]].live_in;
                unsigned live = out;
                for (int i = cb->last; i >= cb->first; i--) {
                    if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
                    g->after[i] = live;
                    unsigned use, def;
                    insn_use_def(&o->v[i].in, &use, &def);
                    live = (live & ~def) | use;
                }
            }
            return 1;
        }
    }
    return 0;
}

/* ---------- 死定义删除（全局活跃性） ---------- */
static int dce_source_safe(const struct insn *in)
{
    if (strcmp(in->mnem, "lea") == 0) return 1;
    const struct opnd *src = &in->op[1];
    if (src->kind == OP_REG || src->kind == OP_IMM) return 1;
    if (src->kind == OP_MEM) {
        if (strstr(src->mem, "rbp") || strstr(src->mem, "rsp") || strstr(src->mem, "rip")) return 1;
        /* r14 指向每线程状态块（__cleanup_top / __exc_top / tid），永远有效 */
        if (strncmp(src->mem, "[r14", 4) == 0) return 1;
    }
    return 0;
}

static int pass_dce(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        if (strcmp(in->mnem, "mov") == 0 && in->nop == 2 && in->op[0].kind == OP_REG &&
            in->op[1].kind == OP_REG && strcmp(in->op[0].text, in->op[1].text) == 0) {
            /* 32 位 mov 会零扩展高 32 位，mov eax, eax 非空操作 */
            if (in->op[0].bits == 32) continue;
            o->v[i].deleted = 1;                 /* mov R, R（64/16/8 位） */
            changed = 1;
            continue;
        }
        if (!in->known) continue;
        unsigned live = g.after[i];
        if ((strcmp(in->mnem, "mov") == 0 || strcmp(in->mnem, "lea") == 0) &&
            in->nop == 2 && in->op[0].kind == OP_REG) {
            int R = in->op[0].reg;
            if (R == 4 || R == 5 || R == 14) continue;   /* rsp / rbp / r14 不动 */
            if (live & (1u << R)) continue;
            if (strcmp(in->mnem, "mov") == 0 && !dce_source_safe(in)) continue;
            o->v[i].deleted = 1;
            changed = 1;
            continue;
        }
        if ((strcmp(in->mnem, "cmp") == 0 || strcmp(in->mnem, "test") == 0) && in->nop == 2 &&
            !(live & (1u << FLAG_BIT)) && in->op[0].kind != OP_MEM && in->op[1].kind != OP_MEM) {
            o->v[i].deleted = 1;
            changed = 1;
        }
    }
    cg_free(&g);
    return changed;
}


/* ---------- push/pop 折叠 ---------- */
static int touches_rsp(const struct insn *in)
{
    for (int i = 0; i < in->nop; i++)
        if (in->op[i].kind == OP_MEM &&
            (strstr(in->op[i].mem, "rsp") || strstr(in->op[i].mem, "esp")))
            return 1;
    return 0;
}

static int pass_push_pop(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || strcmp(a->mnem, "push") != 0 || a->nop != 1) continue;
        if (a->op[0].kind != OP_REG) continue;
        int R = a->op[0].reg;
        int depth = 1;
        int found = -1;
        int ok = 1;
        for (int j = i + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind != IK_INSN) { ok = 0; break; }
            struct insn *b = &o->v[j].in;
            if (!b->known || b->barrier) { ok = 0; break; }
            if (strcmp(b->mnem, "push") == 0) { depth++; continue; }
            if (strcmp(b->mnem, "pop") == 0) {
                depth--;
                if (depth == 0) { found = j; break; }
                if (depth < 0) { ok = 0; break; }
                continue;
            }
            if (b->wr & (1u << 4)) { ok = 0; break; }   /* 中间改 rsp：栈顶已非被压入的值 */
            if (touches_rsp(b)) { ok = 0; break; }
            if (b->rd & (1u << R)) { ok = 0; break; }
            if (b->wr & (1u << R)) { ok = 0; break; }
        }
        if (!ok || found < 0) continue;
        struct insn *p = &o->v[found].in;
        if (p->nop != 1 || p->op[0].kind != OP_REG || p->op[0].reg != R) continue;
        o->v[i].deleted = 1;
        o->v[found].deleted = 1;
        changed = 1;
        i = found;
    }
    return changed;
}

/* ---------- 比较 → 分支融合 ---------- */
/* cmp/test …; setcc al; movzx eax, al; test eax, eax; jcc L
 * 且 eax 在 jcc 之后不再活跃 → cmp/test …; jcc' L（jcc' 为 setcc 条件或其反）
 * 分支条件直接来自条件码，省掉布尔物化 */
struct ccmap { const char *set; const char *if_true; const char *if_false; };

static const struct ccmap CCMAP[] = {
    {"sete",  "je",  "jne"}, {"setz",  "jz",  "jnz"},
    {"setne", "jne", "je"},  {"setnz", "jnz", "jz"},
    {"setl",  "jl",  "jge"}, {"setle", "jle", "jg"},
    {"setg",  "jg",  "jle"}, {"setge", "jge", "jl"},
    {"setb",  "jb",  "jae"}, {"setc",  "jc",  "jnc"},
    {"setbe", "jbe", "ja"},  {"seta",  "ja",  "jbe"},
    {"setae", "jae", "jb"},  {"setnc", "jnc", "jc"},
    {"sets",  "js",  "jns"}, {"setns", "jns", "js"},
    {"setp",  "jp",  "jnp"}, {"setnp", "jnp", "jp"},
};

static const struct ccmap *cc_lookup(const char *set)
{
    for (size_t i = 0; i < sizeof CCMAP / sizeof CCMAP[0]; i++)
        if (strcmp(CCMAP[i].set, set) == 0) return &CCMAP[i];
    return NULL;
}

static int pass_cmp_branch(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *jcc = &o->v[i].in;
        if (jcc->flow != FLOW_JCC || jcc->nop != 1 || jcc->op[0].kind != OP_SYM) continue;
        int if_true;
        if (strcmp(jcc->mnem, "jz") == 0 || strcmp(jcc->mnem, "je") == 0) if_true = 0;
        else if (strcmp(jcc->mnem, "jnz") == 0 || strcmp(jcc->mnem, "jne") == 0) if_true = 1;
        else continue;
        int ti = prev_live(o, i);
        if (ti < 0 || o->v[ti].kind != IK_INSN) continue;
        struct insn *test = &o->v[ti].in;
        if (strcmp(test->mnem, "test") != 0 || test->nop != 2) continue;
        if (test->op[0].kind != OP_REG || test->op[0].reg != 0) continue;
        if (test->op[1].kind != OP_REG || test->op[1].reg != 0) continue;
        if (test->op[0].bits != test->op[1].bits) continue;
        int mi = prev_live(o, ti);
        if (mi < 0 || o->v[mi].kind != IK_INSN) continue;
        struct insn *movzx = &o->v[mi].in;
        if (strcmp(movzx->mnem, "movzx") != 0 || movzx->nop != 2) continue;
        if (movzx->op[0].kind != OP_REG || movzx->op[0].reg != 0 || movzx->op[0].bits != 32) continue;
        if (movzx->op[1].kind != OP_REG || movzx->op[1].reg != 0 || movzx->op[1].bits != 8) continue;
        int si = prev_live(o, mi);
        if (si < 0 || o->v[si].kind != IK_INSN) continue;
        struct insn *setcc = &o->v[si].in;
        if (setcc->nop != 1 || setcc->op[0].kind != OP_REG) continue;
        if (setcc->op[0].reg != 0 || setcc->op[0].bits != 8) continue;
        const struct ccmap *cc = cc_lookup(setcc->mnem);
        if (!cc) continue;
        if (g.after[i] & 1u) continue;           /* 布尔值在分支后还要用 */
        rewrite(o, i, "    %s %s", if_true ? cc->if_true : cc->if_false, jcc->op[0].text);
        o->v[si].deleted = 1;
        o->v[mi].deleted = 1;
        o->v[ti].deleted = 1;
        changed = 1;
    }
    cg_free(&g);
    return changed;
}

/* ---------- 内存操作数融合 ---------- */
static const char *size_prefix(int bits)
{
    switch (bits) {
        case 8: return "byte ptr ";
        case 16: return "word ptr ";
        case 32: return "dword ptr ";
        case 64: return "qword ptr ";
        default: return NULL;
    }
}

static int mem_has_reg(const struct opnd *m, int reg)
{
    unsigned mask = 0;
    if (m->kind != OP_MEM) return 0;
    regs_in_text(m->mem, &mask);
    return (int)((mask >> reg) & 1u);
}

/* 识别 mov R, [M]（R 为 32/64 位寄存器） */
static int load_of(struct insn *in, int *R, const struct opnd **M)
{
    if (!in->known || strcmp(in->mnem, "mov") != 0 || in->nop != 2) return 0;
    if (in->op[0].kind != OP_REG || in->op[1].kind != OP_MEM) return 0;
    if (in->op[0].bits != 32 && in->op[0].bits != 64) return 0;
    *R = in->op[0].reg;
    *M = &in->op[1];
    return 1;
}

/* A：mov R, [M]; cmp/test R, X; jcc → cmp <宽> ptr [M], X; jcc */
static int pass_mem_cmp(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        int R = 0;
        const struct opnd *M = NULL;
        if (!load_of(&o->v[i].in, &R, &M)) continue;
        if (R == 4 || R == 5 || R == 14) continue;
        if (mem_has_reg(M, R)) continue;
        int wl = o->v[i].in.op[0].bits;
        int j = next_live(o, i + 1);
        if (j < 0 || o->v[j].kind != IK_INSN) continue;
        struct insn *nx = &o->v[j].in;
        if (!nx->known) continue;
        int k = -1;
        int test_form = 0;
        int bits = 0;
        if (strcmp(nx->mnem, "cmp") == 0 && nx->nop == 2 && nx->op[0].kind == OP_REG &&
            nx->op[0].reg == R && nx->op[1].kind != OP_MEM) {
            bits = nx->op[0].bits;               /* 比较宽度：可能窄于装载宽度 */
            k = next_live(o, j + 1);
        } else if (strcmp(nx->mnem, "test") == 0 && nx->nop == 2 && nx->op[0].kind == OP_REG &&
                   nx->op[0].reg == R && nx->op[1].kind == OP_REG && nx->op[1].reg == R) {
            bits = nx->op[0].bits;
            k = next_live(o, j + 1);
            test_form = 1;
        } else {
            continue;
        }
        if (bits > wl) continue;                 /* 消费端比装载宽：高位值不确定 */
        const char *sz = size_prefix(bits);
        if (!sz) continue;
        if (k < 0 || o->v[k].kind != IK_INSN || o->v[k].in.flow != FLOW_JCC) continue;
        if (g.after[k] & (1u << R)) continue;
        char line[192];
        if (test_form) {
            snprintf(line, sizeof line, "    cmp %s%s, 0", sz, M->mem);
        } else {
            if (nx->op[1].kind == OP_IMM) {
                long long v = 0;
                if (!imm_value(nx->op[1].text, &v)) continue;
                if (bits == 32) { if (v < -2147483648LL || v > 4294967295LL) continue; }
                else { if (v < -2147483648LL || v > 2147483647LL) continue; }
            }
            snprintf(line, sizeof line, "    cmp %s%s, %s", sz, M->mem, nx->op[1].text);
        }
        rewrite(o, j, "%s", line);
        o->v[i].deleted = 1;
        changed = 1;
    }
    cg_free(&g);
    return changed;
}

/* ---------- 循环内栈槽提升 ---------- */
/* 对「.Lh: ... jmp .Lh」形式的循环：把只作 32/64 位 mov/cmp 读写的 [rbp-N] 槽提升到
 * 调用者保存寄存器；入口前一基本块装载一次，出口标签处写回一次，循环体内改用寄存器
 * 条件：循环内无 call/ret/未知指令；header 只有一个外部前驱；循环块与出口块无外部前驱
 * 寄存器在循环内未出现、在 header 入口不活跃（调用者保存，无需保存/恢复） */

#define LOOP_MAX_SLOTS 4

struct lslot {
    char key[96];
    int bits;
    int bad;
    int reg;
    int saved;          /* 寄存器在 header 入口活跃：push/pop 保存 */
    int uses;           /* 循环内访问次数（收益判据） */
};

struct lrew { int idx; char line[512]; };
struct lins { int at; char line[512]; };

static int item_insert(struct opt *o, int at, const char *text)
{
    if (o->n == o->cap) {
        int cap = o->cap ? o->cap * 2 : 512;
        struct item *nv = (struct item *)realloc(o->v, (size_t)cap * sizeof *nv);
        if (!nv) { o->fail = 1; return 0; }
        o->v = nv;
        o->cap = cap;
    }
    memmove(&o->v[at + 1], &o->v[at], (size_t)(o->n - at) * sizeof o->v[0]);
    struct item *it = &o->v[at];
    memset(it, 0, sizeof *it);
    it->text = (char *)xmalloc(strlen(text) + 1);
    if (!it->text) { o->fail = 1; return 0; }
    strcpy(it->text, text);
    it->kind = IK_INSN;
    parse_insn(it->text, &it->in);
    o->n++;
    return 1;
}

static int ls_index(struct lslot *v, int *n, const char *key)
{
    for (int i = 0; i < *n; i++)
        if (strcmp(v[i].key, key) == 0) return i;
    if (*n >= LOOP_MAX_SLOTS) return -1;
    struct lslot *s = &v[*n];
    memset(s, 0, sizeof *s);
    snprintf(s->key, sizeof s->key, "%s", key);
    s->bits = 0;
    s->bad = 0;
    s->reg = -1;
    return (*n)++;
}

/* 该指令对 [rbp-N] 槽的访问形式：0 装载、1 存储、2 比较读；-1 不支持 */
static int ls_role(const struct insn *in, int *bits_out)
{
    if (!in->known) return -1;
    if (strcmp(in->mnem, "mov") == 0 && in->nop == 2) {
        if (in->op[0].kind == OP_MEM && in->op[1].kind == OP_REG) {
            *bits_out = in->op[1].bits;
            return 1;
        }
        if (in->op[0].kind == OP_MEM && in->op[1].kind == OP_IMM) {
            *bits_out = in->op[0].bits;
            return 1;
        }
        if (in->op[0].kind == OP_REG && in->op[1].kind == OP_MEM) {
            *bits_out = in->op[0].bits;
            return 0;
        }
        return -1;
    }
    if ((strcmp(in->mnem, "cmp") == 0 || strcmp(in->mnem, "test") == 0) && in->nop == 2) {
        if (in->op[0].kind == OP_MEM && in->op[1].kind != OP_MEM) {
            *bits_out = in->op[0].bits;
            return 2;
        }
        if (in->op[1].kind == OP_MEM && in->op[0].kind == OP_REG) {
            *bits_out = in->op[1].bits ? in->op[1].bits : in->op[0].bits;
            return 2;
        }
        return -1;
    }
    return -1;
}

static int try_promote_loop(struct opt *o, struct cgraph *g, int h, int end)
{
    if (o->v[h].kind != IK_LABEL) return 0;
    int hdr_blk = g->blk_of[h];
    int end_blk = g->blk_of[end];
    if (hdr_blk < 0 || end_blk < hdr_blk) return 0;
    for (int i = h; i <= end; i++) {
        if (o->v[i].deleted) continue;
        if (o->v[i].kind == IK_RAW) { return 0; }
        if (o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        if (!in->known) { return 0; }
        if (strcmp(in->mnem, "call") == 0 || strcmp(in->mnem, "ret") == 0) { return 0; }
        if (in->flow == FLOW_RET || in->flow == FLOW_HLT) return 0;
        if (g->blk_of[i] < hdr_blk || g->blk_of[i] > end_blk) { return 0; }
    }
    /* 外部跳转目标只能是一个出口标签，且紧跟回边 */
    char exit_name[96];
    exit_name[0] = '\0';
    for (int i = h; i <= end; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        if (in->flow != FLOW_JMP && in->flow != FLOW_JCC) continue;
        if (in->nop != 1 || in->op[0].kind != OP_SYM) return 0;
        int target = -1;
        for (int j = 0; j < o->n; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_LABEL) continue;
            size_t ln = strlen(o->v[j].text);
            if (ln && o->v[j].text[ln - 1] == ':') ln--;
            if (ln == strlen(in->op[0].text) && strncmp(o->v[j].text, in->op[0].text, ln) == 0) {
                target = j;
                break;
            }
        }
        if (target < 0) return 0;
        if (target >= h && target <= end) continue;
        if (exit_name[0] && strcmp(exit_name, in->op[0].text) != 0) return 0;
        snprintf(exit_name, sizeof exit_name, "%s", in->op[0].text);
    }
    if (!exit_name[0]) return 0;
    int exit_lbl = -1;
    for (int j = end + 1; j < o->n; j++) {
        if (o->v[j].deleted) continue;
        if (o->v[j].kind != IK_LABEL) return 0;
        size_t ln = strlen(o->v[j].text);
        if (ln && o->v[j].text[ln - 1] == ':') ln--;
        if (ln == strlen(exit_name) && strncmp(o->v[j].text, exit_name, ln) == 0) exit_lbl = j;
        break;
    }
    if (exit_lbl < 0) return 0;
    /* 前驱检查 */
    int ext_in = 0, ext_out = 0, pre_blk = -1;
    {
        int exit_blk = g->blk_of[exit_lbl];
        for (int b = 0; b < g->nb; b++) {
            int src_in = (g->b[b].first >= h && g->b[b].first <= end);
            for (int s = 0; s < g->b[b].nsucc; s++) {
                int t = g->b[b].succ[s];
                if (t < 0) continue;
                int tgt_in = (t >= hdr_blk && t <= end_blk);
                if (tgt_in) {
                    if (!src_in) {
                        if (t != hdr_blk) return 0;
                        ext_in++;
                        pre_blk = b;
                    }
                } else if (t == exit_blk) {
                    if (!src_in) ext_out++;
                }
            }
        }
        if (ext_in != 1 || ext_out != 0 || pre_blk < 0) return 0;
    }
    /* 入口插入点：前驱以 jmp 跳到 header，或直接落进 header */
    int ins_at = -1;
    {
        struct cblk *pb = &g->b[pre_blk];
        struct insn *pin = &o->v[pb->last].in;
        size_t hl = strlen(o->v[h].text);
        if (hl && o->v[h].text[hl - 1] == ':') hl--;
        if (pin->flow == FLOW_JMP) {
            if (strlen(pin->op[0].text) == hl && strncmp(pin->op[0].text, o->v[h].text, hl) == 0)
                ins_at = pb->last;
            else
                return 0;
        } else if (next_live(o, pb->last + 1) == h) {
            ins_at = h;
        } else {
            return 0;
        }
    }
    if (ins_at < 0) return 0;
    /* 收集槽 */
    struct lslot slots[LOOP_MAX_SLOTS];
    int nslots = 0;
    for (int i = h; i <= end; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        for (int k = 0; k < in->nop; k++) {
            if (in->op[k].kind != OP_MEM) continue;
            if (strncmp(in->op[k].mem, "[rbp", 4) != 0) continue;
            int bits = 0;
            int role = ls_role(in, &bits);
            int si = ls_index(slots, &nslots, in->op[k].mem);
            if (si < 0) continue;
            slots[si].uses++;
            if (role < 0 || (bits != 32 && bits != 64)) { slots[si].bad = 1; continue; }
            if (slots[si].bits == 0) slots[si].bits = bits;
            else if (slots[si].bits != bits) slots[si].bad = 1;
        }
    }
    if (nslots == 0) return 0;
    /* 选寄存器；循环体读写 rsp 时不允许用「压栈保存」方案 */
    unsigned touched = 0;
    int rsp_used = 0;
    for (int i = h; i <= end; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        touched |= in->rd | in->wr;
        if ((in->rd | in->wr) & (1u << 4)) rsp_used = 1;
        for (int k = 0; k < in->nop; k++)
            if (in->op[k].kind == OP_MEM && strstr(in->op[k].mem, "rsp")) rsp_used = 1;
    }
    unsigned live_in = g->b[hdr_blk].live_in;
    static const int POOL[] = { 11, 10, 9, 8, 2, 1, 6, 7, 0 };
    int nregs = 0;
    int used_reg[LOOP_MAX_SLOTS];
    for (int s = 0; s < nslots; s++) {
        slots[s].reg = -1;
        slots[s].saved = 0;
        if (slots[s].bad) continue;
        for (size_t k = 0; k < sizeof POOL / sizeof POOL[0]; k++) {
            int r = POOL[k];
            int taken = 0;
            for (int u = 0; u < nregs; u++) if (used_reg[u] == r) taken = 1;
            if (taken) continue;
            if (touched & (1u << r)) continue;
            if (live_in & (1u << r)) {
                /* 压栈保存要 2 条、入口/出口各 1 条：访问次数少时不合算 */
                if (rsp_used || slots[s].uses < 3) continue;
                slots[s].saved = 1;
            } else if (slots[s].uses < 2) {
                continue;                    /* 只访问 1 次：提升反而多 1 条 */
            }
            slots[s].reg = r;
            used_reg[nregs++] = r;
            break;
        }
    }
    int npromoted = 0;
    for (int s = 0; s < nslots; s++) if (slots[s].reg >= 0) npromoted++;
    if (!npromoted) return 0;
    /* 生成改写（先全部生成，失败则整轮放弃） */
    struct lrew rew[512];
    int nrew = 0;
    for (int i = h; i <= end; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        for (int s = 0; s < nslots; s++) {
            if (slots[s].reg < 0) continue;
            int k = -1;
            for (int q = 0; q < in->nop; q++)
                if (in->op[q].kind == OP_MEM && strcmp(in->op[q].mem, slots[s].key) == 0) k = q;
            if (k < 0) continue;
            const char *rn = reg_name(slots[s].reg, slots[s].bits);
            if (!rn) return 0;
            char line[192];
            if (strcmp(in->mnem, "mov") == 0 && in->nop == 2) {
                if (in->op[0].kind == OP_MEM)
                    snprintf(line, sizeof line, "    mov %s, %s", rn, in->op[1].text);
                else
                    snprintf(line, sizeof line, "    mov %s, %s", in->op[0].text, rn);
            } else if ((strcmp(in->mnem, "cmp") == 0 || strcmp(in->mnem, "test") == 0) && in->nop == 2) {
                if (in->op[0].kind == OP_MEM)
                    snprintf(line, sizeof line, "    %s %s, %s", in->mnem, rn, in->op[1].text);
                else
                    snprintf(line, sizeof line, "    %s %s, %s", in->mnem, in->op[0].text, rn);
            } else {
                return 0;
            }
            if (nrew >= (int)(sizeof rew / sizeof rew[0])) return 0;
            rew[nrew].idx = i;
            snprintf(rew[nrew].line, sizeof rew[nrew].line, "%s", line);
            nrew++;
        }
    }
    /* 入口装载 + 出口写回；入口活跃的寄存器先压栈、出口写回后再弹栈 */
    struct lins ins[4 * LOOP_MAX_SLOTS];
    int nins = 0;
    for (int s = 0; s < nslots; s++) {
        if (slots[s].reg < 0 || !slots[s].saved) continue;
        const char *rn = reg_name(slots[s].reg, 64);
        if (!rn) return 0;
        ins[nins].at = ins_at;
        snprintf(ins[nins].line, sizeof ins[nins].line, "    push %s", rn);
        nins++;
    }
    for (int s = 0; s < nslots; s++) {
        if (slots[s].reg < 0) continue;
        const char *rn = reg_name(slots[s].reg, slots[s].bits);
        if (!rn) return 0;
        ins[nins].at = ins_at;
        snprintf(ins[nins].line, sizeof ins[nins].line, "    mov %s, %s", rn, slots[s].key);
        nins++;
    }
    for (int s = 0; s < nslots; s++) {
        if (slots[s].reg < 0) continue;
        const char *rn = reg_name(slots[s].reg, slots[s].bits);
        if (!rn) return 0;
        ins[nins].at = exit_lbl + 1;
        snprintf(ins[nins].line, sizeof ins[nins].line, "    mov %s, %s", slots[s].key, rn);
        nins++;
    }
    for (int s = nslots - 1; s >= 0; s--) {
        if (slots[s].reg < 0 || !slots[s].saved) continue;
        const char *rn = reg_name(slots[s].reg, 64);
        if (!rn) return 0;
        ins[nins].at = exit_lbl + 1;
        snprintf(ins[nins].line, sizeof ins[nins].line, "    pop %s", rn);
        nins++;
    }
    /* 应用：先改写；再按位置倒序插入，同一位置保持原顺序 */
    for (int r = 0; r < nrew; r++) rewrite(o, rew[r].idx, "%s", rew[r].line);
    for (int a = 1; a < nins; a++) {
        struct lins t = ins[a];
        int b = a - 1;
        while (b >= 0 && ins[b].at < t.at) { ins[b + 1] = ins[b]; b--; }
        ins[b + 1] = t;
    }
    for (int a = 0; a < nins; ) {
        int at = ins[a].at;
        int cnt = 0;
        while (a + cnt < nins && ins[a + cnt].at == at) cnt++;
        for (int k = 0; k < cnt; k++)
            if (!item_insert(o, at + k, ins[a + k].line)) return 0;
        a += cnt;
    }
    return 1;
}

struct lcand { int h, end; };

static int lcand_cmp(const void *a, const void *b)
{
    const struct lcand *x = (const struct lcand *)a, *y = (const struct lcand *)b;
    if (x->h != y->h) return x->h - y->h;
    return x->end - y->end;
}

static int pass_loop_regs(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    struct lcand *cand = (struct lcand *)calloc((size_t)(o->n ? o->n : 1), sizeof *cand);
    int ncand = 0;
    if (cand) {
        for (int i = 0; i < o->n; i++) {
            if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
            struct insn *in = &o->v[i].in;
            if (in->flow != FLOW_JMP || in->nop != 1 || in->op[0].kind != OP_SYM) continue;
            int h = -1;
            for (int j = i - 1; j >= 0; j--) {
                if (o->v[j].deleted || o->v[j].kind != IK_LABEL) continue;
                size_t ln = strlen(o->v[j].text);
                if (ln && o->v[j].text[ln - 1] == ':') ln--;
                if (ln == strlen(in->op[0].text) && strncmp(o->v[j].text, in->op[0].text, ln) == 0) { h = j; break; }
            }
            if (h < 0) continue;
            cand[ncand].h = h;
            cand[ncand].end = i;
            ncand++;
        }
        qsort(cand, (size_t)ncand, sizeof *cand, lcand_cmp);
        /* 由外到内尝试；一次只提升一个循环，外层先做（内层随后在下一遍处理） */
        for (int c = 0; c < ncand && !changed; c++) {
            if (c + 1 < ncand && cand[c + 1].h == cand[c].h && cand[c + 1].end > cand[c].end) {
                /* 同一 header 的多个回边：只试最外层（end 最大） */
                continue;
            }
            changed = try_promote_loop(o, &g, cand[c].h, cand[c].end);
        }
        free(cand);
    }
    cg_free(&g);
    return changed;
}

/* ---------- 寄存器复制消除 ---------- */
/* 两条局部规则（活跃性保证临时寄存器不再被读）：
 *  A. mov D, S; cmp/test D, X  -> cmp/test S, X（D 之后不再活跃）
 *  B. mov D, S; <alu> D, X; mov S, D -> <alu> S, X（X 不引用 D，D 之后不再活跃）
 * 循环提升后 mv eax, r11d 这类把槽寄存器搬进累加器的指令由本遍清掉 */
static int alu2_ok(const char *m)
{
    return strcmp(m, "add") == 0 || strcmp(m, "sub") == 0 || strcmp(m, "and") == 0 ||
           strcmp(m, "or") == 0 || strcmp(m, "xor") == 0 || strcmp(m, "imul") == 0 ||
           strcmp(m, "shl") == 0 || strcmp(m, "shr") == 0 || strcmp(m, "sar") == 0;
}

static int pass_reg_forward(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || strcmp(a->mnem, "mov") != 0 || a->nop != 2) continue;
        if (a->op[0].kind != OP_REG || a->op[1].kind != OP_REG) continue;
        if (a->op[0].bits != a->op[1].bits) continue;
        int D = a->op[0].reg, S = a->op[1].reg;
        if (D == S || D == 4 || D == 5 || D == 14) continue;
        int j = next_live(o, i + 1);
        if (j < 0 || o->v[j].kind != IK_INSN) continue;
        struct insn *b = &o->v[j].in;
        if (!b->known) continue;
        if ((strcmp(b->mnem, "cmp") == 0 || strcmp(b->mnem, "test") == 0) && b->nop == 2 &&
            b->op[0].kind == OP_REG && b->op[0].reg == D && b->op[0].bits == a->op[0].bits &&
            !(g.after[j] & (1u << D))) {
            int use_D = (b->op[1].kind == OP_REG && b->op[1].reg == D);
            if (!use_D) {
                const char *rn = reg_name(S, a->op[0].bits);
                if (rn) {
                    rewrite(o, j, "    %s %s, %s", b->mnem, rn, b->op[1].text);
                    o->v[i].deleted = 1;
                    changed = 1;
                }
            }
            continue;
        }
        if (!alu2_ok(b->mnem) || b->nop != 2) continue;
        if (b->op[0].kind != OP_REG || b->op[0].reg != D || b->op[0].bits != a->op[0].bits) continue;
        if (b->op[1].kind == OP_REG && b->op[1].reg == D) continue;
        int k = next_live(o, j + 1);
        if (k < 0 || o->v[k].kind != IK_INSN) continue;
        struct insn *c = &o->v[k].in;
        if (!c->known || strcmp(c->mnem, "mov") != 0 || c->nop != 2) continue;
        if (c->op[0].kind != OP_REG || c->op[0].reg != S || c->op[0].bits != a->op[0].bits) continue;
        if (c->op[1].kind != OP_REG || c->op[1].reg != D) continue;
        if (g.after[k] & (1u << D)) continue;
        const char *rn = reg_name(S, a->op[0].bits);
        if (!rn) continue;
        rewrite(o, j, "    %s %s, %s", b->mnem, rn, b->op[1].text);
        o->v[i].deleted = 1;
        o->v[k].deleted = 1;
        changed = 1;
    }
    cg_free(&g);
    return changed;
}

/* ---------- 寄存器复制回写消除 ----------
 * mov A, X; 直线指令（不写 A/X）; mov X, A → 删除最后一条
 * 64 位 X 在区间内未被改写 */
static int pass_copy_back(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || strcmp(a->mnem, "mov") != 0 || a->nop != 2) continue;
        if (a->op[0].kind != OP_REG || a->op[1].kind != OP_REG) continue;
        if (a->op[0].bits != 64 || a->op[1].bits != 64) continue;
        int A = a->op[0].reg, X = a->op[1].reg;
        if (A == X || A == 4 || A == 5 || A == 14 || X == 4 || X == 5 || X == 14) continue;
        unsigned both = (1u << A) | (1u << X);
        for (int j = i + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind != IK_INSN) break;
            struct insn *b = &o->v[j].in;
            if (!b->known || b->flow != FLOW_NEXT) break;
            if (!(b->wr & both)) continue;
            if (strcmp(b->mnem, "mov") == 0 && b->nop == 2 &&
                b->op[0].kind == OP_REG && b->op[0].reg == X && b->op[0].bits == 64 &&
                b->op[1].kind == OP_REG && b->op[1].reg == A && b->op[1].bits == 64) {
                o->v[j].deleted = 1;
                changed = 1;
            }
            break;
        }
    }
    return changed;
}

/* ---------- 乘法强度削减 ---------- */
/* mov C, K; imul D, C  ->  shl D, log2(K)（K 为 2 的幂）或 imul D, D, K
 * 省掉一次寄存器搬运；条件码在 imul 之后不再活跃（shl 置位方式不同） */
static int pass_imul_imm(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || strcmp(a->mnem, "mov") != 0 || a->nop != 2) continue;
        if (a->op[0].kind != OP_REG || a->op[1].kind != OP_IMM) continue;
        int C = a->op[0].reg;
        if (C == 4 || C == 5 || C == 14) continue;
        long long k = 0;
        if (!imm_value(a->op[1].text, &k)) continue;
        if (k <= 0) continue;
        int n = next_live(o, i + 1);
        if (n < 0 || o->v[n].kind != IK_INSN) continue;
        struct insn *b = &o->v[n].in;
        if (!b->known || strcmp(b->mnem, "imul") != 0 || b->nop != 2) continue;
        if (b->op[0].kind != OP_REG || b->op[1].kind != OP_REG) continue;
        if (b->op[1].reg != C || b->op[0].reg == C) continue;
        if (b->op[0].bits != a->op[0].bits) continue;
        if (g.after[n] & (1u << FLAG_BIT)) continue;
        int pw = -1;
        if ((k & (k - 1)) == 0 && k <= (1LL << 62)) {
            pw = 0;
            long long t = k;
            while (t > 1) { t >>= 1; pw++; }
        }
        char line[512];
        if (pw >= 0 && pw <= 63) {
            snprintf(line, sizeof line, "    shl %s, %d", b->op[0].text, pw);
        } else {
            if (k > 2147483647LL) continue;
            snprintf(line, sizeof line, "    imul %s, %s, %lld", b->op[0].text, b->op[0].text, k);
        }
        rewrite(o, n, "%s", line);
        o->v[i].deleted = 1;
        changed = 1;
    }
    cg_free(&g);
    return changed;
}

/* ---------- 乘 1 强度削减 ---------- */
/* ---------- 乘 1 强度削减 ----------
 * 64 位 imul D, S, 1 / imul D, 1：条件码不活跃时，D==S 删除，D!=S 改 mov D, S
 * 32 位形式保留：写 32 位会清零高 32 位 */
static int pass_imul_one(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || strcmp(a->mnem, "imul") != 0) continue;
        const struct opnd *kimm = NULL;
        int D = -1, S = -1;
        if (a->nop == 2 && a->op[0].kind == OP_REG && a->op[0].bits == 64 &&
            a->op[1].kind == OP_IMM) {
            D = S = a->op[0].reg;
            kimm = &a->op[1];
        } else if (a->nop == 3 && a->op[0].kind == OP_REG && a->op[0].bits == 64 &&
                   a->op[1].kind == OP_REG && a->op[1].bits == 64 &&
                   a->op[2].kind == OP_IMM) {
            D = a->op[0].reg;
            S = a->op[1].reg;
            kimm = &a->op[2];
        } else {
            continue;
        }
        long long k = 0;
        if (!imm_value(kimm->text, &k) || k != 1) continue;
        if (D == 4 || D == 5 || D == 14) continue;
        if (g.after[i] & (1u << FLAG_BIT)) continue;
        if (D == S) {
            o->v[i].deleted = 1;
        } else {
            rewrite(o, i, "    mov %s, %s", a->op[0].text, a->op[1].text);
        }
        changed = 1;
    }
    cg_free(&g);
    return changed;
}

/* ---------- 下标缩放折叠 ---------- */
/* imul R, R, K; add B, R（K = 2/4/8）→ lea B, [B + R*K]
 * 数组/元素下标每处省一条指令；条件：R 在 add 之后不再活跃（lea 不改 R）、
 * 条件码在 add 之后不再活跃（lea 不改标志）、B 与 R 都非 rsp/rbp/r14 */
static int pass_lea_index(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || strcmp(a->mnem, "imul") != 0) continue;
        /* 两种形态：imul R, K 与 imul R, R, K（后半是码生常用的三操作数形态） */
        int R = -1;
        const struct opnd *kimm = NULL;
        if (a->nop == 2 && a->op[0].kind == OP_REG && a->op[1].kind == OP_IMM) {
            R = a->op[0].reg;
            kimm = &a->op[1];
        } else if (a->nop == 3 && a->op[0].kind == OP_REG && a->op[1].kind == OP_REG &&
                   a->op[2].kind == OP_IMM && a->op[0].reg == a->op[1].reg) {
            R = a->op[0].reg;
            kimm = &a->op[2];
        } else {
            continue;
        }
        if (R == 4 || R == 5 || R == 14) continue;
        if (a->op[0].bits != 64) continue;
        long long k = 0;
        if (!imm_value(kimm->text, &k)) continue;
        if (k != 2 && k != 4 && k != 8) continue;
        int j = next_live(o, i + 1);
        if (j < 0 || o->v[j].kind != IK_INSN) continue;
        struct insn *b = &o->v[j].in;
        if (!b->known || strcmp(b->mnem, "add") != 0 || b->nop != 2) continue;
        if (b->op[0].kind != OP_REG || b->op[1].kind != OP_REG) continue;
        int B = b->op[0].reg;
        if (b->op[1].reg != R || B == 4 || B == 5 || B == 14) continue;
        if (b->op[0].bits != 64) continue;
        if (g.after[j] & (1u << R)) continue;
        if (g.after[j] & (1u << FLAG_BIT)) continue;
        const char *bn = reg_name(B, 64), *rn = reg_name(R, 64);
        if (!bn || !rn) continue;
        rewrite(o, j, "    lea %s, [%s + %s*%lld]", bn, bn, rn, k);
        o->v[i].deleted = 1;
        changed = 1;
    }
    cg_free(&g);
    return changed;
}

/* ---------- 左操作数延迟装载 ---------- */
/* mov D, S; push D; <RHS，结果在 D 或别的寄存器>; pop D; <op> D, C
 * → 删除 mov/push，把 pop D 改成 mov D, S（RHS 之后再装载左操作数）
 * 条件：RHS 内无 call / 标签 / [rsp] 引用、不改写 S、对 D 的第一次访问是写
 * 嵌套 push/pop 用深度计数配对 */
static int pass_lhs_delay(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (!a->known || strcmp(a->mnem, "mov") != 0 || a->nop != 2) continue;
        if (a->op[0].kind != OP_REG) continue;
        int D = a->op[0].reg;
        if (D == 4 || D == 5 || D == 14) continue;
        const struct opnd *src = &a->op[1];
        if (src->kind != OP_REG && src->kind != OP_MEM && src->kind != OP_IMM) continue;
        int S = (src->kind == OP_REG) ? src->reg : -1;
        if (S == D) continue;
        /* 源是栈/内存操作数时，它的地址寄存器在区内不能被改写 */
        unsigned src_addr = 0;
        if (src->kind == OP_MEM) addr_regs(src, &src_addr);
        if (src_addr & (1u << D)) continue;
        int p = next_live(o, i + 1);
        if (p < 0 || o->v[p].kind != IK_INSN) continue;
        struct insn *push = &o->v[p].in;
        if (!push->known || strcmp(push->mnem, "push") != 0 || push->nop != 1) continue;
        if (push->op[0].kind != OP_REG || push->op[0].reg != D) continue;
        int depth = 0;
        int seen_write = 0;
        int bad = 0;
        int pop_at = -1;
        for (int j = next_live(o, p + 1); j >= 0 && !bad; j = next_live(o, j + 1)) {
            if (o->v[j].kind != IK_INSN) { bad = 1; break; }     /* 标签：放弃 */
            struct insn *in = &o->v[j].in;
            if (!in->known) { bad = 1; break; }
            if (in->flow != FLOW_NEXT) { bad = 1; break; }            /* 区内不允许跳转 */
            if (strcmp(in->mnem, "call") == 0) { bad = 1; break; }
            for (int q = 0; q < in->nop; q++)
                if (in->op[q].kind == OP_MEM && strstr(in->op[q].mem, "rsp")) { bad = 1; break; }
            if (bad) break;
            if (S >= 0 && (in->wr & (1u << S))) { bad = 1; break; }   /* S 被改写 */
            /* 区内任何对 D 的读（含 push D）都发生在写入之前 ⇒ 用到被延迟掉的旧值 */
            if (!seen_write && (in->rd & (1u << D))) { bad = 1; break; }
            if (in->wr & (1u << D)) seen_write = 1;
            if (src_addr && (in->wr & src_addr)) { bad = 1; break; }   /* 源的地址寄存器被改写 */
            /* 源是栈槽时：区内任何对同一槽的访问都可能改写它 */
            if (S < 0 && src->kind == OP_MEM) {
                for (int q = 0; q < in->nop; q++)
                    if (in->op[q].kind == OP_MEM && strcmp(in->op[q].mem, src->mem) == 0) { bad = 1; break; }
                if (bad) break;
            }
            if (strcmp(in->mnem, "push") == 0) { depth++; continue; }
            if (strcmp(in->mnem, "pop") == 0) {
                if (depth > 0) { depth--; continue; }
                if (in->nop == 1 && in->op[0].kind == OP_REG && in->op[0].reg == D) { pop_at = j; }
                break;
            }

        }
        if (bad || pop_at < 0) continue;
        char line[192];
        snprintf(line, sizeof line, "    mov %s, %s", reg_name(D, a->op[0].bits), src->text);
        rewrite(o, pop_at, "%s", line);
        o->v[i].deleted = 1;
        o->v[p].deleted = 1;
        changed = 1;
        i = pop_at;
    }
    return changed;
}

static int norm_rbp_slot(const char *mem, char *out, size_t cap, int *off_out)
{
    size_t o = 0;
    if (strncmp(mem, "[rbp", 4) != 0) return 0;
    for (const char *p = mem; *p && o + 1 < cap; p++) {
        if (*p == ' ' || *p == '\t') continue;
        out[o++] = *p;
    }
    out[o] = 0;
    const char *q = out + 4;
    int off = 0;
    if (*q == '-' || *q == '+') {
        int neg = (*q == '-');
        q++;
        off = atoi(q);
        if (neg) off = -off;
    }
    *off_out = off;
    return 1;
}

/* ---------- 循环不变量外提 ---------- */
/* 循环内「纯、无标志影响」的指令（mov 立即数/寄存器、lea）在源寄存器循环不变、
 * 目标寄存器在循环内别处不写、且循环内无 call/未知指令时，提到循环前的入口基本块
 * 只搬不改标志的指令：搬动后条件码的时序会变
 *
 * 目标寄存器在循环头入口活跃（live-in）时不能提：外提后它在进入循环前就被改写，
 * 而条件执行路径、循环零次执行后的出口读到的都是「进循环之前」的旧值
 * 两处典型错编都出在这里：
 *  - bool ok = true; for (n...) { if (...) { ok = false; } } —— 条件赋值的
 *    ok = false 被提到内层 preheader、恒执行 ⇒ ok 恒 false（嵌套循环里外层变量被污染）
 *  - while (c < 0) { r = 7; } —— 零次执行的循环把 r = 7 外提，改掉了 r 的旧值
 * 每次成功外提后重建 CFG 与活跃性：插入指令会让后续索引整体移位 */
static int pass_licm(struct opt *o)
{
    int any = 0;
    for (;;) {
        struct cgraph g;
        int hoisted = 0;
        if (!build_cfg(o, &g)) { cg_free(&g); return any; }
        if (!compute_liveness(o, &g)) { cg_free(&g); return any; }
        for (int i = 0; i < o->n && !hoisted; i++) {
            if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
            struct insn *in = &o->v[i].in;
            if (in->flow != FLOW_JMP || in->nop != 1 || in->op[0].kind != OP_SYM) continue;
            int h = -1;
            for (int j = i - 1; j >= 0; j--) {
                if (o->v[j].deleted || o->v[j].kind != IK_LABEL) continue;
                size_t ln = strlen(o->v[j].text);
                if (ln && o->v[j].text[ln - 1] == ':') ln--;
                if (ln == strlen(in->op[0].text) && strncmp(o->v[j].text, in->op[0].text, ln) == 0) { h = j; break; }
            }
            if (h < 0 || h >= i) continue;
            int hdr_blk = g.blk_of[h];
            if (hdr_blk < 0) continue;
            /* 循环头基本块的入口活跃集：候选的目标寄存器若在这里活跃，
             * 说明循环外/其它路径读到的是「本次执行之前」的旧值，外提会改写它 */
            unsigned hdr_live = g.b[hdr_blk].live_in;
            /* 循环体：h..i；统计写入的寄存器，拒绝 call/未知/跳转出循环 */
            unsigned written = 0;
            int bad = 0;
            for (int j = h; j <= i && !bad; j++) {
                if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
                struct insn *b = &o->v[j].in;
                if (!b->known) { bad = 1; break; }
                if (strcmp(b->mnem, "call") == 0) { bad = 1; break; }
                if (b->flow == FLOW_JMP || b->flow == FLOW_JCC) {
                    if (b->nop != 1 || b->op[0].kind != OP_SYM) { bad = 1; break; }
                    /* 出口跳转允许，只要目标在循环外且是唯一出口；简单起见只在目标即 h 后面那个标签时放行 */
                }
                written |= b->wr;
            }
            if (bad) continue;
            /* 找入口基本块：h 前一条指令（必须是无条件跳到这里或直接落入） */
            int prev = -1;
            for (int j = h - 1; j >= 0; j--)
                if (!o->v[j].deleted) { prev = j; break; }
            int hoist_at = -1;
            if (prev >= 0 && o->v[prev].kind == IK_INSN) {
                struct insn *pb = &o->v[prev].in;
                if (pb->flow == FLOW_JMP) {
                    size_t ln = strlen(o->v[h].text);
                    if (ln && o->v[h].text[ln - 1] == ':') ln--;
                    if (strlen(pb->op[0].text) == ln && strncmp(pb->op[0].text, o->v[h].text, ln) == 0)
                        hoist_at = prev;
                    else
                        continue;
                } else if (pb->flow == FLOW_NEXT) {
                    hoist_at = h;
                }
            }
            if (hoist_at < 0) continue;
            for (int j = h + 1; j < i && !hoisted; j++) {
                if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
                struct insn *b = &o->v[j].in;
                if (!b->known) continue;
                /* 只看无标志影响的形态 */
                int pure = 0;
                int slot_load = 0;
                if (strcmp(b->mnem, "mov") == 0 && b->nop == 2 && b->op[0].kind == OP_REG) {
                    if (b->op[1].kind == OP_IMM) pure = 1;
                    else if (b->op[1].kind == OP_REG) pure = 1;
                    else if (b->op[1].kind == OP_MEM && strncmp(b->op[1].mem, "[rbp", 4) == 0) {
                        pure = 1;                 /* rbp 相对槽：不会 fault */
                        slot_load = 1;
                    }
                } else if (strcmp(b->mnem, "lea") == 0 && b->nop == 2 && b->op[0].kind == OP_REG) {
                    pure = 1;
                }
                if (!pure) continue;
                int dst = b->op[0].reg;
                if (dst == 4 || dst == 5 || dst == 14) continue;
                /* 目标寄存器活到循环入口：外提把旧值提前覆盖，循环外或跳过路径会读到错值 */
                if (hdr_live & (1u << dst)) continue;
                /* 目标寄存器在循环内「别处」被写（本指令自己那次不算） */
                {
                    unsigned others = 0;
                    for (int q = h; q <= i; q++) {
                        if (q == j || o->v[q].deleted || o->v[q].kind != IK_INSN) continue;
                        others |= o->v[q].in.wr;
                    }
                    if (others & (1u << dst)) continue;
                }
                unsigned srcs = 0;
                for (int q = 1; q < b->nop; q++) {
                    if (b->op[q].kind == OP_REG) srcs |= 1u << b->op[q].reg;
                    addr_regs(&b->op[q], &srcs);
                }
                if (srcs & written) continue;                 /* 源非循环不变量 */
                if (b->op[1].kind == OP_MEM && !slot_load) continue;   /* 其它内存读可能 fault */
                if (slot_load) {
                    /* 槽在循环内被写、被取址、或出现任何同址访问都不能提 */
                    char key[32];
                    int off = 0;
                    if (!norm_rbp_slot(b->op[1].mem, key, sizeof key, &off)) continue;
                    int clash = 0;
                    for (int q = h; q <= i && !clash; q++) {
                        if (q == j || o->v[q].deleted || o->v[q].kind != IK_INSN) continue;
                        struct insn *c = &o->v[q].in;
                        for (int t = 0; t < c->nop; t++) {
                            char k2[32];
                            int o2 = 0;
                            if (!norm_rbp_slot(c->op[t].mem, k2, sizeof k2, &o2)) continue;
                            if (strcmp(k2, key) == 0 || (o2 >= off - 256 && o2 <= off + 256)) { clash = 1; break; }
                        }
                    }
                    if (clash) continue;
                }
                char line[256];
                format_insn(line, sizeof line, b);
                int k = hoist_at;
                if (!item_insert(o, k, line)) { cg_free(&g); return any; }
                if (k <= j) j++;                              /* 插入点在其前，索引顺移 */
                o->v[j].deleted = 1;
                hoisted = 1;
                any = 1;
            }
            if (hoisted) break;
        }
        cg_free(&g);
        if (!hoisted) return any;
    }
}

/* ---------- cdqe 折叠 ---------- */
/* mov eax, K; cdqe  →  mov rax, K（K 非负且 < 2^31，mov r64, imm32 就是符号扩展）
 * mov eax, [M]; cdqe → movsxd rax, [M]
 * 两条都是 2 → 1 */
static int pass_cdqe(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        if (!in->known || strcmp(in->mnem, "cdqe") != 0) continue;
        int p = prev_live(o, i);
        if (p < 0 || o->v[p].kind != IK_INSN) continue;
        struct insn *a = &o->v[p].in;
        if (!a->known || strcmp(a->mnem, "mov") != 0 || a->nop != 2) continue;
        if (a->op[0].kind != OP_REG || a->op[0].reg != 0 || a->op[0].bits != 32) continue;
        if (a->op[1].kind == OP_IMM) {
            long long k = 0;
            if (!imm_value(a->op[1].text, &k)) continue;
            if (k < 0 || k > 2147483647LL) continue;
            rewrite(o, p, "    mov rax, %s", a->op[1].text);
            o->v[i].deleted = 1;
            changed = 1;
        } else if (a->op[1].kind == OP_MEM) {
            rewrite(o, p, "    movsxd rax, %s", a->op[1].text);
            o->v[i].deleted = 1;
            changed = 1;
        }
    }
    return changed;
}

/* ---------- 除以常量的强度削减 ---------- */
/* `mov ecx, K; cdq; idiv ecx`（32 位）与 `mov ecx, K; cqo; idiv rcx`（64 位）
 * 在 K 为正常量时改写为魔数乘法 + 移位；K 是 2 的幂时用移位与掩码
 * 商在 rax、余数在 rdx（与原 idiv 一致），只生成仍然活跃的那一侧
 * 魔数用 Granlund-Montgomery 形式：trunc(x/d) = ((x*M) >> (N+s)) - (x >> (N-1))，
 * 其中 M = floor(2^(N+s)/d) + 1；生成前用 __int128 抽样验证，验证不过就退回 idiv */

static int div_magic_ok(unsigned long long M, int s, long long d, int N)
{
    /* 精确判据（非抽样）：M = floor(2^(N+s)/d) + 1，误差 e = M*d - 2^(N+s)
     * 负数侧恒等（推导见实现说明）；正数侧的误差极值点在「小于 2^(N-1) 且
     * x ≡ d-1 (mod d)」的最大 x 上，要求 x*e < 2^(N+s) */
    unsigned __int128 two = ((unsigned __int128)1 << (N + s));
    unsigned __int128 prod = (unsigned __int128)M * (unsigned __int128)d;
    if (prod <= two) return 0;
    unsigned __int128 e = prod - two;
    if (e >= (unsigned __int128)d) return 0;
    unsigned long long L = (((unsigned long long)1) << (N - 1)) - 1;
    unsigned long long r = L % (unsigned long long)d;
    unsigned long long delta = (r + 1) % (unsigned long long)d;   /* 使 xw ≡ d-1 (mod d) */
    unsigned long long xw = L - delta;
    return (unsigned __int128)xw * e < two;
}

/* 为有符号除法 x/d 求 (M, s)；返回 0 表示不适合改写 */
static int div_find_magic(long long d, int N, unsigned long long *M_out, int *s_out)
{
    if (d <= 1) return 0;
    for (int s = 0; s < N; s++) {
        unsigned __int128 num = ((unsigned __int128)1 << (N + s));
        unsigned __int128 M = num / (unsigned __int128)d + 1;
        if (M >= ((unsigned __int128)1 << N)) continue;
        /* 64 位的魔数用 imul（有符号）乘进去，必须落在正数范围 */
        if (N == 64 && M >= ((unsigned __int128)1 << 63)) continue;
        if (!div_magic_ok((unsigned long long)M, s, d, N)) continue;
        *M_out = (unsigned long long)M;
        *s_out = s;
        return 1;
    }
    return 0;
}

/* 生成改写序列；返回条数（<= 0 表示放弃）；R 为可用的暂存寄存器编号 */
static int div_emit(int N, long long d, unsigned long long M, int s, int qlive, int rlive,
                    int R, char seq[][192])
{
    int n = 0;
    int pow2 = ((d & (d - 1)) == 0) && d > 1;
    const char *r64 = reg_name(R, 64);
    if (!r64) return -1;
    char r32[16];
    snprintf(r32, sizeof r32, "%s", reg_name(R, 32) ? reg_name(R, 32) : r64);
    (void)qlive;
    if (pow2) {
        int k = 0;
        while ((1LL << k) < d) k++;
        /* 有符号除法向零截断：余数非简单的 x & (d-1)（负数时要取反），
         * 统一用 r = x - q*d 算；rdx 拿来当临时（它的旧值只是 cdq/cqo 的符号掩码） */
        if (N == 32) {
            if (rlive) snprintf(seq[n++], 192, "    mov %s, eax", r32);
            snprintf(seq[n++], 192, "    mov edx, eax");
            snprintf(seq[n++], 192, "    sar edx, 31");
            snprintf(seq[n++], 192, "    and edx, %lld", d - 1);
            snprintf(seq[n++], 192, "    add eax, edx");
            snprintf(seq[n++], 192, "    sar eax, %d", k);
            if (rlive) {
                snprintf(seq[n++], 192, "    imul edx, eax, %lld", d);
                snprintf(seq[n++], 192, "    sub %s, edx", r32);
                snprintf(seq[n++], 192, "    mov edx, %s", r32);
            }
        } else {
            if (rlive) snprintf(seq[n++], 192, "    mov %s, rax", r64);
            snprintf(seq[n++], 192, "    mov rdx, rax");
            snprintf(seq[n++], 192, "    sar rdx, 63");
            snprintf(seq[n++], 192, "    and rdx, %lld", d - 1);
            snprintf(seq[n++], 192, "    add rax, rdx");
            snprintf(seq[n++], 192, "    sar rax, %d", k);
            if (rlive) {
                snprintf(seq[n++], 192, "    imul rdx, rax, %lld", d);
                snprintf(seq[n++], 192, "    sub %s, rdx", r64);
                snprintf(seq[n++], 192, "    mov rdx, %s", r64);
            }
        }
        return n;
    }
    if (N == 32) {
        /* cdq 被本序列替换掉了，符号掩码要自己算一条 */
        if (rlive) {
            snprintf(seq[n++], 192, "    mov %s, eax", r32);
            snprintf(seq[n++], 192, "    cdq");
            snprintf(seq[n++], 192, "    movsxd rax, eax");
            snprintf(seq[n++], 192, "    mov ecx, %llu", M);
            snprintf(seq[n++], 192, "    imul rax, rcx");
            snprintf(seq[n++], 192, "    sar rax, %d", 32 + s);
            snprintf(seq[n++], 192, "    sub eax, edx");
            snprintf(seq[n++], 192, "    imul edx, eax, %lld", d);
            snprintf(seq[n++], 192, "    sub %s, edx", r32);
            snprintf(seq[n++], 192, "    mov edx, %s", r32);
        } else {
            snprintf(seq[n++], 192, "    cdq");
            snprintf(seq[n++], 192, "    movsxd rax, eax");
            snprintf(seq[n++], 192, "    mov ecx, %llu", M);
            snprintf(seq[n++], 192, "    imul rax, rcx");
            snprintf(seq[n++], 192, "    sar rax, %d", 32 + s);
            snprintf(seq[n++], 192, "    sub eax, edx");
        }
        return n;
    }
    /* N == 64 */
    snprintf(seq[n++], 192, "    mov %s, rax", r64);
    snprintf(seq[n++], 192, "    mov rcx, %llu", M);
    snprintf(seq[n++], 192, "    imul rcx");
    if (s > 0) snprintf(seq[n++], 192, "    sar rdx, %d", s);
    snprintf(seq[n++], 192, "    mov rax, rdx");
    snprintf(seq[n++], 192, "    mov rdx, %s", r64);
    snprintf(seq[n++], 192, "    sar rdx, 63");
    snprintf(seq[n++], 192, "    sub rax, rdx");
    if (rlive) {
        snprintf(seq[n++], 192, "    imul rdx, rax, %lld", d);
        snprintf(seq[n++], 192, "    sub %s, rdx", r64);
        snprintf(seq[n++], 192, "    mov rdx, %s", r64);
    } else {
        /* 余数不需要：edx 的值无所谓 */
    }
    return n;
}

static int pass_div_imm(struct opt *o)
{
    struct cgraph g;
    if (!build_cfg(o, &g)) { cg_free(&g); return 0; }
    if (!compute_liveness(o, &g)) { cg_free(&g); return 0; }
    int changed = 0;
    /* 从后往前：插入的指令只会落在已处理过的位置之后，活跃性数据不会失效 */
    for (int i = o->n - 1; i >= 0; i--) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *idiv = &o->v[i].in;
        if (!idiv->known || (strcmp(idiv->mnem, "idiv") != 0)) continue;
        if (idiv->nop != 1 || idiv->op[0].kind != OP_REG) continue;
        int N = idiv->op[0].bits == 64 ? 64 : 32;
        int dreg = idiv->op[0].reg;
        int p = prev_live(o, i);
        if (p < 0 || o->v[p].kind != IK_INSN) continue;
        struct insn *sign = &o->v[p].in;
        if (!sign->known) continue;
        if (N == 32 && strcmp(sign->mnem, "cdq") != 0) continue;
        if (N == 64 && strcmp(sign->mnem, "cqo") != 0) continue;
        /* 常量可能在 cdq/cqo 之前几条（码生会先装除数、再装被除数）：
         * 向前找 mov <dreg>, IMM，且中间没有别的写 dreg 的指令 */
        int m0 = -1;
        {
            int q = p;
            for (int step = 0; step < 6; step++) {
                q = prev_live(o, q);
                if (q < 0 || o->v[q].kind != IK_INSN) break;
                struct insn *b = &o->v[q].in;
                if (!b->known) break;
                if (b->wr & (1u << dreg)) {
                    if (strcmp(b->mnem, "mov") == 0 && b->nop == 2 && b->op[0].kind == OP_REG &&
                        b->op[0].reg == dreg && b->op[1].kind == OP_IMM) { m0 = q; }
                    break;                     /* 找到定义点，或者遇到别的写 dreg */
                }
            }
        }
        if (m0 < 0) continue;
        struct insn *mv = &o->v[m0].in;
        long long d = 0;
        if (!imm_value(mv->op[1].text, &d)) continue;
        if (d <= 1) continue;
        unsigned live = g.after[i];
        if (live & (1u << FLAG_BIT)) continue;            /* 条件码还有用 */
        int qlive = (live & (1u << 0)) != 0;
        int rlive = (live & (1u << 2)) != 0;
        if (!qlive && !rlive) {                            /* 结果没人要：整段删掉 */
            o->v[m0].deleted = 1; o->v[p].deleted = 1; o->v[i].deleted = 1;
            changed = 1;
            continue;
        }
        /* 除数寄存器在 idiv 之后不能还活跃（原序列把它留给后续代码） */
        if (live & (1u << dreg)) continue;
        if (N == 32) {
            if (d > 2147483647LL) continue;
        } else {
            if (d > 2147483647LL) continue;                /* imul 立即数按 imm32 符号扩展 */
        }
        unsigned long long M = 0;
        int s = 0;
        int is_pow2 = ((d & (d - 1)) == 0);
        if (!is_pow2 && !div_find_magic(d, N, &M, &s)) continue;
        /* 暂存寄存器：不在活跃集合里，且非 rax/rcx/rdx */
        int R = -1;
        static const int CAND[] = { 11, 10, 9, 8, 6, 7, 3, 12, 13, 15 };
        for (size_t c = 0; c < sizeof CAND / sizeof CAND[0]; c++) {
            int r = CAND[c];
            if (r == dreg) continue;
            if (live & (1u << r)) continue;
            R = r;
            break;
        }
        if (R < 0) continue;
        char seq[16][192];
        int n = div_emit(N, d, M, s, qlive, rlive, R, seq);
        if (n <= 0) continue;
        /* 常量装载点删除；序列从 cdq/cqo 处开始，其余插到 idiv 之后 */
        o->v[m0].deleted = 1;
        rewrite(o, p, "%s", seq[0]);
        if (n > 1) rewrite(o, i, "%s", seq[1]);
        else o->v[i].deleted = 1;
        for (int k = 2; k < n; k++) {
            if (!item_insert(o, i + 1 + (k - 2), seq[k])) return changed;
        }
        changed = 1;
    }
    cg_free(&g);
    return changed;
}

/* ---------- 控制流整理 ---------- */
/* jmp 到下一条标签 → 删 jmp；无条件转移之后的指令（到下一个标签前）不可达 → 删 */
static int is_terminator(const struct insn *in)
{
    if (strcmp(in->mnem, "jmp") == 0 || strcmp(in->mnem, "ret") == 0 || strcmp(in->mnem, "hlt") == 0)
        return 1;
    return 0;
}

/* ---------- 省略帧指针（叶函数收紧调用开销） ----------
 *
 * 码生固定发射 push rbp / mov rbp, rsp ... leave；对「没有 push/pop、没有异常帧、
 * 所有 rbp 只作 [rbp-N] 基址」的函数，可以改成纯 rsp 相对寻址：
 *   push rbp / mov rbp,rsp 删掉；sub rsp,K 改成 sub rsp,K+8
 *   [rbp-N] 在 sub 之前改写成 [rsp-(N+8)]、之后改写成 [rsp+(K-N)]
 *   leave 改写成 add rsp,K+8
 * 栈对齐不变：入口 rsp ≡ 8 (mod 16)，减 K+8 后 ≡ 0（K 是 16 的倍数）
 * 省掉 push/mov/leave 三条指令/次调用，并且让 rbp 保持空闲 */

static int rbp_disp(const char *mem, long long *out)
{
    /* 返回 1 表示是 rbp 基址；*out = 位移（正数 = 栈上传参）；非 rbp 返回 0 */
    const char *p = strstr(mem, "rbp");
    if (!p) return 0;
    p += 3;
    while (*p == ' ') p++;
    if (*p == '-') {
        p++;
        while (*p == ' ') p++;
        *out = -strtoll(p, NULL, 10);
        return 1;
    }
    if (*p == '+') {
        p++;
        while (*p == ' ') p++;
        *out = strtoll(p, NULL, 10);
        return 1;
    }
    *out = 0;
    return 1;
}

/* 把 s 里的 "rbp±N" 换成 "rsp±M"；返回 1 成功 */
static int remap_rbp_to_rsp(char *s, size_t cap, long long m)
{
    char *p = strstr(s, "rbp");
    if (!p) return 0;
    char *q = p + 3;
    while (*q == ' ') q++;
    if (*q == '-' || *q == '+') {
        q++;
        while (*q == ' ') q++;
        while (*q >= '0' && *q <= '9') q++;
    }
    char rep[48];
    if (m > 0) snprintf(rep, sizeof rep, "rsp + %lld", m);
    else if (m < 0) snprintf(rep, sizeof rep, "rsp - %lld", -m);
    else snprintf(rep, sizeof rep, "rsp");
    char out[192];
    snprintf(out, sizeof out, "%.*s%s%s", (int)(p - s), s, rep, q);
    if (strlen(out) >= cap) return 0;
    snprintf(s, cap, "%s", out);
    return 1;
}

static const char *label_text(const struct item *it, char *buf, size_t cap);
static int is_handler_label(const char *t);

static int pass_frame_ptr(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) continue;
        char fname[128];
        label_text(&o->v[i], fname, sizeof fname);
        if (fname[0] == '.' || is_handler_label(fname)) continue;
        int pushi = next_live(o, i + 1);
        /* 槽提升把 callee-saved 寄存器的保存压在序言最前面 */
        int pre_reg[4];
        int npre = 0;
        while (pushi >= 0 && npre < 4 && o->v[pushi].kind == IK_INSN) {
            struct insn *pp = &o->v[pushi].in;
            if (!pp->known || strcmp(pp->mnem, "push") != 0 || pp->nop != 1 ||
                pp->op[0].kind != OP_REG) break;
            int pre = pp->op[0].reg;
            if (pre != 3 && pre != 12 && pre != 13 && pre != 15) break;
            pre_reg[npre++] = pre;
            pushi = next_live(o, pushi + 1);
        }
        if (pushi < 0 || o->v[pushi].kind != IK_INSN) continue;
        struct insn *pi = &o->v[pushi].in;
        if (!pi->known || strcmp(pi->mnem, "push") != 0 || pi->nop != 1 ||
            pi->op[0].kind != OP_REG || pi->op[0].reg != 5) continue;
        int movi = next_live(o, pushi + 1);
        if (movi < 0 || o->v[movi].kind != IK_INSN) continue;
        struct insn *mi = &o->v[movi].in;
        if (!mi->known || strcmp(mi->mnem, "mov") != 0 || mi->nop != 2 ||
            mi->op[0].kind != OP_REG || mi->op[0].reg != 5 ||
            mi->op[1].kind != OP_REG || mi->op[1].reg != 4) continue;
        int end = -1;
        for (int j = movi + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind == IK_RAW) { end = j; break; }
            if (o->v[j].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[j], nm, sizeof nm);
            if (is_handler_label(nm) || nm[0] != '.') { end = j; break; }   /* 函数帧清理块另算 */
        }
        if (end < 0) continue;
        int subidx = -1;
        long long K = 0;
        int bad = 0;
        int nleave = 0;
        int pop_need = 0;
        for (int j = movi + 1; j < end && !bad; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (!in->known) { bad = 1; break; }
            if (pop_need > 0) {
                /* 槽提升的弹栈：紧跟 leave，按压栈的逆序 */
                if (strcmp(in->mnem, "pop") != 0 || in->nop != 1 || in->op[0].kind != OP_REG ||
                    in->op[0].reg != pre_reg[pop_need - 1]) { bad = 1; break; }
                pop_need--;
                continue;
            }
            /* 有调用就必须保留 rbp 链：被调方抛出时运行时靠它回绕 */
            if (strcmp(in->mnem, "call") == 0) { bad = 1; break; }
            if (strcmp(in->mnem, "push") == 0 || strcmp(in->mnem, "pop") == 0) { bad = 1; break; }
            if (strcmp(in->mnem, "leave") == 0) { nleave++; pop_need = npre; continue; }
            if (strcmp(in->mnem, "sub") == 0 && in->nop == 2 && in->op[0].kind == OP_REG &&
                in->op[0].reg == 4) {
                long long v = 0;
                if (subidx >= 0 || in->op[1].kind != OP_IMM || !imm_value(in->op[1].text, &v) ||
                    v < 16 || (v % 16) != 0) { bad = 1; break; }
                subidx = j;
                K = v;
                continue;
            }
            if (in->wr & (1u << 4)) { bad = 1; break; }    /* 其它改 rsp 的指令 */
            if (in->wr & (1u << 5)) { bad = 1; break; }    /* 写 rbp */
            for (int k = 0; k < in->nop && !bad; k++) {
                if (in->op[k].kind == OP_REG && in->op[k].reg == 5) { bad = 1; break; }
                if (in->op[k].kind != OP_MEM) continue;
                long long disp0 = 0;
                if (!rbp_disp(in->op[k].mem, &disp0)) {
                    if (strstr(in->op[k].mem, "rsp")) { bad = 1; break; }   /* 已经用了 rsp 相对 */
                    continue;
                }
                if (disp0 > 0) { bad = 1; break; }          /* 栈上传参：不能去掉帧指针 */
            }
        }
        if (bad || nleave == 0) continue;
        if (subidx < 0) {
            /* 没有分配帧（槽都被前面的 pass 删光了）：只要没有 rbp 引用、没有 call，
             * 就把 push/mov/leave 一起去掉 */
            int has_call0 = 0;
            int rbp_use = 0;
            for (int j = movi + 1; j < end; j++) {
                if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
                struct insn *in = &o->v[j].in;
                if (strcmp(in->mnem, "call") == 0) has_call0 = 1;
                for (int k = 0; k < in->nop; k++) {
                    if (in->op[k].kind == OP_REG && in->op[k].reg == 5) rbp_use = 1;
                    if (in->op[k].kind == OP_MEM && strstr(in->op[k].mem, "rbp")) rbp_use = 1;
                }
            }
            if (has_call0 || rbp_use) continue;
            o->v[pushi].deleted = 1;
            o->v[movi].deleted = 1;
            for (int j = movi + 1; j < end; j++) {
                if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
                if (strcmp(o->v[j].in.mnem, "leave") == 0) o->v[j].deleted = 1;
            }
            changed = 1;
            i = movi;
            continue;
        }
        /* 变换：删 push/mov，sub 加 8，改址，leave → add */
        /* sub 提到最前面（复用 push 的位置）：之后所有引用都在 sub 之后，
         * 不会往红区写，offset 公式也统一成 K - N */
        {
            char line[192];
            snprintf(line, sizeof line, "    sub rsp, %lld", K + 8);
            rewrite(o, pushi, "%s", line);
        }
        o->v[movi].deleted = 1;
        o->v[subidx].deleted = 1;
        for (int j = movi + 1; j < end; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (strcmp(in->mnem, "leave") == 0) {
                char line[192];
                snprintf(line, sizeof line, "    add rsp, %lld", K + 8);
                rewrite(o, j, "%s", line);
                continue;
            }
            if (j == subidx || j == pushi) continue;
            int touched = 0;
            for (int k = 0; k < in->nop; k++) {
                if (in->op[k].kind != OP_MEM) continue;
                long long n = 0;
                if (!rbp_disp(in->op[k].mem, &n)) continue;
                long long m = K + n;
                if (!remap_rbp_to_rsp(in->op[k].text, sizeof in->op[k].text, m)) { touched = -1; break; }
                if (in->op[k].mem[0]) remap_rbp_to_rsp(in->op[k].mem, sizeof in->op[k].mem, m);
                touched = 1;
            }
            if (touched < 0) continue;
            if (touched) {
                char line[256];
                format_insn(line, sizeof line, in);
                rewrite(o, j, "%s", line);
            }
        }

        changed = 1;
        i = movi;
    }
    return changed;
}

/* 帧指针省略之后的收尾：删掉只写不读的 [rsp+M] 槽；栈完全不用的函数整帧去掉 */
static int pass_rsp_slots(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) continue;
        char fname[128];
        label_text(&o->v[i], fname, sizeof fname);
        if (fname[0] == '.' || is_handler_label(fname)) continue;
        int first = next_live(o, i + 1);
        if (first < 0) continue;
        int end = -1;
        for (int j = first + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind == IK_RAW) { end = j; break; }
            if (o->v[j].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[j], nm, sizeof nm);
            if (is_handler_label(nm) || nm[0] != '.') { end = j; break; }
        }
        if (end < 0) continue;
        int has_call = 0;
        int uses_r14 = 0;
        int unsafe = 0;           /* 栈内容可能被隐式读到：未知指令（syscall）或取栈地址 */
        for (int j = first; j < end && !unsafe; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *g = &o->v[j].in;
            if (!g->known) { unsafe = 1; break; }     /* syscall 等：可能按指针读栈 */
            if (strcmp(g->mnem, "call") == 0) has_call = 1;
            int frame_op = (strcmp(g->mnem, "sub") == 0 || strcmp(g->mnem, "add") == 0) &&
                           g->nop == 2 && g->op[0].kind == OP_REG && g->op[0].reg == 4 &&
                           g->op[1].kind == OP_IMM;
            for (int b = 0; b < g->nop; b++) {
                if (g->op[b].kind == OP_MEM && strstr(g->op[b].mem, "r14")) uses_r14 = 1;
                /* mov rdi, rsp：栈地址被当值取走 */
                if (g->op[b].kind == OP_REG && g->op[b].reg == 4 && !frame_op) { unsafe = 1; break; }
            }
        }
        if (uses_r14 || unsafe) continue;   /* 有异常帧记录或取地址：槽可能被指针间接读到 */
        for (int j = first; j < end; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (strcmp(in->mnem, "mov") != 0 || in->nop != 2 || in->op[0].kind != OP_MEM) continue;
            if (!strstr(in->op[0].mem, "rsp")) continue;
            int read_elsewhere = 0;
            for (int k = first; k < end && !read_elsewhere; k++) {
                if (k == j || o->v[k].deleted || o->v[k].kind != IK_INSN) continue;
                struct insn *g = &o->v[k].in;
                for (int b = 0; b < g->nop; b++)
                    if (g->op[b].kind == OP_MEM && strcmp(g->op[b].mem, in->op[0].mem) == 0) { read_elsewhere = 1; break; }
            }
            if (!read_elsewhere) { o->v[j].deleted = 1; changed = 1; }
        }
        int uses_stack = 0;
        for (int j = first; j < end && !uses_stack; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            for (int b = 0; b < in->nop; b++)
                if (in->op[b].kind == OP_MEM && strstr(in->op[b].mem, "rsp")) { uses_stack = 1; break; }
        }
        if (!uses_stack && !has_call) {
            for (int j = first; j < end; j++) {
                if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
                struct insn *in = &o->v[j].in;
                if ((strcmp(in->mnem, "sub") == 0 || strcmp(in->mnem, "add") == 0) &&
                    in->nop == 2 && in->op[0].kind == OP_REG && in->op[0].reg == 4 &&
                    in->op[1].kind == OP_IMM) {
                    o->v[j].deleted = 1;
                    changed = 1;
                }
            }
        }
    }
    return changed;
}

/* ---------- 形参驻留寄存器（叶函数） ----------
 *
 * 码生把每个形参先落栈（mov [rbp-48], rdi …），用到时再读回来；叶函数里
 * 实参寄存器不会被调用破坏，所以只要「该寄存器在函数体内从不被写」「槽除了
 * 入口那条不再被写、也不被取址」，就能把读改成直接读寄存器，并删掉入口的存储
 * 槽布局：第 0 个形参 [rbp-48]、第 1 个 [rbp-56] …；寄存器 rdi/rsi/rdx/rcx/r8/r9 */

static const int k_param_regs[6] = { 7, 6, 2, 1, 8, 9 };

static int pass_param_regs(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) continue;
        char fname[128];
        label_text(&o->v[i], fname, sizeof fname);
        if (fname[0] == '.' || is_handler_label(fname)) continue;
        int first = next_live(o, i + 1);
        if (first < 0) continue;
        int end = -1;
        for (int j = first + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind == IK_RAW) { end = j; break; }
            if (o->v[j].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[j], nm, sizeof nm);
            if (is_handler_label(nm) || nm[0] != '.') { end = j; break; }
        }
        if (end < 0) continue;
        /* 叶函数：体内没有 call */
        int has_call = 0;
        for (int j = first; j < end && !has_call; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            if (strcmp(o->v[j].in.mnem, "call") == 0) has_call = 1;
        }
        if (has_call) continue;
        int has_label = 0;
        for (int j = first; j < end && !has_label; j++) if (!o->v[j].deleted && o->v[j].kind == IK_LABEL) has_label = 1;

        for (int p = 0; p < 6; p++) {
            char slot[32];
            snprintf(slot, sizeof slot, "[rbp - %d]", 48 + 8 * p);
            char slot2[32];
            snprintf(slot2, sizeof slot2, "[rbp-%d]", 48 + 8 * p);
            const char *cand[2] = { slot, slot2 };
            int store = -1;
            int bad = 0;
            for (int j = first; j < end && !bad; j++) {
                if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
                struct insn *in = &o->v[j].in;
                int is_slot = 0;
                for (int k = 0; k < in->nop; k++)
                    for (int c = 0; c < 2; c++)
                        if (in->op[k].kind == OP_MEM && strcmp(in->op[k].mem, cand[c]) == 0) is_slot = 1;
                if (!is_slot) {
                    /* 寄存器被写就作废 */
                    if (in->wr & (1u << k_param_regs[p])) { bad = 1; break; }
                    continue;
                }
                if (strcmp(in->mnem, "mov") == 0 && in->nop == 2 && in->op[0].kind == OP_MEM &&
                    in->op[1].kind == OP_REG && in->op[1].reg == k_param_regs[p]) {
                    if (store >= 0) { bad = 1; break; }        /* 第二次写槽 */
                    store = j;
                    continue;
                }
                if (strcmp(in->mnem, "lea") == 0) { bad = 1; break; }   /* 取址 */
                if (in->nop >= 1 && in->op[0].kind == OP_MEM) { bad = 1; break; }   /* 写槽 */
            }
            if (bad || store < 0) continue;
            /* 改写读 */
            int rewrote = 0;
            for (int j = first; j < end; j++) {
                if (o->v[j].deleted || o->v[j].kind != IK_INSN || j == store) continue;
                struct insn *in = &o->v[j].in;
                int touched = 0;
                for (int k = 0; k < in->nop; k++) {
                    if (in->op[k].kind != OP_MEM) continue;
                    int match = 0;
                    for (int c = 0; c < 2; c++) if (strcmp(in->op[k].mem, cand[c]) == 0) match = 1;
                    if (!match) continue;
                    int bits = in->op[k].bits;
                    if (bits == 0 && k == 1) bits = in->op[0].bits;
                    if (bits != 8 && bits != 16 && bits != 32 && bits != 64) { touched = -1; break; }
                    const char *rn = reg_name(k_param_regs[p], bits);
                    if (!rn) { touched = -1; break; }
                    copy_text(in->op[k].text, sizeof in->op[k].text, rn);
                    copy_text(in->op[k].mem, sizeof in->op[k].mem, "");
                    in->op[k].kind = OP_REG;
                    in->op[k].reg = k_param_regs[p];
                    in->op[k].bits = bits;
                    touched = 1;
                }
                if (touched < 0) { rewrote = -1; break; }
                if (touched) {
                    char line[256];
                    format_insn(line, sizeof line, in);
                    rewrite(o, j, "%s", line);
                    rewrote++;
                }
            }
            if (rewrote <= 0) continue;
            o->v[store].deleted = 1;
            changed = 1;
        }
    }
    return changed;
}

/* ---------- 布尔物化链折叠 ----------
 *
 * 短路 ||/&& 先被物化成 0/1 再 test 一遍：
 *     cmp X, 32
 *     je  .T
 *     ...
 *     mov eax, 0
 *     jmp .U
 * .T: mov eax, 1
 * .U: test eax, eax
 *     jnz .L
 * 改写成把每个「跳到 .T」的条件跳转直接指向 .L，并删掉 0/1 物化与那对标签：
 *     cmp X, 32
 *     je  .L
 *     ...
 * 前提：.T 只被条件跳转引用、.U 只被那条 jmp 引用、test 的是同一寄存器、
 * 末尾是 jnz/jne（「真」跳走） */

static int pass_bool_chain(struct opt *o)
{
    int changed = 0;
    for (int k = 0; k + 1 < o->n; k++) {
        if (o->v[k].deleted || o->v[k].kind != IK_INSN) continue;
        struct insn *t = &o->v[k].in;
        if (!t->known || strcmp(t->mnem, "test") != 0 || t->nop != 2) continue;
        if (t->op[0].kind != OP_REG || t->op[1].kind != OP_REG) continue;
        if (t->op[0].reg != t->op[1].reg) continue;
        int r = t->op[0].reg;
        int j = next_live(o, k + 1);
        if (j < 0 || o->v[j].kind != IK_INSN) continue;
        struct insn *br = &o->v[j].in;
        if (!br->known || br->flow != FLOW_JCC || br->nop != 1 || br->op[0].kind != OP_SYM) continue;
        if (strcmp(br->mnem, "jnz") != 0 && strcmp(br->mnem, "jne") != 0) continue;
        /* 往前：标签 U、mov R,1、标签 T、jmp U、mov R,0 */
        int u = prev_live(o, k);
        if (u < 0 || o->v[u].kind != IK_LABEL) continue;
        int m1 = prev_live(o, u);
        if (m1 < 0 || o->v[m1].kind != IK_INSN) continue;
        struct insn *one = &o->v[m1].in;
        if (!one->known || strcmp(one->mnem, "mov") != 0 || one->nop != 2) continue;
        if (one->op[0].kind != OP_REG || one->op[0].reg != r || one->op[1].kind != OP_IMM) continue;
        long long v1 = 0;
        if (!imm_value(one->op[1].text, &v1) || v1 != 1) continue;
        int tl = prev_live(o, m1);
        if (tl < 0 || o->v[tl].kind != IK_LABEL) continue;
        int jm = prev_live(o, tl);
        if (jm < 0 || o->v[jm].kind != IK_INSN) continue;
        struct insn *jp = &o->v[jm].in;
        if (!jp->known || jp->flow != FLOW_JMP || jp->nop != 1 || jp->op[0].kind != OP_SYM) continue;
        int m0 = prev_live(o, jm);
        if (m0 < 0 || o->v[m0].kind != IK_INSN) continue;
        struct insn *zero = &o->v[m0].in;
        if (!zero->known || strcmp(zero->mnem, "mov") != 0 || zero->nop != 2) continue;
        if (zero->op[0].kind != OP_REG || zero->op[0].reg != r || zero->op[1].kind != OP_IMM) continue;
        long long v0 = 0;
        if (!imm_value(zero->op[1].text, &v0) || v0 != 0) continue;
        char tname[128], uname[128];
        label_text(&o->v[tl], tname, sizeof tname);
        label_text(&o->v[u], uname, sizeof uname);
        if (strcmp(jp->op[0].text, uname) != 0) continue;      /* jmp 必须跳到 U */
        /* T 只能被条件跳转引用；U 只能被这条 jmp 引用 */
        int ok = 1;
        for (int q = 0; q < o->n && ok; q++) {
            if (o->v[q].deleted || o->v[q].kind != IK_INSN) continue;
            struct insn *in = &o->v[q].in;
            for (int b = 0; b < in->nop; b++) {
                if (in->op[b].kind != OP_SYM) continue;
                if (strcmp(in->op[b].text, tname) == 0 && !(in->flow == FLOW_JCC && q != j)) { ok = 0; break; }
                if (strcmp(in->op[b].text, uname) == 0 && q != jm) { ok = 0; break; }
            }
        }
        if (!ok) continue;
        /* 改写所有跳到 T 的条件跳转 → L */
        for (int q = 0; q < o->n; q++) {
            if (o->v[q].deleted || o->v[q].kind != IK_INSN) continue;
            if (q == j) continue;
            struct insn *in = &o->v[q].in;
            if (in->flow != FLOW_JCC || in->nop != 1 || in->op[0].kind != OP_SYM) continue;
            if (strcmp(in->op[0].text, tname) != 0) continue;
            char line[192];
            snprintf(line, sizeof line, "    %s %s", in->mnem, br->op[0].text);
            rewrite(o, q, "%s", line);
        }
        o->v[m0].deleted = 1;
        o->v[jm].deleted = 1;
        o->v[m1].deleted = 1;
        o->v[k].deleted = 1;
        o->v[j].deleted = 1;
        o->v[tl].deleted = 1;
        o->v[u].deleted = 1;
        changed = 1;
    }
    return changed;
}

/* ---------- 小函数内联 ----------
 *
 * 只内联「单块、无栈、无调用、无标签」的叶函数：函数体里没有 rbp/rsp 内存操作数、
 * 没有 push/pop、不写 callee-saved 寄存器、以 ret 结束、指令数不超过 12
 * 这种函数体只剩寄存器运算，形参按 ABI 已经在 rdi/rsi/... 里、结果在 rax 里，
 * 把 call 换成函数体本身即可（省掉 call/ret 与被调方的帧） */
#define INLINE_MAX_BODY 12
#define INLINE_MAX_CAND 64

struct inline_cand {
    char name[128];
    char line[INLINE_MAX_BODY][192];
    int n;
};

static int inline_collect(struct opt *o, struct inline_cand *out, int max)
{
    int nc = 0;
    for (int i = 0; i < o->n && nc < max; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) continue;
        char nm[128];
        label_text(&o->v[i], nm, sizeof nm);
        if (nm[0] == '.' || is_handler_label(nm)) continue;
        if (strncmp(nm, "__", 2) == 0) continue;
        int first = next_live(o, i + 1);
        if (first < 0) continue;
        int end = -1;
        for (int j = first; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind == IK_RAW) { end = j; break; }
            if (o->v[j].kind != IK_LABEL) continue;
            char t[128];
            label_text(&o->v[j], t, sizeof t);
            if (is_handler_label(t) || t[0] != '.') { end = j; break; }
            break;                                  /* 体内有标签：非单块，放弃 */
        }
        if (end < 0) continue;
        int n = 0;
        int bad = 0;
        int saw_ret = 0;
        for (int j = first; j < end && !bad; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind != IK_INSN) { bad = 1; break; }
            struct insn *in = &o->v[j].in;
            if (!in->known) { bad = 1; break; }
            if (strcmp(in->mnem, "call") == 0) { bad = 1; break; }
            if (strcmp(in->mnem, "push") == 0 || strcmp(in->mnem, "pop") == 0 ||
                strcmp(in->mnem, "leave") == 0) { bad = 1; break; }
            if (in->wr & ((1u << 4) | (1u << 5) | (1u << 3) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 15))) { bad = 1; break; }
            for (int k = 0; k < in->nop; k++)
                if (in->op[k].kind == OP_MEM && (strstr(in->op[k].mem, "rbp") || strstr(in->op[k].mem, "rsp") || strstr(in->op[k].mem, "rip"))) { bad = 1; break; }
            if (bad) break;
            if (in->flow == FLOW_RET) { saw_ret = 1; break; }
            if (in->flow != FLOW_NEXT) { bad = 1; break; }
            if (n >= INLINE_MAX_BODY) { bad = 1; break; }
            copy_text(out[nc].line[n], sizeof out[nc].line[n], o->v[j].text);
            n = n + 1;
        }
        if (bad || !saw_ret || n == 0) continue;
        copy_text(out[nc].name, sizeof out[nc].name, nm);
        out[nc].n = n;
        nc = nc + 1;
    }
    return nc;
}

static int pass_inline(struct opt *o)
{
    struct inline_cand *cand = (struct inline_cand *)calloc(INLINE_MAX_CAND, sizeof(struct inline_cand));
    if (!cand) return 0;
    int nc = inline_collect(o, cand, INLINE_MAX_CAND);
    int changed = 0;
    for (int i = o->n - 1; i >= 0 && nc > 0; i--) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        if (!in->known || strcmp(in->mnem, "call") != 0 || in->nop != 1 || in->op[0].kind != OP_SYM) continue;
        for (int c = 0; c < nc; c++) {
            if (strcmp(in->op[0].text, cand[c].name) != 0) continue;
            rewrite(o, i, "%s", cand[c].line[0]);
            for (int k = 1; k < cand[c].n; k++) item_insert(o, i + k, cand[c].line[k]);
            changed = 1;
            break;
        }
    }
    free(cand);
    return changed;
}
static int pass_flow(struct opt *o)
{
    int changed = 0;
    /* 无条件转移后的不可达指令 */
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        if (!is_terminator(&o->v[i].in)) continue;
        for (int j = i + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind != IK_INSN) break;
            o->v[j].deleted = 1;
            changed = 1;
        }
        i++;
    }
    /* jmp 到紧接着的标签 */
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *a = &o->v[i].in;
        if (strcmp(a->mnem, "jmp") != 0 || a->nop != 1) continue;
        int j = next_live(o, i + 1);
        if (j < 0 || o->v[j].kind != IK_LABEL) continue;
        size_t n = strlen(o->v[j].text);
        if (n && o->v[j].text[n - 1] == ':') n--;
        if (strlen(a->op[0].text) != n || strncmp(o->v[j].text, a->op[0].text, n) != 0) continue;
        o->v[i].deleted = 1;
        changed = 1;
    }
    return changed;
}

/* ---------- 清理帧消除 ---------- */
/* 作用域入口压入 32 B 运行时清理帧（sub rsp,32 起的 8 条链更新），出口弹掉（3 条）
 * 帧只服务异常回绕：块内既无 call 也无跳出块的跳转时，异常不可能在帧存活期间发生,
 * 整对可直接删除；handler 标签 __bsc_N 保留（无人引用） */
static int insn_is(const struct insn *in, const char *m)
{
    return in->known && strcmp(in->mnem, m) == 0;
}

static int is_cleanup_slot(const char *mem)
{
    return strcmp(mem, "[r14]") == 0 || strcmp(mem, "[rip + __cleanup_top]") == 0;
}

/* 识别 8 条入口序列；命中时 *slot_idx = 第一条的序号 */
static int match_frame_push(struct opt *o, int i, int *slot_idx)
{
    int idx[8];
    int k = i;
    for (int n = 0; n < 8; n++) {
        if (k < 0) return 0;
        idx[n] = k;
        if (o->v[k].kind != IK_INSN || o->v[k].deleted) return 0;
        if (n < 7) k = next_live(o, k + 1);
    }
    const struct insn *p0 = &o->v[idx[0]].in;
    const struct insn *p1 = &o->v[idx[1]].in;
    const struct insn *p2 = &o->v[idx[2]].in;
    const struct insn *p3 = &o->v[idx[3]].in;
    const struct insn *p4 = &o->v[idx[4]].in;
    const struct insn *p5 = &o->v[idx[5]].in;
    const struct insn *p6 = &o->v[idx[6]].in;
    const struct insn *p7 = &o->v[idx[7]].in;
    if (!insn_is(p0, "sub") || p0->nop != 2) return 0;
    if (p0->op[0].kind != OP_REG || p0->op[0].reg != 4) return 0;
    if (p0->op[1].kind != OP_IMM || strcmp(p0->op[1].text, "32") != 0) return 0;
    if (!insn_is(p1, "mov") || p1->nop != 2 || p1->op[0].kind != OP_REG || p1->op[0].reg != 0) return 0;
    if (p1->op[1].kind != OP_MEM || !is_cleanup_slot(p1->op[1].mem)) return 0;
    const char *slot = p1->op[1].mem;
    if (!insn_is(p2, "mov") || p2->nop != 2 || p2->op[0].kind != OP_MEM) return 0;
    if (strcmp(p2->op[0].mem, "[rsp]") != 0 || p2->op[1].kind != OP_REG || p2->op[1].reg != 0) return 0;
    if (!insn_is(p3, "mov") || p3->nop != 2 || p3->op[0].kind != OP_MEM) return 0;
    if (strcmp(p3->op[0].mem, "[rsp+8]") != 0 || p3->op[1].kind != OP_REG || p3->op[1].reg != 5) return 0;
    if (!insn_is(p4, "lea") || p4->nop != 2 || p4->op[0].kind != OP_REG || p4->op[0].reg != 0) return 0;
    if (p4->op[1].kind != OP_MEM || !strstr(p4->op[1].mem, "__bsc_")) return 0;
    if (!insn_is(p5, "mov") || p5->nop != 2 || p5->op[0].kind != OP_MEM) return 0;
    if (strcmp(p5->op[0].mem, "[rsp+16]") != 0 || p5->op[1].kind != OP_REG || p5->op[1].reg != 0) return 0;
    if (!insn_is(p6, "mov") || p6->nop != 2 || p6->op[0].kind != OP_REG || p6->op[0].reg != 0) return 0;
    if (p6->op[1].kind != OP_REG || p6->op[1].reg != 4) return 0;
    if (!insn_is(p7, "mov") || p7->nop != 2 || p7->op[0].kind != OP_MEM) return 0;
    if (strcmp(p7->op[0].mem, slot) != 0 || p7->op[1].kind != OP_REG || p7->op[1].reg != 0) return 0;
    *slot_idx = idx[1];   /* 第二条是 mov rax, SLOT */
    return 1;
}

/* 识别 3 条出口序列 */
static int match_frame_pop(struct opt *o, int i, const char *slot)
{
    int a = i;
    int b = next_live(o, a + 1);
    int c = next_live(o, b + 1);
    if (a < 0 || b < 0 || c < 0) return 0;
    if (o->v[a].kind != IK_INSN || o->v[b].kind != IK_INSN || o->v[c].kind != IK_INSN) return 0;
    const struct insn *p0 = &o->v[a].in;
    const struct insn *p1 = &o->v[b].in;
    const struct insn *p2 = &o->v[c].in;
    if (!insn_is(p0, "mov") || p0->nop != 2 || p0->op[0].kind != OP_REG || p0->op[0].reg != 0) return 0;
    if (p0->op[1].kind != OP_MEM || strcmp(p0->op[1].mem, "[rsp]") != 0) return 0;
    if (!insn_is(p1, "mov") || p1->nop != 2 || p1->op[0].kind != OP_MEM) return 0;
    if (strcmp(p1->op[0].mem, slot) != 0 || p1->op[1].kind != OP_REG || p1->op[1].reg != 0) return 0;
    if (!insn_is(p2, "add") || p2->nop != 2 || p2->op[0].kind != OP_REG || p2->op[0].reg != 4) return 0;
    if (p2->op[1].kind != OP_IMM || strcmp(p2->op[1].text, "32") != 0) return 0;
    return 1;
}

static int label_present(struct opt *o, int from, int to, const char *name)
{
    size_t tlen = strlen(name);
    for (int m = next_live(o, from); m >= 0 && m < to; m = next_live(o, m + 1)) {
        if (o->v[m].kind != IK_LABEL) continue;
        size_t llen = strlen(o->v[m].text);
        if (llen && o->v[m].text[llen - 1] == ':') llen--;
        if (llen == tlen && strncmp(o->v[m].text, name, llen) == 0) return 1;
    }
    return 0;
}

/* handler 只有恢复 rbp + 继续回绕时，说明本块没有需要析构的拥有变量 */
static int handler_is_trivial(struct opt *o, const char *mem)
{
    const char *p = strstr(mem, "__bsc_");
    if (!p) return 0;
    char name[64];
    size_t n = 0;
    while (p[n] && p[n] != ']' && p[n] != ' ' && n + 1 < sizeof name) {
        name[n] = p[n];
        n++;
    }
    name[n] = '\0';
    int li = -1;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].kind != IK_LABEL) continue;
        size_t llen = strlen(o->v[i].text);
        if (llen && o->v[i].text[llen - 1] == ':') llen--;
        if (llen == n && strncmp(o->v[i].text, name, n) == 0) { li = i; break; }
    }
    if (li < 0) return 0;
    int i = li;
    for (;;) {
        i = next_live(o, i + 1);
        if (i < 0) return 0;
        if (o->v[i].kind != IK_LABEL) break;
    }
    if (o->v[i].kind != IK_INSN) return 0;
    const struct insn *a = &o->v[i].in;
    if (!insn_is(a, "mov") || a->nop != 2 || a->op[0].kind != OP_REG || a->op[0].reg != 5) return 0;
    if (a->op[1].kind != OP_MEM || strcmp(a->op[1].mem, "[rdi+8]") != 0) return 0;
    int j = next_live(o, i + 1);
    if (j < 0 || o->v[j].kind != IK_INSN) return 0;
    const struct insn *b = &o->v[j].in;
    if (strcmp(b->mnem, "jmp") != 0 || b->nop != 1 || b->op[0].kind != OP_SYM ||
        strcmp(b->op[0].text, "__throw_clean") != 0) return 0;
    int k = next_live(o, j + 1);
    if (k >= 0 && o->v[k].kind == IK_INSN) return 0;
    return 1;
}

static const char *frame_handler(struct opt *o, int i)
{
    int k = i;
    for (int n = 0; n < 8; n++) {
        if (k < 0) return NULL;
        if (o->v[k].kind == IK_INSN) {
            const struct insn *in = &o->v[k].in;
            if (insn_is(in, "lea") && in->nop == 2 && in->op[1].kind == OP_MEM &&
                strstr(in->op[1].mem, "__bsc_"))
                return in->op[1].mem;
        }
        k = next_live(o, k + 1);
    }
    return NULL;
}

/* 每个 item 所属函数是否含 try 帧（sub rsp, 48 / call __setjmp_save）：
 * 含 try 时帧链边界参与落地判定，帧区域内的 call 一律保守保留
 * 先按函数区间判定，再整段标记：帧位置在 try 之前也要保守 */
static int is_handler_like(const char *t)
{
    if (strncmp(t, "__", 2) != 0) return 0;
    const char *us = strrchr(t, '_');
    if (!us || !us[1]) return 0;
    for (const char *p = us + 1; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

static int label_name_of(const struct item *it, char *nm, size_t cap)
{
    size_t n = strlen(it->text);
    if (n && it->text[n - 1] == ':') n--;
    if (n >= cap) n = cap - 1;
    memcpy(nm, it->text, n);
    nm[n] = 0;
    return (int)n;
}

static unsigned char *compute_try_mask(struct opt *o)
{
    size_t n_items = (size_t)(o->n > 0 ? o->n : 1);
    unsigned char *m = (unsigned char *)calloc(n_items, 1);
    if (!m) return NULL;
    int i = 0;
    while (i < o->n) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) { i++; continue; }
        char nm[128];
        label_name_of(&o->v[i], nm, sizeof nm);
        if (is_handler_like(nm) || nm[0] == '.') { i++; continue; }
        /* 函数区间：[i, end) */
        int end = o->n;
        for (int j = i + 1; j < o->n; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_LABEL) continue;
            char nm2[128];
            label_name_of(&o->v[j], nm2, sizeof nm2);
            if (is_handler_like(nm2) || nm2[0] == '.') continue;
            end = j;
            break;
        }
        int has_try = 0;
        for (int j = i; j < end; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (!in->known) continue;
            if (strcmp(in->mnem, "call") == 0 && in->nop == 1 && in->op[0].kind == OP_SYM &&
                strcmp(in->op[0].text, "__setjmp_save") == 0) has_try = 1;
            if (strcmp(in->mnem, "sub") == 0 && in->nop == 2 && in->op[0].kind == OP_REG &&
                in->op[0].reg == 4 && in->op[1].kind == OP_IMM && strcmp(in->op[1].text, "48") == 0) has_try = 1;
        }
        if (has_try)
            for (int j = i; j < end; j++) m[j] = 1;
        i = end;
    }
    return m;
}

static int pass_exc_frame(struct opt *o)
{
    unsigned char *trymask = compute_try_mask(o);
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        int slot_idx = 0;
        if (!match_frame_push(o, i, &slot_idx)) continue;
        const char *slot = o->v[slot_idx].in.op[1].mem;
        int depth = 1;
        int end = -1;
        int bad = 0;
        int ret_dead = 0;
        int label_after_ret = 0;
        int j = i;
        for (;;) {
            j = next_live(o, j + 1);
            if (j < 0) { bad = 1; break; }
            if (o->v[j].kind == IK_LABEL) { if (ret_dead) label_after_ret = 1; continue; }
            if (o->v[j].kind != IK_INSN) continue;
            struct insn *b = &o->v[j].in;
            if (insn_is(b, "hlt")) { bad = 1; break; }
            if (insn_is(b, "call") && (!trymask || trymask[i])) { bad = 1; break; }
            if (strcmp(b->mnem, "ret") == 0) {
                /* 返回路径可能让弹帧代码变成不可达；继续找文本配对的弹帧，
                 * 并记录 ret 之后是否出现过标签（标签之后可能有其它入口） */
                ret_dead = 1;
                label_after_ret = 0;
                continue;
            }
            int tmp = 0;
            if (match_frame_push(o, j, &tmp)) { depth++; continue; }
            if (match_frame_pop(o, j, slot)) {
                depth--;
                if (depth == 0) { end = j; break; }
                continue;
            }
        }
        if (bad || end < 0) continue;
        if (ret_dead && label_after_ret) continue;   /* 弹帧可能从标签处可达：保守保留 */
        const char *handler = frame_handler(o, i);
        if (!handler || !handler_is_trivial(o, handler)) continue;
        for (int k = next_live(o, i + 1); k >= 0 && k < end; k = next_live(o, k + 1)) {
            if (o->v[k].kind != IK_INSN) continue;
            struct insn *b = &o->v[k].in;
            if (b->mnem[0] != 'j') continue;
            if (b->nop != 1 || b->op[0].kind != OP_SYM) { bad = 1; break; }
            if (!label_present(o, i + 1, end, b->op[0].text)) { bad = 1; break; }
        }
        if (bad) continue;
        int k = i;
        for (int n = 0; n < 8; n++) { o->v[k].deleted = 1; k = next_live(o, k + 1); }
        k = end;
        for (int n = 0; n < 3; n++) { o->v[k].deleted = 1; k = next_live(o, k + 1); }
        changed = 1;
    }
    free(trymask);
    return changed;
}

/* ---------- 函数级清理帧消除 ---------- */
/* 函数序言压入 32B 函数清理帧（[rbp-32..rbp-1]），只服务异常回绕；返回前从
 * [rbp-32] 恢复 [r14]；函数体内既无 call 也无跳出函数的跳转时，异常不可能在
 * 该函数存活期间发生：序言 10 条与每个返回点前的 2 条恢复都可删除 */
static int is_handler_label(const char *t)
{
    /* handler 标签一律 `__xxx_<数字>`（bsc/fc/tryland/finf/recvf/ctorf/pd/litf）
     * 运行期函数（__alloc/__free/__throw）没有数字后缀，是真正的函数入口 */
    if (strncmp(t, "__", 2) != 0) return 0;
    const char *us = strrchr(t, '_');
    if (!us || !us[1]) return 0;
    for (const char *p = us + 1; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

static const char *label_text(const struct item *it, char *buf, size_t cap)
{
    size_t n = strlen(it->text);
    if (n && it->text[n - 1] == ':') n--;
    if (n >= cap) n = cap - 1;
    memcpy(buf, it->text, n);
    buf[n] = 0;
    return buf;
}

static int match_func_prologue(struct opt *o, int i, int *slot_idx)
{
    int idx[10];
    int k = i;
    for (int n = 0; n < 10; n++) {
        if (k < 0) return 0;
        idx[n] = k;
        if (o->v[k].kind != IK_INSN || o->v[k].deleted) return 0;
        if (n < 9) k = next_live(o, k + 1);
    }
    const struct insn *p0 = &o->v[idx[0]].in;
    const struct insn *p1 = &o->v[idx[1]].in;
    const struct insn *p2 = &o->v[idx[2]].in;
    const struct insn *p3 = &o->v[idx[3]].in;
    const struct insn *p4 = &o->v[idx[4]].in;
    const struct insn *p5 = &o->v[idx[5]].in;
    const struct insn *p6 = &o->v[idx[6]].in;
    const struct insn *p7 = &o->v[idx[7]].in;
    const struct insn *p8 = &o->v[idx[8]].in;
    const struct insn *p9 = &o->v[idx[9]].in;
    if (!insn_is(p0, "push") || p0->nop != 1 || p0->op[0].kind != OP_REG || p0->op[0].reg != 5) return 0;
    if (!insn_is(p1, "mov") || p1->nop != 2 || p1->op[0].kind != OP_REG || p1->op[0].reg != 5) return 0;
    if (p1->op[1].kind != OP_REG || p1->op[1].reg != 4) return 0;
    if (!insn_is(p2, "mov") || p2->nop != 2 || p2->op[0].kind != OP_REG || p2->op[0].reg != 0) return 0;
    if (p2->op[1].kind != OP_MEM || !is_cleanup_slot(p2->op[1].mem)) return 0;
    if (!insn_is(p3, "mov") || p3->nop != 2 || p3->op[0].kind != OP_MEM) return 0;
    if (strcmp(p3->op[0].mem, "[rbp-32]") != 0 || p3->op[1].kind != OP_REG || p3->op[1].reg != 0) return 0;
    if (!insn_is(p4, "mov") || p4->nop != 2 || p4->op[0].kind != OP_MEM) return 0;
    if (strcmp(p4->op[0].mem, "[rbp-24]") != 0 || p4->op[1].kind != OP_REG || p4->op[1].reg != 5) return 0;
    if (!insn_is(p5, "lea") || p5->nop != 2 || p5->op[0].kind != OP_REG || p5->op[0].reg != 0) return 0;
    if (p5->op[1].kind != OP_MEM || !strstr(p5->op[1].mem, "__fc_")) return 0;
    if (!insn_is(p6, "mov") || p6->nop != 2 || p6->op[0].kind != OP_MEM) return 0;
    if (strcmp(p6->op[0].mem, "[rbp-16]") != 0 || p6->op[1].kind != OP_REG || p6->op[1].reg != 0) return 0;
    if (!insn_is(p7, "mov") || p7->nop != 2 || p7->op[0].kind != OP_REG || p7->op[0].reg != 0) return 0;
    if (p7->op[1].kind != OP_REG || p7->op[1].reg != 5) return 0;
    if (!insn_is(p8, "sub") || p8->nop != 2 || p8->op[0].kind != OP_REG || p8->op[0].reg != 0) return 0;
    if (p8->op[1].kind != OP_IMM || strcmp(p8->op[1].text, "32") != 0) return 0;
    if (!insn_is(p9, "mov") || p9->nop != 2 || p9->op[0].kind != OP_MEM) return 0;
    if (!is_cleanup_slot(p9->op[0].mem) || p9->op[1].kind != OP_REG || p9->op[1].reg != 0) return 0;
    *slot_idx = idx[2];
    return 1;
}

static int pass_func_frame(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) continue;
        char fname[128];
        label_text(&o->v[i], fname, sizeof fname);
        if (fname[0] == '.' || is_handler_label(fname)) continue;
        int first = next_live(o, i + 1);
        if (first < 0) continue;
        int slot_idx = 0;
        if (!match_func_prologue(o, first, &slot_idx)) continue;
        const char *slot = o->v[slot_idx].in.op[1].mem;
        /* 函数体范围：到第一个 handler 标签 / RAW / 下一个函数标签（非 .L） */
        int end = -1;
        for (int j = first + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind == IK_RAW) { end = j; break; }
            if (o->v[j].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[j], nm, sizeof nm);
            if (is_handler_label(nm) || nm[0] != '.') { end = j; break; }
        }
        if (end < 0) continue;
        /* 体内允许 call：函数帧的 handler 只做「恢复 rbp + 继续回绕」，
         * 被调方抛出时少弹一层等价；不允许直接抛出 / hlt / 跳出函数 */
        int bad = 0;
        for (int j = first; j < end && !bad; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (strcmp(in->mnem, "hlt") == 0) { bad = 1; break; }
            if (strcmp(in->mnem, "call") == 0 && in->nop == 1 && in->op[0].kind == OP_SYM &&
                (strncmp(in->op[0].text, "__throw", 7) == 0 || strcmp(in->op[0].text, "__rethrow") == 0)) { bad = 1; break; }
            if (in->flow == FLOW_JMP || in->flow == FLOW_JCC) {
                if (in->nop != 1 || in->op[0].kind != OP_SYM) { bad = 1; break; }
                if (!label_present(o, first, end, in->op[0].text)) { bad = 1; break; }
            }
        }
        if (bad) continue;
        /* 体内仍有清理帧/异常帧时不能删函数帧（返回路径靠函数帧恢复 [r14]） */
        for (int j = first; j < end && !bad; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (strcmp(in->mnem, "sub") == 0 && in->nop == 2 && in->op[0].kind == OP_REG &&
                in->op[0].reg == 4 && in->op[1].kind == OP_IMM &&
                (strcmp(in->op[1].text, "32") == 0 || strcmp(in->op[1].text, "48") == 0)) {
                bad = 1;
                break;
            }
        }
        if (bad) continue;
        /* 区域内 handler 须平凡：被调方抛出时会漏掉这里的析构 */
        for (int j = first; j < end && !bad; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[j], nm, sizeof nm);
            if (!is_handler_label(nm)) continue;
            if (!handler_is_trivial(o, o->v[j].text)) { bad = 1; break; }
        }
        if (bad) continue;
        /* 删除清理帧序言 8 条（push rbp / mov rbp, rsp 保留） */
        int k = next_live(o, first + 1);
        k = next_live(o, k + 1);
        for (int n = 0; n < 8; n++) { o->v[k].deleted = 1; k = next_live(o, k + 1); }
        /* 删除每个返回点的 [r14] 恢复（mov rcx, [rbp-32]; mov SLOT, rcx） */
        for (int j = first; j < end; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *a2 = &o->v[j].in;
            if (!a2->known || strcmp(a2->mnem, "mov") != 0 || a2->nop != 2) continue;
            if (a2->op[0].kind != OP_REG || a2->op[0].reg != 1 || a2->op[0].bits != 64) continue;
            if (a2->op[1].kind != OP_MEM || strcmp(a2->op[1].mem, "[rbp-32]") != 0) continue;
            int nx = next_live(o, j + 1);
            if (nx < 0 || o->v[nx].kind != IK_INSN) continue;
            struct insn *b2 = &o->v[nx].in;
            if (!b2->known || strcmp(b2->mnem, "mov") != 0 || b2->nop != 2) continue;
            if (b2->op[0].kind != OP_MEM || strcmp(b2->op[0].mem, slot) != 0) continue;
            if (b2->op[1].kind != OP_REG || b2->op[1].reg != 1) continue;
            o->v[j].deleted = 1;
            o->v[nx].deleted = 1;
        }
        changed = 1;
    }
    return changed;
}

struct slotuse { char key[32]; int read; int addr; };

static int slot_index(struct slotuse *v, int *n, const char *key)
{
    for (int i = 0; i < *n; i++)
        if (strcmp(v[i].key, key) == 0) return i;
    if (*n >= 256) return -1;
    snprintf(v[*n].key, sizeof v[*n].key, "%s", key);
    v[*n].read = v[*n].addr = 0;
    return (*n)++;
}

#define SLOT_WINDOW 256

/* ---------- 基本块内装载转发 ---------- */
/* 同一基本块内 [rbp-N] 的值已经在某个寄存器里时，重复装载可以改成寄存器搬运，
 * 甚至是同一个寄存器时直接删掉；追踪：槽 -> 寄存器（宽度一致才算）
 * 寄存器被写、调用、标签、未知指令、非 rbp 的指针写都会让记录失效 */
static int pass_load_fwd(struct opt *o)
{
    int changed = 0;
    int i = 0;
    while (i < o->n) {
        if (o->v[i].deleted) { i++; continue; }
        /* 块边界 */
        if (o->v[i].kind == IK_LABEL) { i++; continue; }
        if (o->v[i].kind != IK_INSN) { i++; continue; }
        char hold_key[128][32];
        int hold_reg[128];
        int hold_bits[128];
        int nhold = 0;
        int clear = 0;
        for (int j = i; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind != IK_INSN) break;         /* 标签结束块 */
            struct insn *in = &o->v[j].in;
            int term = (in->flow != FLOW_NEXT);
            if (!in->known) { clear = 1; }
            if (clear || strcmp(in->mnem, "call") == 0) { nhold = 0; clear = 0; }
            char key[32];
            int off = 0;
            /* 装载：mov D, [rbp-N] */
            if (strcmp(in->mnem, "mov") == 0 && in->nop == 2 && in->op[0].kind == OP_REG &&
                in->op[1].kind == OP_MEM && norm_rbp_slot(in->op[1].mem, key, sizeof key, &off) && off <= -40) {
                int D = in->op[0].reg;
                int bits = in->op[0].bits;
                for (int k = 0; k < nhold; k++) {
                    if (strcmp(hold_key[k], key) != 0 || hold_bits[k] != bits) continue;
                    if (hold_reg[k] == D) { o->v[j].deleted = 1; changed = 1; }
                    else {
                        const char *rn = reg_name(hold_reg[k], bits);
                        if (rn) { rewrite(o, j, "    mov %s, %s", in->op[0].text, rn); changed = 1; }
                    }
                    break;
                }
                /* D 被写：失效 */
                if (!o->v[j].deleted) {
                    for (int k = 0; k < nhold; k++)
                        if (hold_reg[k] == D) { hold_key[k][0] = 0; }
                    if (nhold < 128) { snprintf(hold_key[nhold], 32, "%s", key); hold_reg[nhold] = D; hold_bits[nhold] = bits; nhold++; }
                }
                if (term) break;
                continue;
            }
            /* 存储：[rbp-N] <- R */
            if (strcmp(in->mnem, "mov") == 0 && in->nop == 2 && in->op[0].kind == OP_MEM &&
                norm_rbp_slot(in->op[0].mem, key, sizeof key, &off) && off <= -40 &&
                in->op[1].kind == OP_REG) {
                for (int k = 0; k < nhold; k++)
                    if (hold_key[k][0] && strcmp(hold_key[k], key) == 0) hold_key[k][0] = 0;
                if (nhold < 128) {
                    snprintf(hold_key[nhold], 32, "%s", key);
                    hold_reg[nhold] = in->op[1].reg;
                    hold_bits[nhold] = in->op[1].bits;
                    nhold++;
                }
                if (term) break;
                continue;
            }
            /* 其它指令：写过的寄存器失效；非 rbp 内存写保守清空 */
            unsigned wr = in->wr;
            for (int k = 0; k < nhold; k++)
                if (hold_key[k][0] && (wr & (1u << hold_reg[k]))) hold_key[k][0] = 0;
            for (int q = 0; q < in->nop; q++) {
                if (in->op[q].kind != OP_MEM) continue;
                if (strncmp(in->op[q].mem, "[rbp", 4) == 0) continue;
                if (strncmp(in->op[q].mem, "[rsp", 4) == 0) continue;
                if (q == 0 && strcmp(in->mnem, "mov") == 0) { nhold = 0; break; }  /* 指针写 */
            }
            if (term) break;
        }
        i++;
    }
    return changed;
}

static int pass_dead_slots(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) continue;
        char fname[128];
        label_text(&o->v[i], fname, sizeof fname);
        if (fname[0] == '.' || is_handler_label(fname)) continue;
        int start = next_live(o, i + 1);
        if (start < 0) continue;
        int end = o->n;
        for (int j = start; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind == IK_RAW) { end = j; break; }
            if (o->v[j].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[j], nm, sizeof nm);
            if (is_handler_label(nm)) continue;
            if (nm[0] != '.') { end = j; break; }
        }
        int lea_off[64];
        int nlea = 0;
        int saw_unknown = 0;
        char key[32];
        int off = 0;
        for (int j = start; j < end && !saw_unknown; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (!in->known) { saw_unknown = 1; break; }
            if (strcmp(in->mnem, "lea") != 0) continue;
            for (int k = 1; k < in->nop; k++) {
                if (!norm_rbp_slot(in->op[k].mem, key, sizeof key, &off)) continue;
                if (nlea < (int)(sizeof lea_off / sizeof lea_off[0])) lea_off[nlea++] = off;
            }
        }
        if (saw_unknown) { i = end - 1; continue; }
        struct slotuse use[256];
        int nuse = 0;
        for (int j = start; j < end; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            for (int k = 0; k < in->nop; k++) {
                if (!norm_rbp_slot(in->op[k].mem, key, sizeof key, &off)) continue;
                if (off > -40) continue;
                int si = slot_index(use, &nuse, key);
                if (si < 0) continue;
                if (strcmp(in->mnem, "lea") == 0) { use[si].addr = 1; continue; }
                for (int q = 0; q < nlea; q++)
                    if (off >= lea_off[q] - SLOT_WINDOW && off <= lea_off[q] + SLOT_WINDOW) use[si].addr = 1;
                if (!(k == 0 && strcmp(in->mnem, "mov") == 0)) use[si].read = 1;
            }
        }
        for (int j = start; j < end; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (!in->known || strcmp(in->mnem, "mov") != 0 || in->nop != 2) continue;
            if (!norm_rbp_slot(in->op[0].mem, key, sizeof key, &off)) continue;
            if (off > -40) continue;
            int si = -1;
            for (int k = 0; k < nuse; k++) if (strcmp(use[k].key, key) == 0) { si = k; break; }
            if (si < 0 || use[si].read || use[si].addr) continue;
            o->v[j].deleted = 1;
            changed = 1;
        }
        i = end - 1;
    }
    return changed;
}

/* ---------- 叶函数栈槽提升到 callee-saved 寄存器 ----------
 *
 * 码生把形参与局部变量都放在 [rbp-N]，每次使用都读写一遍栈；叶函数体内没有
 * call，异常不会在它存活期间发生，被调方也不会回绕它的帧，因此这些槽可以整体
 * 搬进 callee-saved 寄存器：序言先压栈、每个 leave 之后弹栈，其余位置把
 * [rbp-N] 操作数换成寄存器名
 *
 * 前提：序言是 push rbp / mov rbp, rsp；体内无 call / push / pop / 未知指令，
 * 不出现 r14 与 rbx/r12/r13/r15；rbp 只作 [rbp-N] 基址，槽不被取址、不做索引
 * 跳转目标都在函数内，每个 ret 前面紧跟 leave
 * 槽宽取限定词，没有限定词时取另一操作数的寄存器宽度；同一槽的宽度必须一致
 * 每个寄存器在序言占 1 条、每个返回点占 1 条，访问次数不多于返回点数 + 1 的槽不提 */

#define SLOT_REG_MAX 64
#define SLOT_REG_PROMOTE 4

static const int k_slot_regs[SLOT_REG_PROMOTE] = { 12, 13, 15, 3 };

struct slotreg {
    char key[40];
    long long off;
    int uses;
    int bits;
    int reg;
    int bad;
};

/* [rbp-N] 的位移；1 = 槽、2 = 栈上传参 [rbp+N]、0 = 其它形态（索引 / 取址） */
static int slotreg_disp(const char *mem, long long *off)
{
    if (strncmp(mem, "[rbp", 4) != 0) return 0;
    const char *p = mem + 4;
    while (*p == ' ') p++;
    int neg = 0;
    if (*p == '-') neg = 1;
    else if (*p != '+') return 0;
    p++;
    while (*p == ' ') p++;
    if (*p < '0' || *p > '9') return 0;
    char *end = NULL;
    long long v = strtoll(p, &end, 10);
    if (!end) return 0;
    while (*end == ' ') end++;
    if (*end != ']') return 0;
    *off = neg ? -v : v;
    return neg ? 1 : 2;
}

/* 把 s 里 "rbp + N" 的 N 加 delta；返回 1 成功 */
static int slotreg_bump(char *s, size_t cap, long long delta)
{
    char *p = strstr(s, "rbp");
    if (!p) return 0;
    char *q = p + 3;
    while (*q == ' ') q++;
    if (*q != '+') return 0;
    q++;
    while (*q == ' ') q++;
    char *num = q;
    while (*q >= '0' && *q <= '9') q++;
    if (q == num) return 0;
    long long v = strtoll(num, NULL, 10);
    char out[192];
    snprintf(out, sizeof out, "%.*s%lld%s", (int)(num - s), s, v + delta, q);
    if (strlen(out) >= cap) return 0;
    snprintf(s, cap, "%s", out);
    return 1;
}

static int pass_slot_regs(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) continue;
        char fname[128];
        label_text(&o->v[i], fname, sizeof fname);
        if (fname[0] == '.' || is_handler_label(fname)) continue;
        int pfirst = next_live(o, i + 1);
        if (pfirst < 0 || o->v[pfirst].kind != IK_INSN) continue;
        struct insn *pin = &o->v[pfirst].in;
        if (!pin->known || strcmp(pin->mnem, "push") != 0 || pin->nop != 1 ||
            pin->op[0].kind != OP_REG || pin->op[0].reg != 5) continue;
        int pmovi = next_live(o, pfirst + 1);
        if (pmovi < 0 || o->v[pmovi].kind != IK_INSN) continue;
        struct insn *pmi = &o->v[pmovi].in;
        if (!pmi->known || strcmp(pmi->mnem, "mov") != 0 || pmi->nop != 2 ||
            pmi->op[0].kind != OP_REG || pmi->op[0].reg != 5 ||
            pmi->op[1].kind != OP_REG || pmi->op[1].reg != 4) continue;
        int pend = -1;
        for (int j = pmovi + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind == IK_RAW) { pend = j; break; }
            if (o->v[j].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[j], nm, sizeof nm);
            if (is_handler_label(nm) || nm[0] != '.') { pend = j; break; }
        }
        if (pend < 0) continue;
        struct slotreg pcand[SLOT_REG_MAX];
        int npc = 0;
        int pleave[64];
        int npleave = 0;
        int bad = 0;
        for (int j = pmovi + 1; j < pend && !bad; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (!in->known) { bad = 1; break; }
            if (strcmp(in->mnem, "call") == 0 || strcmp(in->mnem, "hlt") == 0 ||
                strcmp(in->mnem, "push") == 0 || strcmp(in->mnem, "pop") == 0) { bad = 1; break; }
            if (strcmp(in->mnem, "leave") == 0) {
                if (npleave >= (int)(sizeof pleave / sizeof pleave[0])) { bad = 1; break; }
                pleave[npleave++] = j;
                continue;
            }
            if (in->flow == FLOW_RET) {
                int pv = prev_live(o, j);
                if (pv < 0 || o->v[pv].kind != IK_INSN ||
                    strcmp(o->v[pv].in.mnem, "leave") != 0) { bad = 1; break; }
                continue;
            }
            if (in->flow == FLOW_JMP || in->flow == FLOW_JCC) {
                if (in->nop != 1 || in->op[0].kind != OP_SYM) { bad = 1; break; }
                if (!label_present(o, pfirst, pend, in->op[0].text)) { bad = 1; break; }
            }
            if (in->wr & (1u << 5)) { bad = 1; break; }            /* 写 rbp */
            if (strcmp(in->mnem, "lea") == 0 && in->nop == 2 && in->op[1].kind == OP_MEM &&
                strstr(in->op[1].mem, "rbp")) { bad = 1; break; }  /* 取址 */
            if (in->wr & (1u << 4)) {
                /* 只容 sub/add rsp, 立即数；rsp 相对寻址随后单独排除 */
                if (!((strcmp(in->mnem, "sub") == 0 || strcmp(in->mnem, "add") == 0) &&
                      in->nop == 2 && in->op[0].kind == OP_REG && in->op[0].reg == 4 &&
                      in->op[1].kind == OP_IMM)) { bad = 1; break; }
            }
            for (int k = 0; k < in->nop && !bad; k++) {
                const struct opnd *op = &in->op[k];
                if (op->kind == OP_REG) {
                    int r = op->reg;
                    if (r == 3 || r == 5 || r == 12 || r == 13 || r == 14 || r == 15) { bad = 1; break; }
                    continue;
                }
                if (op->kind != OP_MEM) continue;
                if (strstr(op->mem, "rsp")) { bad = 1; break; }
                if (!strstr(op->mem, "rbp")) continue;       /* 指针 / 全局访问 */
                long long off = 0;
                int form = slotreg_disp(op->mem, &off);
                if (form == 2) continue;                          /* 栈上传参 */
                if (form == 0 || off > -40) { bad = 1; break; }    /* 取址 / 索引 / 保留区 */
                int si = -1;
                for (int q = 0; q < npc; q++) if (strcmp(pcand[q].key, op->mem) == 0) { si = q; break; }
                if (si < 0) {
                    if (npc >= SLOT_REG_MAX) { bad = 1; break; }
                    si = npc++;
                    memset(&pcand[si], 0, sizeof pcand[si]);
                    snprintf(pcand[si].key, sizeof pcand[si].key, "%s", op->mem);
                    pcand[si].off = off;
                    pcand[si].reg = -1;
                }
                pcand[si].uses++;
                int bits = op->bits;
                if (!bits)
                    for (int q = 0; q < in->nop; q++)
                        if (q != k && in->op[q].kind == OP_REG) bits = in->op[q].bits;
                if (bits != 8 && bits != 16 && bits != 32 && bits != 64) { pcand[si].bad = 1; continue; }
                if (pcand[si].bits == 0) pcand[si].bits = bits;
                else if (pcand[si].bits != bits) pcand[si].bad = 1;
            }
        }
        if (bad || npleave == 0) continue;
        for (int l = 0; l < npleave; l++) {
            int nx = next_live(o, pleave[l] + 1);
            if (nx < 0 || o->v[nx].kind != IK_INSN || strcmp(o->v[nx].in.mnem, "ret") != 0) { bad = 1; break; }
        }
        if (bad) continue;
        /* 排序：访问次数多的先上，同次数按位移 */
        int order[SLOT_REG_MAX];
        int nord = 0;
        for (int s = 0; s < npc; s++)
            if (!pcand[s].bad && pcand[s].uses >= 2) order[nord++] = s;
        for (int a = 1; a < nord; a++) {
            int t = order[a];
            int b = a - 1;
            while (b >= 0 && (pcand[order[b]].uses < pcand[t].uses ||
                              (pcand[order[b]].uses == pcand[t].uses && pcand[order[b]].off > pcand[t].off))) {
                order[b + 1] = order[b];
                b--;
            }
            order[b + 1] = t;
        }
        struct slotreg prom[SLOT_REG_PROMOTE];
        int nprom = 0;
        int pcost = 1 + npleave;       /* 每个寄存器：序言 1 条 + 每个返回点 1 条 */
        for (int a = 0; a < nord && nprom < SLOT_REG_PROMOTE; a++) {
            if (pcand[order[a]].uses <= pcost) continue;
            prom[nprom] = pcand[order[a]];
            prom[nprom].reg = k_slot_regs[nprom];
            nprom++;
        }
        if (!nprom) continue;
        /* 先确认整段都能改写（栈上传参位移、寄存器名），失败就整个函数不动 */
        int can = 1;
        for (int j = pfirst; j < pend && can; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            for (int k = 0; k < in->nop && can; k++) {
                if (in->op[k].kind != OP_MEM) continue;
                long long pos = 0;
                if (!strstr(in->op[k].mem, "rbp") || slotreg_disp(in->op[k].mem, &pos) != 2) continue;
                char t1[sizeof in->op[k].text];
                char t2[sizeof in->op[k].mem];
                copy_text(t1, sizeof t1, in->op[k].text);
                copy_text(t2, sizeof t2, in->op[k].mem);
                if (!slotreg_bump(t1, sizeof t1, 8LL * nprom) ||
                    !slotreg_bump(t2, sizeof t2, 8LL * nprom)) can = 0;
            }
        }
        if (!can) continue;
        /* 改写槽访问 */
        for (int j = pfirst; j < pend; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            int touched = 0;
            for (int k = 0; k < in->nop; k++) {
                if (in->op[k].kind != OP_MEM) continue;
                long long pos = 0;
                if (strstr(in->op[k].mem, "rbp") && slotreg_disp(in->op[k].mem, &pos) == 2) {
                    /* 序言压栈把 rbp 往下挪，栈上传参的位移补回来 */
                    if (!slotreg_bump(in->op[k].text, sizeof in->op[k].text, 8LL * nprom) ||
                        !slotreg_bump(in->op[k].mem, sizeof in->op[k].mem, 8LL * nprom)) { o->fail = 1; return changed; }
                    touched = 1;
                    continue;
                }
                for (int s = 0; s < nprom; s++) {
                    if (strcmp(in->op[k].mem, prom[s].key) != 0) continue;
                    const char *rn = reg_name(prom[s].reg, prom[s].bits);
                    if (!rn) { o->fail = 1; return changed; }
                    copy_text(in->op[k].text, sizeof in->op[k].text, rn);
                    in->op[k].mem[0] = '\0';
                    in->op[k].kind = OP_REG;
                    in->op[k].reg = prom[s].reg;
                    in->op[k].bits = prom[s].bits;
                    touched = 1;
                }
            }
            if (touched > 0) {
                char line[256];
                format_insn(line, sizeof line, in);
                rewrite(o, j, "%s", line);
            }
        }
        /* 每个 leave 之后按逆序弹栈，再在序言压栈 */
        for (int l = npleave - 1; l >= 0; l--) {
            for (int s = 0; s < nprom; s++) {
                char line[32];
                snprintf(line, sizeof line, "    pop %s", reg_name(prom[s].reg, 64));
                if (!item_insert(o, pleave[l] + 1, line)) { o->fail = 1; return changed; }
            }
        }
        for (int s = nprom - 1; s >= 0; s--) {
            char line[32];
            snprintf(line, sizeof line, "    push %s", reg_name(prom[s].reg, 64));
            if (!item_insert(o, pfirst, line)) { o->fail = 1; return changed; }
        }
        changed = 1;
    }
    return changed;
}

/* ---------- 清理没有用到的 callee-saved 压栈 ----------
 *
 * 槽提升先压栈，之后的死定义删除可能把该寄存器的访问全删掉，剩下的
 * push/pop 对只占指令；只处理序言最前面那几条 push 与紧跟 leave 的逆序 pop */
static int pass_prune_push(struct opt *o)
{
    int changed = 0;
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_LABEL) continue;
        char fname[128];
        label_text(&o->v[i], fname, sizeof fname);
        if (fname[0] == '.' || is_handler_label(fname)) continue;
        int pi = next_live(o, i + 1);
        int pre[4];
        int pidx[4];
        int npre = 0;
        while (pi >= 0 && npre < 4 && o->v[pi].kind == IK_INSN) {
            struct insn *pp = &o->v[pi].in;
            if (!pp->known || strcmp(pp->mnem, "push") != 0 || pp->nop != 1 ||
                pp->op[0].kind != OP_REG) break;
            int r = pp->op[0].reg;
            if (r != 3 && r != 12 && r != 13 && r != 15) break;
            pre[npre] = r;
            pidx[npre] = pi;
            npre++;
            pi = next_live(o, pi + 1);
        }
        if (!npre) continue;
        int end = -1;
        for (int j = pi + 1; j < o->n; j++) {
            if (o->v[j].deleted) continue;
            if (o->v[j].kind == IK_RAW) { end = j; break; }
            if (o->v[j].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[j], nm, sizeof nm);
            if (is_handler_label(nm) || nm[0] != '.') { end = j; break; }
        }
        if (end < 0) continue;
        int used[4] = { 0, 0, 0, 0 };
        int popat[4][64];
        int npopat[4] = { 0, 0, 0, 0 };
        int expect = 0;                    /* 非 0：正处在 leave 之后的弹栈序列里 */
        for (int j = pi + 1; j < end; j++) {
            if (o->v[j].deleted || o->v[j].kind != IK_INSN) continue;
            struct insn *in = &o->v[j].in;
            if (expect > 0) {
                int k = expect - 1;
                if (strcmp(in->mnem, "pop") == 0 && in->nop == 1 && in->op[0].kind == OP_REG &&
                    in->op[0].reg == pre[k] && npopat[k] < 64) {
                    popat[k][npopat[k]++] = j;
                    expect = k;
                    continue;
                }
                expect = 0;
            }
            if (strcmp(in->mnem, "leave") == 0) { expect = npre; continue; }
            unsigned mask = 0;
            for (int q = 0; q < in->nop; q++) {
                if (in->op[q].kind == OP_REG) mask |= 1u << in->op[q].reg;
                else if (in->op[q].kind == OP_MEM) regs_in_text(in->op[q].mem, &mask);
            }
            for (int k = 0; k < npre; k++)
                if (mask & (1u << pre[k])) used[k] = 1;
        }
        for (int k = 0; k < npre; k++) {
            if (used[k]) continue;
            o->v[pidx[k]].deleted = 1;
            for (int q = 0; q < npopat[k]; q++) o->v[popat[k][q]].deleted = 1;
            changed = 1;
        }
    }
    return changed;
}

/* ---------- 直接调用实参寄存器收窄 ----------
 * 普通函数序言：push rbp; mov rbp, rsp; 随后按 ABI 顺序
 * mov [rbp-N], rdi/rsi/rdx/rcx/r8/r9 保存全部形参（含未使用的）
 * 从序言读出整数形参个数，call 只读这些实参寄存器
 * 只处理本汇编文本内、序言明确、非 __ 运行期入口的符号 */
static int fn_incoming_arg_count(struct opt *o, int label_idx)
{
    static const int abi[6] = { 7, 6, 2, 1, 8, 9 };
    int j = next_live(o, label_idx + 1);
    while (j >= 0 && o->v[j].kind == IK_LABEL) j = next_live(o, j + 1);
    if (j < 0 || o->v[j].kind != IK_INSN) return -1;
    struct insn *p = &o->v[j].in;
    if (!p->known || strcmp(p->mnem, "push") != 0 || p->nop != 1 ||
        p->op[0].kind != OP_REG || p->op[0].reg != 5) return -1;
    int m = next_live(o, j + 1);
    if (m < 0 || o->v[m].kind != IK_INSN) return -1;
    struct insn *mi = &o->v[m].in;
    if (!mi->known || strcmp(mi->mnem, "mov") != 0 || mi->nop != 2 ||
        mi->op[0].kind != OP_REG || mi->op[0].reg != 5 ||
        mi->op[1].kind != OP_REG || mi->op[1].reg != 4) return -1;
    int n = 0;
    j = next_live(o, m + 1);
    while (j >= 0 && o->v[j].kind == IK_INSN) {
        struct insn *in = &o->v[j].in;
        /* 帧分配之前结束；带 try 帧的函数会先发异常帧初始化，浮点形参是
         * movss/movsd（优化器未建模、known=0），都允许出现在形参保存之前 */
        if (in->known && strcmp(in->mnem, "sub") == 0 && in->nop == 2 &&
            in->op[0].kind == OP_REG && in->op[0].reg == 4 &&
            in->op[1].kind == OP_IMM) break;
        if (in->known && strcmp(in->mnem, "mov") == 0 && in->nop == 2 &&
            in->op[0].kind == OP_MEM && strncmp(in->op[0].mem, "[rbp", 4) == 0 &&
            in->op[1].kind == OP_REG) {
            if (n < 6 && in->op[1].reg == abi[n]) n++;
            j = next_live(o, j + 1);
            continue;
        }
        /* 其余序言指令（浮点形参保存、栈上传参装载、异常帧初始化、复制类型形参代码）
         * 不改变「前 n 个整数实参寄存器已被依次使用」的计数 */
        if (in->known && in->flow != FLOW_NEXT) break;
        j = next_live(o, j + 1);
    }
    return n;
}

static void resolve_call_args(struct opt *o)
{
    static const int abi[6] = { 7, 6, 2, 1, 8, 9 };
    for (int i = 0; i < o->n; i++) {
        if (o->v[i].deleted || o->v[i].kind != IK_INSN) continue;
        struct insn *in = &o->v[i].in;
        if (!in->known || strcmp(in->mnem, "call") != 0 || in->nop != 1 ||
            in->op[0].kind != OP_SYM) continue;
        const char *sym = in->op[0].text;
        if (strncmp(sym, "__", 2) == 0) continue;   /* 运行期手写入口：保持保守 */
        for (int l = 0; l < o->n; l++) {
            if (o->v[l].deleted || o->v[l].kind != IK_LABEL) continue;
            char nm[128];
            label_text(&o->v[l], nm, sizeof nm);
            if (strcmp(nm, sym) != 0) continue;
            int na = fn_incoming_arg_count(o, l);
            if (na >= 0) {
                unsigned mask = 0;
                for (int k = 0; k < na && k < 6; k++) mask |= 1u << abi[k];
                in->rd = mask;
            }
            break;
        }
    }
}

/* ---------- 入口 ---------- */
static char *opt_apply_core(const char *src)
{
    struct opt o;
    memset(&o, 0, sizeof o);
    o.in_text = 1;   /* 文件起始默认 .text（_start 在第一条 .section 之前） */
    size_t total = strlen(src);
    size_t pos = 0;
    while (pos < total) {
        size_t e = pos;
        while (e < total && src[e] != '\n') e++;
        if (e > pos) {
            const char *line = src + pos;
            size_t len = e - pos;
            int kind = IK_RAW;
            if (len >= 8 && strncmp(line, ".section", 8) == 0) {
                o.in_text = (strstr(line, ".text") != NULL);
            } else if (o.in_text) {
                size_t k = 0;
                while (k < len && (line[k] == ' ' || line[k] == '\t')) k++;
                if (k < len && line[len - 1] == ':') {
                    kind = IK_LABEL;            /* .L1: 这类局部标签也在这里 */
                } else if (k < len && line[k] == '.') {
                    kind = IK_RAW;              /* 汇编指示符：原样保留，兼作块边界 */
                } else if (k < len) {
                    kind = IK_INSN;
                }
            }
            if (!item_push(&o, kind, line, len)) goto fail;
            if (kind == IK_INSN) parse_insn(o.v[o.n - 1].text, &o.v[o.n - 1].in);
        }
        pos = e + 1;
    }
    if (o.fail) goto fail;
    resolve_call_args(&o);
    for (int pass = 0; pass < 8; pass++) {
        int changed = 0;
        changed |= pass_copy_prop(&o);
        changed |= pass_store_load(&o);
        changed |= pass_dce(&o);
        changed |= pass_mem_cmp(&o);
        changed |= pass_push_pop(&o);
        changed |= pass_exc_frame(&o);
        changed |= pass_cmp_branch(&o);
        changed |= pass_bool_chain(&o);
        changed |= pass_flow(&o);
        changed |= pass_dead_slots(&o);
        changed |= pass_func_frame(&o);
        changed |= pass_param_regs(&o);
        changed |= pass_slot_regs(&o);
        changed |= pass_prune_push(&o);
        changed |= pass_loop_regs(&o);
        changed |= pass_reg_forward(&o);
        changed |= pass_copy_back(&o);
        changed |= pass_load_fwd(&o);
        changed |= pass_licm(&o);
        changed |= pass_cdqe(&o);
        changed |= pass_inline(&o);
        changed |= pass_div_imm(&o);
        changed |= pass_lhs_delay(&o);
        changed |= pass_lea_index(&o);
        changed |= pass_imul_imm(&o);
        changed |= pass_imul_one(&o);
        if (!changed) break;
    }
    /* 帧指针省略放在最后：前面的循环槽提升/死槽删除都按 rbp 相对寻址
     * 处理，跑到一半改写成 rsp 相对会让它们失效 */
    if (pass_frame_ptr(&o)) {
        pass_store_load(&o);
        pass_rsp_slots(&o);
        pass_dce(&o);
        pass_dead_slots(&o);
        pass_frame_ptr(&o);
    }
    {
        size_t cap = total + 1;
        char *out = (char *)xmalloc(cap);
        if (!out) goto fail;
        size_t n = 0;
        for (int i = 0; i < o.n; i++) {
            if (o.v[i].deleted) continue;
            size_t len = strlen(o.v[i].text);
            if (n + len + 2 > cap) {
                cap = (n + len + 2) * 2;
                char *nv = (char *)realloc(out, cap);
                if (!nv) { free(out); goto fail; }
                out = nv;
            }
            memcpy(out + n, o.v[i].text, len);
            n += len;
            out[n++] = '\n';
        }
        out[n] = '\0';
        for (int i = 0; i < o.n; i++) free(o.v[i].text);
        free(o.v);
        return out;
    }
fail:
    for (int i = 0; i < o.n; i++) free(o.v[i].text);
    free(o.v);
    return NULL;
}

/* 缓冲区追加（成功 0） */
static int opt_sb_put(char **buf, size_t *len, size_t *cap, const char *data, size_t n)
{
    if (*len + n + 1 > *cap) {
        size_t c = *cap ? *cap * 2 : 1024;
        while (c < *len + n + 1) c *= 2;
        char *nb = (char *)realloc(*buf, c);
        if (!nb) return -1;
        *buf = nb; *cap = c;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = '\0';
    return 0;
}

static int opt_line_marker(const char *p, size_t n, const char *tag)
{
    size_t i = 0, tl = strlen(tag);
    while (i < n && (p[i] == ' ' || p[i] == '\t')) i++;
    return n - i >= tl && memcmp(p + i, tag, tl) == 0;
}

/* 易失访问函数、#asm 裸汇编函数与含内联汇编的函数由码生以 BEGIN/END 注释标出，
 * 交优化器整段原样跳过（含内联汇编函数另由 INLINE_ASM 块标记标出块区间）
 * 其余函数按原流程优化（拆分点只落在函数体注释行，不改变段/标签语义） */
char *mc_opt_apply(const char *src)
{
    size_t total = strlen(src), pos = 0;
    char *out = NULL; size_t out_len = 0, out_cap = 0;
    char *cur = NULL; size_t cur_len = 0, cur_cap = 0;
    int frozen = 0;   /* 1 = 易失 / #asm 函数区间；2 = 含内联汇编的函数区间（FUNC_BEGIN/END） */
    while (pos < total) {
        size_t e = pos;
        while (e < total && src[e] != '\n') e++;
        int has_nl = (e < total);
        const char *line = src + pos;
        size_t len = e - pos;
        int begin_v = opt_line_marker(line, len, "# MORTISE_VOLATILE_BEGIN") ||
                      opt_line_marker(line, len, "# MORTISE_ASM_BEGIN");
        int begin_i = opt_line_marker(line, len, "# MORTISE_INLINE_ASM_FUNC_BEGIN");
        int end_v = opt_line_marker(line, len, "# MORTISE_VOLATILE_END") ||
                    opt_line_marker(line, len, "# MORTISE_ASM_END");
        int end_i = opt_line_marker(line, len, "# MORTISE_INLINE_ASM_FUNC_END");
        int begin = begin_v || begin_i;
        if (!frozen && begin) {
            if (cur_len) {
                char *r = opt_apply_core(cur);
                if (!r || opt_sb_put(&out, &out_len, &out_cap, r, strlen(r))) {
                    free(r); free(cur); free(out); return NULL;
                }
                free(r);
                cur_len = 0;
                if (cur) cur[0] = '\0';
            }
            if (opt_sb_put(&out, &out_len, &out_cap, line, len) ||
                (has_nl && opt_sb_put(&out, &out_len, &out_cap, "\n", 1))) {
                free(cur); free(out); return NULL;
            }
            frozen = begin_i ? 2 : 1;
        } else if (frozen && ((frozen == 1 && end_v) || (frozen == 2 && end_i))) {
            if (opt_sb_put(&out, &out_len, &out_cap, line, len) ||
                (has_nl && opt_sb_put(&out, &out_len, &out_cap, "\n", 1))) {
                free(cur); free(out); return NULL;
            }
            frozen = 0;
        } else if (frozen) {
            if (opt_sb_put(&out, &out_len, &out_cap, line, len) ||
                (has_nl && opt_sb_put(&out, &out_len, &out_cap, "\n", 1))) {
                free(cur); free(out); return NULL;
            }
        } else {
            if (opt_sb_put(&cur, &cur_len, &cur_cap, line, len) ||
                (has_nl && opt_sb_put(&cur, &cur_len, &cur_cap, "\n", 1))) {
                free(cur); free(out); return NULL;
            }
        }
        pos = e + (has_nl ? 1 : 0);
    }
    if (cur_len) {
        char *r = opt_apply_core(cur);
        if (!r || opt_sb_put(&out, &out_len, &out_cap, r, strlen(r))) {
            free(r); free(cur); free(out); return NULL;
        }
        free(r);
    }
    free(cur);
    if (!out) { out = (char *)xmalloc(1); if (out) out[0] = '\0'; }
    return out;
}
