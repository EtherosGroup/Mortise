/* SPDX-License-Identifier: Apache-2.0 */
/* icf.c — 汇编文本层的函数体去重（P1）
 *
 * 算法：
 *  1. 只取 `.text` 段里由**非局部标签**（`name:`，不以 `.` 开头）引导的块；块体 = 标签之后到
 *     下一个块标签 / 其它段指令 / `.global|.globl|.weak` 指令之前的行
 *  2. 规范化：同一块内的 `.L*` 局部标签按**首次出现顺序**重编号（`.L#0`、`.L#1`…）；其余符号
 *     （函数名 / 数据标签）替换成占位符并按出现顺序记进引用表；**立即数与位移不归一**
 *     （不同常量的函数必须保持不同）
 *  3. 不动点分组：先按「规范化文本 + 字面引用名」分组（T0）；再迭代「规范化文本 + 引用目标的
 *     等价类编号」直到分组稳定（T1，即真正可同址共享的保守集合）
 *  4. 重写：每个等价类取文件位置最靠前的块作代表体，其余块整块删除、只在代表体标签后追加若干
 *     **别名标签**（同址多标签；GNU as 与内置汇编器都支持，不引入 `.set`）
 *
 * 保守性（宁可少合并）：结尾不是 `ret`/`hlt`/`jmp` 的块（会落入下一块）以及它的**下一块**不合并
 * （落空链位置会改变）；被其它块跨块引用 `.L` 局部标签的块不合并（删除后标签消失）
 * 库单元（`.lib`）与 `-g` 不走本 pass（见 codegen.c / main.c）
 */

#define _POSIX_C_SOURCE 200809L

#include "icf.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ICF_REF_MARK '\x01'

/* ---------- 字符串缓冲 ---------- */
struct sb { char *s; size_t len, cap; int fail; };

static void sb_init(struct sb *b) { b->s = NULL; b->len = b->cap = 0; b->fail = 0; }
static void sb_free(struct sb *b) { free(b->s); b->s = NULL; b->len = b->cap = 0; }
static int sb_reserve(struct sb *b, size_t extra)
{
    if (b->fail) return 0;
    if (b->len + extra + 1 <= b->cap) return 1;
    size_t cap = b->cap ? b->cap * 2 : 512;
    while (cap < b->len + extra + 1) cap *= 2;
    char *ns = (char *)realloc(b->s, cap);
    if (!ns) { b->fail = 1; return 0; }
    b->s = ns;
    b->cap = cap;
    return 1;
}
static void sb_put(struct sb *b, const char *p, size_t n)
{
    if (!sb_reserve(b, n)) return;
    memcpy(b->s + b->len, p, n);
    b->len += n;
    b->s[b->len] = '\0';
}
static void sb_puts(struct sb *b, const char *p) { sb_put(b, p, strlen(p)); }
static void sb_putc(struct sb *b, char c) { sb_put(b, &c, 1); }
static void sb_puti(struct sb *b, int v)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof tmp, "%d", v);
    if (n > 0) sb_put(b, tmp, (size_t)n);
}

/* ---------- 词法判定（本项目自产的汇编子集） ---------- */
static int is_ident_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '$' || c == '.';
}
static int is_ident_start(char c)
{
    return isalpha((unsigned char)c) || c == '_' || c == '$';
}

/* 寄存器 / 操作数关键字：不是符号引用，不参与归一化 */
static int is_reg_or_keyword(const char *t, int n)
{
    static const char *const kw[] = {
        "byte", "word", "dword", "qword", "xmmword", "oword", "ymmword", "zmmword",
        "ptr", "rip", "offset", "rel", "abs",
        "al", "ah", "bl", "bh", "cl", "ch", "dl", "dh", "sil", "dil", "bpl", "spl",
        "ax", "bx", "cx", "dx", "si", "di", "bp", "sp", "ip",
        "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp", "eip",
        "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp",
        NULL,
    };
    for (int i = 0; kw[i]; i++)
        if ((int)strlen(kw[i]) == n && strncmp(kw[i], t, (size_t)n) == 0) return 1;
    /* r8..r15 及其 8/16/32 位形式（r8b/r8w/r8d） */
    if (n >= 2 && n <= 4 && t[0] == 'r' && isdigit((unsigned char)t[1])) {
        int k = 1;
        while (k < n && isdigit((unsigned char)t[k])) k++;
        int hi = 0;
        if (k == 2) hi = (t[1] == '8' || t[1] == '9');
        else if (k == 3) hi = (t[1] == '1' && t[2] >= '0' && t[2] <= '5');
        if (hi && k == n) return 1;
        if (hi && n == k + 1 && (t[k] == 'b' || t[k] == 'w' || t[k] == 'd')) return 1;
        return 0;
    }
    /* xmm0..xmm15 / ymm0..ymm15 */
    if (n >= 4 && (strncmp(t, "xmm", 3) == 0 || strncmp(t, "ymm", 3) == 0)) {
        int k = 3;
        while (k < n && isdigit((unsigned char)t[k])) k++;
        if (k == n) return 1;
    }
    return 0;
}

static int line_blank(const char *p, int n)
{
    for (int i = 0; i < n; i++)
        if (p[i] != ' ' && p[i] != '\t' && p[i] != '\r') return 0;
    return 1;
}

/* `name:` 形式的标签行（不含前导空白、末尾冒号、名字字符合法） */
static int line_label(const char *p, int n)
{
    if (n < 2 || p[n - 1] != ':') return 0;
    if (p[0] == ' ' || p[0] == '\t') return 0;
    if (!is_ident_start(p[0]) && !(p[0] == '.' && n > 2 && is_ident_char(p[1]))) return 0;
    for (int i = 1; i < n - 1; i++)
        if (!is_ident_char(p[i])) return 0;
    return 1;
}

/* `.section <名>` 行：段名是否等于 want（如 ".text"） */
static int line_section_is(const char *p, int n, const char *want)
{
    static const char sec[] = ".section";
    if (n <= (int)sizeof sec - 1 || strncmp(p, sec, sizeof sec - 1) != 0) return 0;
    int i = (int)sizeof sec - 1;
    while (i < n && (p[i] == ' ' || p[i] == '\t')) i++;
    int s = i;
    while (i < n && p[i] != ' ' && p[i] != '\t' && p[i] != ',') i++;
    size_t wl = strlen(want);
    return (size_t)(i - s) == wl && strncmp(p + s, want, wl) == 0;
}

static int line_other_section(const char *p, int n)
{
    return line_section_is(p, n, ".data") || line_section_is(p, n, ".rodata") ||
           line_section_is(p, n, ".bss") || line_section_is(p, n, ".mortise");
}

static int line_is_prelude(const char *p, int n)
{
    static const char *const d[] = {".global", ".globl", ".weak", NULL};
    for (int i = 0; d[i]; i++) {
        size_t l = strlen(d[i]);
        if ((size_t)n >= l && strncmp(p, d[i], l) == 0 &&
            (n == (int)l || p[l] == ' ' || p[l] == '\t'))
            return 1;
    }
    return 0;
}

/* ---------- 块 ---------- */
struct blk {
    int label;            /* 标签所在行 */
    int end;              /* 块体最后一行（含；空块 end == label） */
    char *name;
    char *norm;           /* 规范化块体（每行 '\n' 结尾；符号为 ICF_REF_MARK 占位） */
    char **refs;          /* 引用符号名（出现顺序） */
    int *refblk;          /* 引用目标块下标；-1 = 非函数块符号（数据标签/外部名/跨块 .L） */
    int nrefs, caprefs;
    char **locals;        /* 本块定义的 .L* 局部标签（不含冒号） */
    int nlocals, caplocals;
    int pinned;           /* 1 = 不参与合并 */
    int cls;              /* 等价类编号 */
    int alias_of;         /* -1 = 非别名；代表块下标 */
};

struct icf {
    const char *src;
    int nlines;
    const char **lp;
    int *ln;
    unsigned char *frozen;   /* 1 = 行位于易失函数标记区间（块 pin，不参与合并） */
    struct blk *blk;
    int nblk, capblk;
    int fail;
};

static int blk_find(const struct icf *c, const char *name)
{
    for (int i = 0; i < c->nblk; i++)
        if (strcmp(c->blk[i].name, name) == 0) return i;
    return -1;
}

static int blk_local_id(struct icf *c, int bi, const char *name)
{
    struct blk *b = &c->blk[bi];
    for (int i = 0; i < b->nlocals; i++)
        if (strcmp(b->locals[i], name) == 0) return i;
    if (b->nlocals == b->caplocals) {
        int cap = b->caplocals ? b->caplocals * 2 : 8;
        char **ns = (char **)realloc(b->locals, (size_t)cap * sizeof(char *));
        if (!ns) { c->fail = 1; return 0; }
        b->locals = ns;
        b->caplocals = cap;
    }
    b->locals[b->nlocals] = strdup(name);
    if (!b->locals[b->nlocals]) { c->fail = 1; return 0; }
    return b->nlocals++;
}

/* `.L*` 标签的定义块；-1 = 未在任何块内定义（数据标签）；-2 = 多块重复定义（保守） */
static int local_owner(const struct icf *c, const char *name)
{
    int owner = -1;
    for (int i = 0; i < c->nblk; i++)
        for (int k = 0; k < c->blk[i].nlocals; k++)
            if (strcmp(c->blk[i].locals[k], name) == 0) {
                if (owner >= 0 && owner != i) return -2;
                owner = i;
            }
    return owner;
}

static void blk_add_ref(struct icf *c, int bi, const char *name, int target)
{
    struct blk *b = &c->blk[bi];
    if (b->nrefs == b->caprefs) {
        int cap = b->caprefs ? b->caprefs * 2 : 16;
        char **nr = (char **)realloc(b->refs, (size_t)cap * sizeof(char *));
        if (nr) b->refs = nr;
        int *nb = (int *)realloc(b->refblk, (size_t)cap * sizeof(int));
        if (nb) b->refblk = nb;
        if (!nr || !nb) { c->fail = 1; return; }
        b->caprefs = cap;
    }
    b->refs[b->nrefs] = strdup(name);
    if (!b->refs[b->nrefs]) { c->fail = 1; return; }
    b->refblk[b->nrefs] = target;
    b->nrefs++;
}

/* 规范化一条指令行 */
static void norm_insn(struct icf *c, int bi, const char *p, int n, struct sb *out)
{
    int i = 0;
    while (i < n && (p[i] == ' ' || p[i] == '\t')) i++;
    sb_putc(out, ' ');
    int first = 1;
    while (i < n) {
        char ch = p[i];
        if (ch == ' ' || ch == '\t') {
            sb_putc(out, ' ');
            while (i < n && (p[i] == ' ' || p[i] == '\t')) i++;
            continue;
        }
        if (is_ident_start(ch) || (ch == '.' && i + 1 < n && is_ident_char(p[i + 1]))) {
            int s = i;
            while (i < n && is_ident_char(p[i])) i++;
            int tl = i - s;
            if (first) {
                sb_put(out, p + s, (size_t)tl);
                first = 0;
                continue;
            }
            if (tl < 128 && is_reg_or_keyword(p + s, tl)) {
                sb_put(out, p + s, (size_t)tl);
                continue;
            }
            if (tl >= 6 && p[s] == '.' && p[s + 1] == 'L') {   /* `.L*`：局部/数据标签 */
                char name[160];
                if (tl >= (int)sizeof name) tl = (int)sizeof name - 1;
                memcpy(name, p + s, (size_t)tl);
                name[tl] = '\0';
                int owner = local_owner(c, name);
                if (owner == bi || owner == -2) {
                    int id = blk_local_id(c, bi, name);
                    sb_puts(out, ".L#");
                    sb_puti(out, id);
                } else {
                    if (owner >= 0) c->blk[owner].pinned = 1;   /* 跨块引用：目标块不可删 */
                    blk_add_ref(c, bi, name, -1);              /* 字面名比较（目标保留原名） */
                    sb_putc(out, ICF_REF_MARK);
                }
                continue;
            }
            char name[256];
            if (tl >= (int)sizeof name) tl = (int)sizeof name - 1;
            memcpy(name, p + s, (size_t)tl);
            name[tl] = '\0';
            blk_add_ref(c, bi, name, blk_find(c, name));
            sb_putc(out, ICF_REF_MARK);
            continue;
        }
        sb_putc(out, ch);
        i++;
    }
    sb_putc(out, '\n');
}

static void first_token(const char *p, int n, char *out, size_t outn)
{
    int i = 0;
    while (i < n && (p[i] == ' ' || p[i] == '\t')) i++;
    size_t k = 0;
    while (i < n && is_ident_char(p[i]) && k + 1 < outn) out[k++] = p[i++];
    out[k] = '\0';
}

/* ---------- 阶段 1：分块 ---------- */
static void discover_blocks(struct icf *c)
{
    int in_text = 0;
    int cur = -1;
    for (int i = 0; i < c->nlines; i++) {
        const char *p = c->lp[i];
        int n = c->ln[i];
        if (line_section_is(p, n, ".text")) { in_text = 1; continue; }
        if (line_other_section(p, n)) {
            in_text = 0;
            if (cur >= 0) { c->blk[cur].end = i - 1; cur = -1; }
            continue;
        }
        if (n > 0 && p[0] == '.' && !line_label(p, n)) {   /* 其它指令行 */
            if (cur >= 0) { c->blk[cur].end = i - 1; cur = -1; }
            continue;
        }
        if (!in_text) continue;
        if (line_is_prelude(p, n)) {
            if (cur >= 0) { c->blk[cur].end = i - 1; cur = -1; }
            continue;
        }
        if (line_label(p, n) && p[0] != '.') {
            if (cur >= 0) c->blk[cur].end = i - 1;
            if (c->nblk == c->capblk) {
                int cap = c->capblk ? c->capblk * 2 : 32;
                struct blk *nb = (struct blk *)realloc(c->blk, (size_t)cap * sizeof *nb);
                if (!nb) { c->fail = 1; return; }
                c->blk = nb;
                c->capblk = cap;
            }
            struct blk *b = &c->blk[c->nblk];
            memset(b, 0, sizeof *b);
            b->label = i;
            b->end = i;
            b->alias_of = -1;
            b->cls = -1;
            b->name = (char *)malloc((size_t)(n - 1) + 1);
            if (!b->name) { c->fail = 1; return; }
            memcpy(b->name, p, (size_t)(n - 1));
            b->name[n - 1] = '\0';
            cur = c->nblk++;
            continue;
        }
    }
    if (cur >= 0) c->blk[cur].end = c->nlines - 1;
    for (int i = 0; i < c->nblk; i++) {
        struct blk *b = &c->blk[i];
        while (b->end > b->label && line_blank(c->lp[b->end], c->ln[b->end])) b->end--;
    }
}

/* 块是否以终止指令结尾（不是 ⇒ 会落入下一块） */
static int blk_terminates(const struct icf *c, int bi)
{
    const struct blk *b = &c->blk[bi];
    for (int i = b->end; i > b->label; i--) {
        const char *p = c->lp[i];
        int n = c->ln[i];
        if (line_blank(p, n)) continue;
        /* 注释行（含码生的保护标记）不是指令：结束标记跟在 ret 后不能把块判成落空 */
        int k = 0;
        while (k < n && (p[k] == ' ' || p[k] == '	')) k++;
        if (k < n && p[k] == '#') continue;
        if (line_label(p, n)) return 0;
        char mn[32];
        first_token(p, n, mn, sizeof mn);
        return strcmp(mn, "ret") == 0 || strcmp(mn, "hlt") == 0 || strcmp(mn, "jmp") == 0;
    }
    return 0;
}

/* ---------- 阶段 2：局部标签 + 规范化 ---------- */
static void normalize_blocks(struct icf *c)
{
    for (int bi = 0; bi < c->nblk && !c->fail; bi++) {
        struct blk *b = &c->blk[bi];
        for (int i = b->label + 1; i <= b->end; i++) {
            const char *p = c->lp[i];
            int n = c->ln[i];
            if (!line_label(p, n) || p[0] != '.') continue;
            char name[160];
            int tl = n - 1;
            if (tl >= (int)sizeof name) tl = (int)sizeof name - 1;
            memcpy(name, p, (size_t)tl);
            name[tl] = '\0';
            blk_local_id(c, bi, name);
        }
    }
    for (int bi = 0; bi < c->nblk && !c->fail; bi++) {
        struct blk *b = &c->blk[bi];
        struct sb out;
        sb_init(&out);
        for (int i = b->label + 1; i <= b->end; i++) {
            const char *p = c->lp[i];
            int n = c->ln[i];
            if (line_blank(p, n)) continue;
            if (line_label(p, n) && p[0] == '.') {
                char name[160];
                int tl = n - 1;
                if (tl >= (int)sizeof name) tl = (int)sizeof name - 1;
                memcpy(name, p, (size_t)tl);
                name[tl] = '\0';
                int id = blk_local_id(c, bi, name);
                sb_puts(&out, ".L#");
                sb_puti(&out, id);
                sb_puts(&out, ":\n");
                continue;
            }
            norm_insn(c, bi, p, n, &out);
        }
        if (out.fail) { c->fail = 1; sb_free(&out); return; }
        b->norm = out.s ? out.s : strdup("");
        if (!b->norm) { c->fail = 1; return; }
    }
}

/* ---------- 阶段 3：不动点等价类 ---------- */
static void build_key(const struct icf *c, const int *cls, int iter, int bi, struct sb *key)
{
    const struct blk *b = &c->blk[bi];
    sb_puts(key, b->norm ? b->norm : "");
    sb_putc(key, '\x02');
    for (int k = 0; k < b->nrefs; k++) {
        int t = b->refblk[k];
        if (iter > 0 && t >= 0 && !c->blk[t].pinned) {
            sb_puts(key, "C");
            sb_puti(key, cls[t]);
        } else {
            sb_puts(key, "N");
            sb_puts(key, b->refs[k]);
        }
        sb_putc(key, '\x03');
    }
}

/* 给本轮所有块按 key 分配类编号；返回 1 = 与上一轮不同 */
static int assign_classes(struct icf *c, const int *prev, int *cls, int iter)
{
    int n = c->nblk;
    char **keys = (char **)calloc((size_t)n, sizeof(char *));
    if (!keys) { c->fail = 1; return 0; }
    int ncls = 0;
    for (int i = 0; i < n; i++) {
        struct sb key;
        sb_init(&key);
        build_key(c, prev, iter, i, &key);
        if (key.fail) { c->fail = 1; sb_free(&key); break; }
        keys[i] = key.s;
        int found = -1;
        for (int j = 0; j < i; j++)
            if (cls[j] >= 0 && keys[j] && strcmp(keys[j], keys[i]) == 0) { found = cls[j]; break; }
        cls[i] = found >= 0 ? found : ncls++;
    }
    int changed = 0;
    for (int i = 0; i < n; i++) if (cls[i] != prev[i]) { changed = 1; break; }
    for (int i = 0; i < n; i++) free(keys[i]);
    free(keys);
    return changed;
}

static void classify_blocks(struct icf *c)
{
    int n = c->nblk;
    if (n <= 0) return;
    int *cls = (int *)calloc((size_t)n, sizeof(int));
    int *prev = (int *)malloc((size_t)n * sizeof(int));
    if (!cls || !prev) { free(cls); free(prev); c->fail = 1; return; }
    for (int i = 0; i < n; i++) prev[i] = -1;
    assign_classes(c, prev, cls, 0);
    int iter = 0;
    while (iter < 32) {
        for (int i = 0; i < n; i++) prev[i] = cls[i];
        int changed = assign_classes(c, prev, cls, 1);
        iter++;
        if (!changed) break;
    }
    for (int i = 0; i < n; i++) c->blk[i].cls = cls[i];
    free(cls);
    free(prev);
}

/* ---------- 阶段 4：重写 ---------- */
static char *emit_text(struct icf *c)
{
    int n = c->nblk;
    unsigned char *skip = (unsigned char *)calloc((size_t)c->nlines, 1);
    int *rep_at = (int *)malloc((size_t)c->nlines * sizeof(int));
    int **ins = (int **)calloc((size_t)n, sizeof(int *));   /* 每个代表块的别名块列表 */
    int *insn = (int *)calloc((size_t)n, sizeof(int));
    struct sb out;
    sb_init(&out);
    if (!skip || !rep_at || !ins || !insn) { c->fail = 1; goto done; }
    for (int i = 0; i < c->nlines; i++) rep_at[i] = -1;
    /* 等价类分组：非 pinned 且同类 ≥ 2 ⇒ 最早块作代表 */
    for (int i = 0; i < n; i++) {
        if (c->blk[i].pinned || c->blk[i].alias_of >= 0) continue;
        int group = 0;
        for (int j = i + 1; j < n; j++)
            if (!c->blk[j].pinned && c->blk[j].alias_of < 0 && c->blk[j].cls == c->blk[i].cls) group++;
        if (group == 0) continue;
        /* i 是该类最早出现的块（前面的同类块要么 pinned 要么已被认领） */
        c->blk[i].alias_of = -1;
        for (int j = i + 1; j < n; j++) {
            if (c->blk[j].pinned || c->blk[j].alias_of >= 0 || c->blk[j].cls != c->blk[i].cls) continue;
            c->blk[j].alias_of = i;
            int k = insn[i]++;
            int *nv = (int *)realloc(ins[i], (size_t)(k + 1) * sizeof(int));
            if (!nv) { c->fail = 1; goto done; }
            ins[i] = nv;
            ins[i][k] = j;
            for (int l = c->blk[j].label; l <= c->blk[j].end; l++) skip[l] = 1;
            rep_at[c->blk[i].label] = i;
        }
    }
    for (int i = 0; i < c->nblk; i++) if (c->blk[i].alias_of >= 0) rep_at[c->blk[i].label] = -1;
    /* 逐行输出，代表块标签后追加别名标签 */
    for (int i = 0; i < c->nlines; i++) {
        if (skip[i]) continue;
        sb_put(&out, c->lp[i], (size_t)c->ln[i]);
        sb_putc(&out, '\n');
        int r = rep_at[i];
        if (r >= 0) {
            for (int k = 0; k < insn[r]; k++) {
                const struct blk *ab = &c->blk[ins[r][k]];
                sb_puts(&out, ab->name);
                sb_puts(&out, ":\n");
            }
        }
    }
done:
    if (skip) free(skip);
    if (rep_at) free(rep_at);
    if (ins) {
        for (int i = 0; i < n; i++) free(ins[i]);
        free(ins);
    }
    free(insn);
    if (c->fail || out.fail || !out.s) { sb_free(&out); return NULL; }
    return out.s;
}

/* ---------- 入口 ---------- */
char *mc_icf_apply(const char *src)
{
    struct icf c;
    memset(&c, 0, sizeof c);
    c.src = src;
    /* 切行（src 以 '\n' 结尾，末尾不产生空行） */
    size_t total = strlen(src);
    int cap = 256;
    c.lp = (const char **)malloc((size_t)cap * sizeof(char *));
    c.ln = (int *)malloc((size_t)cap * sizeof(int));
    if (!c.lp || !c.ln) goto fail;
    {
        int i = 0;
        size_t pos = 0;
        while (pos < total) {
            size_t e = pos;
            while (e < total && src[e] != '\n') e++;
            if (c.nlines == cap) {
                cap *= 2;
                const char **nl = (const char **)realloc(c.lp, (size_t)cap * sizeof(char *));
                if (nl) c.lp = nl;
                int *nn = (int *)realloc(c.ln, (size_t)cap * sizeof(int));
                if (nn) c.ln = nn;
                if (!nl || !nn) goto fail;
            }
            c.lp[c.nlines] = src + pos;
            c.ln[c.nlines] = (int)(e - pos);
            c.nlines++;
            i++;
            pos = e + 1;
        }
        (void)i;
    }
    c.frozen = (unsigned char *)calloc((size_t)(c.nlines > 0 ? c.nlines : 1), 1);
    if (!c.frozen) goto fail;
    {
        int in = 0;
        for (int i = 0; i < c.nlines; i++) {
            const char *p = c.lp[i]; int n = c.ln[i];
            int start = 0;
            while (start < n && (p[start] == ' ' || p[start] == '\t')) start++;
            int bl = (n - start >= 24 && strncmp(p + start, "# MORTISE_VOLATILE_BEGIN", 24) == 0) ||
                     (n - start >= 19 && strncmp(p + start, "# MORTISE_ASM_BEGIN", 19) == 0) ||
                     (n - start >= 31 && strncmp(p + start, "# MORTISE_INLINE_ASM_FUNC_BEGIN", 31) == 0);
            int el = (n - start >= 22 && strncmp(p + start, "# MORTISE_VOLATILE_END", 22) == 0) ||
                     (n - start >= 17 && strncmp(p + start, "# MORTISE_ASM_END", 17) == 0) ||
                     (n - start >= 29 && strncmp(p + start, "# MORTISE_INLINE_ASM_FUNC_END", 29) == 0);
            if (bl) { in = 1; c.frozen[i] = 1; }
            else if (el) { c.frozen[i] = 1; in = 0; }
            else if (in) c.frozen[i] = 1;
        }
    }
    discover_blocks(&c);
    if (c.fail) goto fail;
    /* 保守 pin：落空块 + 其下一块；空块；含易失/裸汇编标记区间的块 */
    for (int i = 0; i < c.nblk; i++) {
        for (int l = c.blk[i].label; l <= c.blk[i].end; l++) {
            if (l >= 0 && l < c.nlines && c.frozen[l]) { c.blk[i].pinned = 1; break; }
        }
    }
    for (int i = 0; i < c.nblk; i++) {
        if (!blk_terminates(&c, i)) {
            c.blk[i].pinned = 1;
            if (i + 1 < c.nblk) c.blk[i + 1].pinned = 1;
        }
    }
    normalize_blocks(&c);
    if (c.fail) goto fail;
    classify_blocks(&c);
    if (c.fail) goto fail;
    char *out = emit_text(&c);
    /* 释放临时数据 */
    for (int i = 0; i < c.nblk; i++) {
        struct blk *b = &c.blk[i];
        free(b->name);
        free(b->norm);
        for (int k = 0; k < b->nrefs; k++) free(b->refs[k]);
        free(b->refs);
        free(b->refblk);
        for (int k = 0; k < b->nlocals; k++) free(b->locals[k]);
        free(b->locals);
    }
    free(c.blk);
    free(c.lp);
    free(c.ln);
    free(c.frozen);
    if (!out) return NULL;
    return out;
fail:
    for (int i = 0; i < c.nblk; i++) {
        struct blk *b = &c.blk[i];
        free(b->name);
        free(b->norm);
        for (int k = 0; k < b->nrefs; k++) free(b->refs[k]);
        free(b->refs);
        free(b->refblk);
        for (int k = 0; k < b->nlocals; k++) free(b->locals[k]);
        free(b->locals);
    }
    free(c.blk);
    free(c.lp);
    free(c.ln);
    free(c.frozen);
    return NULL;
}
