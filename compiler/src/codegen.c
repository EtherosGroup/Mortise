/* SPDX-License-Identifier: Apache-2.0 */
/* codegen.c — 后端代码生成：AST → x86_64 汇编（Intel 语法）
 *
 * 目标：Tenon (x86_64) 裸机 ELF；入口 _start 调用 main 后 hlt
 * 约定：表达式结果放 eax/rax；局部变量在栈帧（rbp 负偏移）
 */
#include "codegen.h"
#include "icf.h"
#include "opt.h"
#include "lib.h"
#include "sema.h"   /* 泛型类实例上下文：特化类从 sema 取已单态化的泛型方法实例 */

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>

/* ---------- 输出缓冲 ---------- */
struct buf { char *s; size_t len, cap; };

static void braw_n(struct buf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        while (b->cap < b->len + n + 1) b->cap *= 2;
        char *ns = (char *)realloc(b->s, b->cap);
        if (!ns) {   /* 输出缓冲 realloc 失败：退出 */
            fprintf(stderr, "codegen error: out of memory (output buffer)\n");
            exit(1);
        }
        b->s = ns;
    }
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}

static void braw(struct buf *b, const char *s)
{
    braw_n(b, s, strlen(s));
}

static void bfmt(struct buf *b, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    /* 单行上限：重载符号 = 类符号 + 方法名 + 签名（DESIGN §1.2），可能超过旧 512 */
    char tmp[2048];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0) braw(b, tmp);
}

/* 在指定位置插入文本 */
static void buf_insert(struct buf *b, size_t pos, const char *s)
{
    size_t n = strlen(s);
    if (n == 0) return;
    if (pos > b->len) pos = b->len;
    if (b->len + n + 1 > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        while (b->cap < b->len + n + 1) b->cap *= 2;
        char *ns = (char *)realloc(b->s, b->cap);
        if (!ns) {
            fprintf(stderr, "codegen error: out of memory (output buffer)\n");
            exit(1);
        }
        b->s = ns;
    }
    memmove(b->s + pos + n, b->s + pos, b->len - pos);
    memcpy(b->s + pos, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}

/* 缓冲中全部指定片段替换为另一片段 */
static void buf_replace_all(struct buf *b, const char *needle, const char *repl)
{
    if (!b->s) return;
    size_t n = strlen(needle);
    if (n == 0) return;
    struct buf out = {0};
    const char *p = b->s;
    while (*p) {
        const char *q = strstr(p, needle);
        if (!q) {
            braw(&out, p);
            break;
        }
        braw_n(&out, p, (size_t)(q - p));
        braw(&out, repl);
        p = q + n;
    }
    if (!out.s) braw_n(&out, "", 0);
    free(b->s);
    *b = out;
}

/* 删除缓冲中全部指定片段，返回删除次数 */
static int buf_remove_all(struct buf *b, const char *needle)
{
    if (!b->s) return 0;
    size_t n = strlen(needle);
    if (n == 0) return 0;
    char *r = b->s, *w = b->s;
    int count = 0;
    while (*r) {
        if (strncmp(r, needle, n) == 0) {
            r += n;
            count++;
            continue;
        }
        *w++ = *r++;
    }
    *w = '\0';
    b->len = (size_t)(w - b->s);
    return count;
}

/* ---------- 类布局 ---------- */
struct cg_field { char *name; const char *type_name; int offset; int size; int idx; int is_array; const struct mc_type *arr_type; struct cg_field *next; };
/* 虚表槽记录：name = **槽键**（<调用名><签名> / `__iteration$0`，DESIGN §1.3）
 * impl_name / impl_sig = 槽内实现函数的自身名与签名（改名 override 与重载都要用） */
struct cg_vmethod { char *name; char *impl_sig; char *def_class; char *impl_name; int slot; struct cg_vmethod *next; };
struct cg_class { char *name; const char *symname;   /* symname = 限定发射符号名（类的身份，见 ast.h mc_type.resolved） */
                  struct cg_field *fields; int size; int fields_size; int mask_offset; int alloc_size; int has_mask; int nfields;
                  int align;       /* 类对齐（max(自然对齐 8, #align, 字段 #align, 父类对齐)） */
                  int drop_offset; const char *ext_drop;
                  int filelocal;   /* 1 = 无 namespace（文件局部）⇒ 发射符号不导全局 */
                  int weak;        /* 外部泛型基声明在消费侧的特化：多单元各发一份，用 STB_WEAK */
                  const char *partial_label;   /* 构造器抛出时的部分清理 helper（按需分配） */
                  struct cg_vmethod *vmethods; int nvmethods; int is_interface; struct cg_class *next; };

/* 全局方法槽位表：保证接口与实现类的虚表槽位一致 */
struct cg_gmethod { char *name; int slot; struct cg_gmethod *next; };
static struct cg_gmethod *g_gmethods = NULL;
static int g_gmethod_count = 0;

static int global_vslot(const char *name)
{
    for (struct cg_gmethod *g = g_gmethods; g; g = g->next)
        if (strcmp(g->name, name) == 0) return g->slot;
    struct cg_gmethod *g = (struct cg_gmethod *)calloc(1, sizeof *g);
    g->name = strdup(name);
    g->slot = g_gmethod_count++;
    g->next = g_gmethods; g_gmethods = g;
    return g->slot;
}

static int type_size(const struct mc_type *t);
static int int_name_is_signed(const char *n);
static int g_cg_error;   /* 码生阶段的错误标志（定义见下） */

static struct cg_class *g_classes = NULL;
/* 外部类（`--lib` 的 `.mortise` 元数据，规范 15.4 阶段 2）：布局与槽位来自库编译时的结果
 * 与 g_classes 分开保存 —— gen_program 里「发射方法体/构造器/虚表/枚举单例/元数据」的循环
 * 只遍历 g_classes，于是外部类不会被重复发射（它的代码与虚表在库对象里） */
static struct cg_class *g_ext_classes = NULL;
static const struct mc_node *g_root = NULL;

/* 内建 asm()/asmVoid() 的合成裸汇编函数（每个调用点一个，符号唯一） */
struct cg_asm_builtin { char *sym; char *code; struct cg_asm_builtin *next; };
static struct cg_asm_builtin *g_asm_builtins = NULL;
static struct cg_asm_builtin *g_asm_builtins_tail = NULL;
static int g_asm_builtin_seq = 0;

/* ---------- 浮点常量池 ---------- */
struct cg_fconst { double val; int label; struct cg_fconst *next; };
static struct cg_fconst *g_fconsts = NULL;
static int g_fconst_count = 0;

static int add_fconst(double val)
{
    for (struct cg_fconst *c = g_fconsts; c; c = c->next)
        if (c->val == val) return c->label;
    struct cg_fconst *c = (struct cg_fconst *)calloc(1, sizeof *c);
    c->val = val; c->label = g_fconst_count++;
    c->next = g_fconsts; g_fconsts = c;
    return c->label;
}

static int type_is_float(const struct mc_type *t)
{
    return t && t->tkind == MT_PRIMARY && t->name &&
           (strcmp(t->name, "f32") == 0 || strcmp(t->name, "f64") == 0);
}

/* ---------- 字符串常量池 ---------- */
struct cg_sconst { char *raw; char *data; int len; int label; struct cg_sconst *next; };
static struct cg_sconst *g_sconsts = NULL;
static int g_sconst_count = 0;

/* 解码字符串字面量（含引号与转义）为字节序列 */
static char *decode_string(const char *raw, int *out_len)
{
    int len = (int)strlen(raw);
    char *out = (char *)malloc((size_t)len + 1);
    int o = 0, i = 1;   /* 跳过开引号 */
    while (i < len - 1) {   /* 跳过闭引号 */
        char c = raw[i];
        if (c == '\\' && i + 1 < len - 1) {
            char e = raw[i + 1];
            switch (e) {
                case 'n': out[o++] = '\n'; break;
                case 't': out[o++] = '\t'; break;
                case 'r': out[o++] = '\r'; break;
                case '0': out[o++] = '\0'; break;
                case '\\': out[o++] = '\\'; break;
                case '"': out[o++] = '"'; break;
                case '\'': out[o++] = '\''; break;
                default: out[o++] = e; break;
            }
            i += 2;
        } else {
            out[o++] = c;
            i++;
        }
    }
    out[o] = '\0';
    *out_len = o;
    return out;
}

static int add_sconst(const char *raw)
{
    for (struct cg_sconst *c = g_sconsts; c; c = c->next)
        if (strcmp(c->raw, raw) == 0) return c->label;
    struct cg_sconst *c = (struct cg_sconst *)calloc(1, sizeof *c);
    c->raw = strdup(raw);
    c->data = decode_string(raw, &c->len);
    c->label = g_sconst_count++;
    c->next = g_sconsts; g_sconsts = c;
    return c->label;
}

/* ---------- 泛型实例化（单态化） ---------- */
static struct mc_class *find_mc_class(const char *name);
static const struct mc_type *arg_type(const struct mc_param *pa);
static void mangle_ident_into(const struct mc_type *t, char *buf, int n);
/* 类型 → 唯一名字（用于泛型类特化后的类名与类型解析） */
static void mangle_type_into(const struct mc_type *t, char *buf, int n)
{
    if (!t) { snprintf(buf, n, "void"); return; }
    if (t->tkind == MT_PRIMARY) {
        if (t->generics) {
            /* 泛型实例：与**发射的类名 / 元数据 `cls` 名**同一个键（类实参用类身份）
             * 只按「源码名 + 实参」拼在类实参时与 cls 名不一致 —— 导入方
             * lib.c 的 stamp_ext_type 解析不到 → 类型被 is_error_type 短路、检查整体放行 */
            if (t->resolved && t->resolved->base.is_external && !t->resolved->generics &&
                t->resolved->symname)
                /* 依赖库已预编译实例：用**限定符号名**（多个库有同名 `Box$s32` 时元数据名会歧义
                 * 读取方 lib.c 的跨库类型解析按名字→符号名两次查找，符号名唯一） */
                snprintf(buf, n, "%s", t->resolved->symname);
            else
                mangle_ident_into(t, buf, n);
            return;
        }
        /* 非泛型叶子类：保持**源码名** —— 导入方按源码名在本库 decls 里解析（stamp_ext_type） */
        snprintf(buf, n, "%s", t->name ? t->name : "?");
    } else {
        char tmp[256];
        mangle_type_into(t->elem, tmp, sizeof tmp);
        const char *pfx = t->tkind == MT_ARRAY ? "A" : (t->tkind == MT_PTR ? "P" : "R");
        snprintf(buf, n, "%s", pfx);
        strncat(buf, tmp, (size_t)n - strlen(buf) - 1);
    }
}


/* 泛型实例键用的 mangler：实现与 sema 的类实例上下文共用（ast.c），
 * 叶子类用类身份、泛型类用源码名、同名泛型类用类身份 */
static void mangle_ident_into(const struct mc_type *t, char *buf, int n)
{
    mc_ast_mangle_ident_into(g_root, t, buf, n);
}

static const char *mangle_spec_type(const struct mc_type *t)
{
    /* **轮转缓冲**：嵌套泛型（`Box<Pair<s32, s32>>`）在算外层实例名的过程中会再算内层实例名，
     * 单个静态缓冲会被内层覆盖 → 外层的 ctor 符号变成内层的（对 Box 对象调 Pair 的 ctor → 段错误） */
    static char buf[16][512];
    static int idx = 0;
    char *b = buf[idx];
    idx = (idx + 1) % 16;
    mangle_ident_into(t, b, sizeof buf[0]);
    return b;
}

/* 主类型（类）在代码生成中使用的名字：泛型时取特化名 */
static const char *class_type_name(const struct mc_type *t)
{
    if (t && t->tkind == MT_PRIMARY) {
        if (t->generics) return mangle_spec_type(t);   /* 泛型实例键：源码基名 + 类身份实参 */
        /* 类身份 = **解析出的类声明**的限定符号名（sema 在 resolve_type 里盖章）：
         * 同名类只要在不同 namespace 就各有各的符号名，下游查找不再按源码名猜 */
        if (t->resolved && t->resolved->symname) return t->resolved->symname;
        return t->name;
    }
    if (t && t->tkind == MT_REF) return class_type_name(t->elem);   /* 引用 → 被引用类型 */
    return NULL;
}

/* 泛型实参的类型：type 承载（extends 约束）或 name 承载（普通实参） */
static const struct mc_type *arg_type(const struct mc_param *pa)
{
    if (pa->type) return pa->type;
    static struct mc_type pool[4];
    static int idx = 0;
    struct mc_type *t = &pool[idx];
    idx = (idx + 1) % 4;
    memset(t, 0, sizeof *t);
    t->tkind = MT_PRIMARY;
    t->name = pa->name;
    return t;
}

/* 泛型替换的深拷贝实现见 ast.c（sema 生成函数特化实例时共用） */
static struct mc_type *clone_type(const struct mc_type *t,
                                  const struct mc_node *gparams, const struct mc_node *gargs)
{
    return mc_clone_type(t, gparams, gargs);
}
static struct mc_node *clone_list(const struct mc_node *n,
                                  const struct mc_node *gparams, const struct mc_node *gargs)
{
    return mc_clone_list(n, gparams, gargs);
}

/* 泛型类实例名（基名 + $实参）：与 sema 的类实例上下文共用同一规则 */
static char *mangle_class_name(const char *name, const struct mc_node *gargs)
{
    return mc_ast_class_inst_name(g_root, name, gargs);
}

/* 特化一个泛型类：类型参数替换为实参（成员集合/签名/名字规则与 sema 的类实例上下文共用）
 * 方法上的 generics 保留：泛型方法模板不发射，单态化实例由 sema 挂到成员链（见 mc_sema_attach_class_insts） */
static struct mc_class *specialize_class(const struct mc_class *c, const struct mc_node *gargs)
{
    return mc_clone_class_inst(g_root, c, gargs);
}

/* 已特化的泛型类列表 */
static struct mc_class *g_specialized = NULL;

static void scan_type(const struct mc_type *t);

/* 取得（必要时特化）一个泛型类实例：去重与命名按**类身份 + 实参**
 * 泛型父类一并特化，子类克隆的 parent_resolved 指向父类实例 —— 布局/虚表/构造器链
 * 因此按普通类继承处理（父类实例化后的字段偏移与签名都在它自己的成员上）
 * 父类先于子类登记：布局构建按父类优先（见 collect_classes） */
static struct mc_class *specialize_decl(struct mc_class *c, const struct mc_node *gargs)
{
    if (!c || !c->generics) return NULL;
    char *ident = mangle_class_name(c->symname ? c->symname : c->name, gargs);
    for (struct mc_class *s = g_specialized; s; s = (struct mc_class *)s->base.next)
        if (s->symname && ident && strcmp(s->symname, ident) == 0) { free(ident); return s; }
    struct mc_class *spec = specialize_class(c, gargs);
    if (!spec) { free(ident); return NULL; }
    /* sema 的类实例上下文：已单态化的泛型方法实例挂进特化类成员链
     * （符号 = 特化类名 + 方法名 + 方法实参；--gc 随类保留） */
    mc_sema_attach_class_insts(spec, c);
    /* 父类也是泛型类（`Child<T> extends Base<T>` 的克隆里是 Base<s32>）：
     * 父类按替换后的实参实例化，子类引用该实例 */
    if (spec->parent_generics && spec->parent_resolved) {
        struct mc_class *pdecl = (struct mc_class *)spec->parent_resolved;
        if (pdecl->generics) {
            struct mc_class *pspec = specialize_decl(pdecl, spec->parent_generics->params);
            if (pspec) {
                spec->parent_resolved = pspec;
                spec->parent = pspec->name;
                spec->parent_ns = NULL;
            }
        }
    }
    spec->base.next = (struct mc_node *)g_specialized;
    g_specialized = spec;
    free(ident);
    return spec;
}
static void scan_node(const struct mc_node *n);
static void note_thread_entry_call(const struct mc_call *c);   /* 动态线程入口收集 */
static int g_scan_thread_calls = 0;   /* 1 = 正在收集 spawnThreadArg 入口（scan_node 用） */
static void scan_list(const struct mc_node *n)
{
    for (; n; n = n->next) scan_node(n);
}

static void scan_type(const struct mc_type *t)
{
    if (!t) return;
    if (t->tkind == MT_PRIMARY) {
        if (t->generics) {
            /* 优先用 sema 盖章的**类声明**：按源码名查找会取到同名泛型类的另一个（不同 namespace） */
            struct mc_class *c = (t->resolved && t->resolved->generics)
                               ? (struct mc_class *)t->resolved
                               : find_mc_class(t->name);
            /* **外部**泛型类不本地特化（gparams 覆盖泛型类后暴露的路径）
             * 元数据只有布局与签名、没有方法体 ⇒ 特化出来的类方法是空的，轻则链接期
             * undefined symbol，重则在这里就崩（方法形参没有名字，gen_func 的 add_var
             * 对 NULL strdup）；库**预编译**实例（sema 强制）；sema 命中后
             * `t->resolved` 指向库里那个实例类（外部、无 gparams）→ 直接复用，不特化
             * 泛型**接口**例外：接口没有方法体，消费侧本地特化是既有设计
             * —— `specialize_class` 对它是 weak 发射 */
            if (t->resolved && t->resolved->base.is_external && !t->resolved->generics)
                c = NULL;                                  /* 库里已预编译的实例：直接复用 */
            else if (c && c->generics && c->base.is_external && c->ckind != MCK_INTERFACE)
                c = NULL;                                  /* 外部泛型类（未预编译）：sema 已报错，不生成 */
            if (c && c->generics)
                (void)specialize_decl(c, t->generics->params);
            for (const struct mc_node *a = t->generics->params; a; a = a->next)
                scan_type(arg_type((struct mc_param *)a));
        }
    } else {
        scan_type(t->elem);
    }
}

static void scan_node(const struct mc_node *n)
{
    if (!n) return;
    switch (n->kind) {
    case MCN_VAR_DECL: {
        struct mc_vardecl *v = (struct mc_vardecl *)n;
        scan_type(v->type); scan_node(v->init); break;
    }
    case MCN_NEW: {
        struct mc_new *x = (struct mc_new *)n;
        scan_type((struct mc_type *)x->type); scan_list(x->args); break;
    }
    case MCN_INSTANCE_DECL: {
        struct mc_instance *x = (struct mc_instance *)n;
        scan_type(x->type); break;
    }
    case MCN_CAST: {
        struct mc_cast *x = (struct mc_cast *)n;
        scan_type(x->type); scan_node(x->operand); break;
    }
    case MCN_CALL: {
        struct mc_call *x = (struct mc_call *)n;
        if (g_scan_thread_calls) note_thread_entry_call(x);   /* 记录 spawnThreadArg 入口 */
        scan_node(x->fn); scan_list(x->args); break;
    }
    case MCN_MEMBER: case MCN_NS_MEMBER: {
        struct mc_memberx *x = (struct mc_memberx *)n;
        scan_node(x->obj); break;
    }
    case MCN_INDEX: {
        struct mc_index *x = (struct mc_index *)n;
        scan_node(x->obj); scan_node(x->idx); break;
    }
    case MCN_BINARY: { struct mc_binary *x = (struct mc_binary *)n; scan_node(x->l); scan_node(x->r); break; }
    case MCN_UNARY: case MCN_POSTFIX: { struct mc_unary *x = (struct mc_unary *)n; scan_node(x->operand); break; }
    case MCN_ASSIGN: { struct mc_assign *x = (struct mc_assign *)n; scan_node(x->l); scan_node(x->r); break; }
    case MCN_TERNARY: { struct mc_ternary *x = (struct mc_ternary *)n; scan_node(x->cond); scan_node(x->a); scan_node(x->b); break; }
    case MCN_IF: { struct mc_if *x = (struct mc_if *)n; scan_node(x->cond); scan_list(x->then_body); scan_list(x->else_body); break; }
    case MCN_FOR: { struct mc_for *x = (struct mc_for *)n; scan_node(x->init); scan_node(x->cond); scan_node(x->step); scan_list(x->body); break; }
    case MCN_WHILE: { struct mc_while *x = (struct mc_while *)n; scan_node(x->cond); scan_list(x->body); break; }
    case MCN_FOREACH: { struct mc_foreach *x = (struct mc_foreach *)n; scan_node(x->var); scan_node(x->col); scan_list(x->body); break; }
    case MCN_SWITCH: { struct mc_switch *x = (struct mc_switch *)n; scan_node(x->expr); scan_list(x->cases); break; }
    case MCN_CASE: { struct mc_case *x = (struct mc_case *)n; scan_node(x->value); scan_list(x->body); break; }
    case MCN_RETURN: { struct mc_return *x = (struct mc_return *)n; scan_node(x->value); if (x->value2) scan_node(x->value2); break; }
    case MCN_THROW: { struct mc_throw *x = (struct mc_throw *)n; scan_node(x->value); break; }
    case MCN_CONSTRUCT: { struct mc_construct *x = (struct mc_construct *)n; scan_list(x->args); break; }
    case MCN_TRY: { struct mc_try *x = (struct mc_try *)n; scan_list(x->body); scan_list(x->catches); scan_list(x->finally_body); break; }
    case MCN_CATCH: { struct mc_catch *x = (struct mc_catch *)n; scan_type(x->type); scan_list(x->body); break; }
    case MCN_EXPR_STMT: { struct mc_stmtexpr *x = (struct mc_stmtexpr *)n; scan_node(x->expr); break; }
    case MCN_BLOCK: { struct mc_block *x = (struct mc_block *)n; scan_list(x->body); break; }
    default: break;
    }
}

/* ---- 动态线程入口：spawnThreadArg(entry, arg) 的 entry 形参是**借用视图** ----
 * 线程拿到的是调用方仍拥有的同一个对象指针（标准库 Thread 还要 take() 回任务对象），
 * entry 的类/接口形参不按普通函数「按值即 move」处理；线程退出时释放对象、
 * 调用方再释放一次（double free）；这里复用 scan_node 的函数体遍历顺带收集 entry 声明 */
static const struct mc_node *g_thread_entries[64];
static int g_nthread_entries = 0;

static int thread_entry_known(const struct mc_node *m)
{
    for (int i = 0; i < g_nthread_entries; i++)
        if (g_thread_entries[i] == m) return 1;
    return 0;
}

static void note_thread_entry_call(const struct mc_call *c)
{
    if (!c || !c->resolved_decl || c->resolved_decl->kind != MCN_METHOD) return;
    const struct mc_member *bm = (const struct mc_member *)c->resolved_decl;
    if (!bm->symname || strcmp(bm->symname, "__sys_spawn_thread_arg") != 0) return;
    const struct mc_node *a1 = c->args;
    if (!a1 || a1->kind != MCN_IDENT) return;
    const char *fn = ((const struct mc_ident *)a1)->name;
    if (!fn || g_nthread_entries >= 64) return;
    for (const struct mc_node *n = g_root; n; n = n->next) {
        if (n->kind != MCN_METHOD) continue;
        const struct mc_member *m = (const struct mc_member *)n;
        if (!m->name || strcmp(m->name, fn) != 0 || !m->body) continue;
        int np = 0;
        for (const struct mc_node *p = m->params; p; p = p->next) np++;
        if (np != 1) continue;
        if (!thread_entry_known(n)) g_thread_entries[g_nthread_entries++] = n;
        return;
    }
}

/* 收集所有函数体里的 spawnThreadArg 入口（依赖 scan_node 的语句/表达式遍历） */
static void collect_thread_entries(const struct mc_node *root)
{
    g_scan_thread_calls = 1;
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind == MCN_METHOD) {
            scan_list(((const struct mc_member *)n)->body);
        } else if (n->kind == MCN_CLASS) {
            for (const struct mc_node *m = ((const struct mc_class *)n)->members; m; m = m->next) {
                const struct mc_node *body = NULL;
                if (m->kind == MCN_OVERRIDE) body = ((const struct mc_override *)m)->body;
                else if (m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR ||
                         m->kind == MCN_ITERATION || m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
                    body = ((const struct mc_member *)m)->body;
                else continue;
                scan_list(body);
            }
        }
    }
    g_scan_thread_calls = 0;
}

/* 扫描整个程序，为每个泛型实例化生成特化类 */
/* 泛型实参是否已具体化（基础类型或已解析的类；类型参数与含类型参数的实例都不算）
 * 未具体化的父类实参只在泛型骨架里出现（库单元保留声明形态），不做本地特化 */
static int cg_arg_concrete(const struct mc_type *t)
{
    if (!t) return 0;
    if (t->tkind != MT_PRIMARY) return cg_arg_concrete(t->elem);
    if (!t->name) return 0;
    static const char *basic[] = {"void", "bool", "char", "u8", "u16", "u32", "u64",
                                  "s8", "s16", "s32", "s64", "usize", "ssize", "uptr",
                                  "sptr", "f32", "f64", NULL};
    for (int i = 0; basic[i]; i++) if (strcmp(t->name, basic[i]) == 0) return 1;
    if (t->generics) {
        for (const struct mc_node *a = t->generics->params; a; a = a->next)
            if (!cg_arg_concrete(arg_type((const struct mc_param *)a))) return 0;
        return 1;
    }
    return t->resolved != NULL;
}

/* 泛型父类：按本类的父类实参特化父类，并把本类的 parent_resolved 指向该实例
 * （`class IntChild extends Base<s32>` 这类非泛型子类也要走同一条路径） */
static void specialize_class_parent(struct mc_class *c)
{
    if (!c || !c->parent_generics || !c->parent_resolved) return;
    struct mc_class *pdecl = (struct mc_class *)c->parent_resolved;
    if (!pdecl->generics || pdecl->base.is_external) return;
    for (const struct mc_node *a = c->parent_generics->params; a; a = a->next)
        if (!cg_arg_concrete(((const struct mc_param *)a)->type)) return;
    struct mc_class *pspec = specialize_decl(pdecl, c->parent_generics->params);
    if (!pspec) return;
    c->parent_resolved = pspec;
    c->parent = pspec->name;
    c->parent_ns = NULL;
}

static void scan_class_members(const struct mc_class *c)
{
    specialize_class_parent((struct mc_class *)c);
    /* `implements I<s32>`：把泛型接口按实参特化（catch / IMPL 列表 / 元数据 impl 行要用特化虚表） */
    for (const struct mc_node *im = c->implements; im; im = im->next) {
        if (im->kind != MCN_IDENT) continue;
        const struct mc_ident *id = (const struct mc_ident *)im;
        if (!id->generics || !id->iface_resolved || !id->iface_resolved->generics) continue;
        struct mc_type tmp = {0};
        tmp.base.kind = MCN_TYPE;
        tmp.tkind = MT_PRIMARY;
        tmp.name = id->name;
        tmp.ns_qual = id->ns_qual;
        tmp.generics = id->generics;
        tmp.resolved = id->iface_resolved;
        scan_type(&tmp);
    }
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind == MCN_FIELD) {
            struct mc_member *f = (struct mc_member *)m;
            scan_type(f->type); scan_node(f->init);
        } else if (m->kind == MCN_METHOD) {
            struct mc_member *f = (struct mc_member *)m;
            scan_type(f->type); scan_list(f->params); scan_list(f->body);
        } else if (m->kind == MCN_CONSTRUCTOR) {
            struct mc_member *f = (struct mc_member *)m;
            scan_list(f->params); scan_list(f->body);
        } else if (m->kind == MCN_OVERRIDE) {
            struct mc_override *f = (struct mc_override *)m;
            scan_type(f->type); scan_list(f->params); scan_list(f->body);
        }
    }
}

static int count_specialized(void)
{
    int n = 0;
    for (struct mc_class *c = g_specialized; c; c = (struct mc_class *)c->base.next) n++;
    return n;
}

/* 泛型单态化：扫描整个单元（含**已生成的特化类体**）直到不再产生新的特化实例
 * 只扫原始 AST 时，特化体内部出现的类型实参（如 `Wrap<s32>` 的方法里 `new Pair<T, s32>`）
 * 不会被实例化 → `new` 找不到类，静默走 `xor eax, eax`（返回 0，运行期崩溃） */
static void specialize_generics(const struct mc_node *root)
{
    for (;;) {
        int before = count_specialized();
        for (const struct mc_node *n = root; n; n = n->next) {
            if (n->kind == MCN_CLASS) scan_class_members((struct mc_class *)n);
            else if (n->kind == MCN_METHOD) {
                struct mc_member *f = (struct mc_member *)n;
                scan_type(f->type); scan_list(f->params); scan_list(f->body);
            }
            /* `instance X<...>;`：库作者显式补充的实例；无此行时只扫「库自身用到 / 导出签名里出现」的有限闭包 */
            else if (n->kind == MCN_INSTANCE_DECL) scan_node(n);
        }
        for (struct mc_class *c = g_specialized; c; c = (struct mc_class *)c->base.next)
            scan_class_members(c);
        if (count_specialized() == before) break;   /* 不动点 */
    }
}

/* 类的身份 = **限定发射符号名**（`mc_type.resolved`），但有些调用点手里只有源码名
 * （父类 / implements 字段、元数据里的 `parent`）→ 两个键都接受
 * 同名类只在**不同 namespace** 里可以共存，故符号名总是唯一、源码名可能歧义（解析结果优先） */
static int class_key_match(const char *cname, const char *csym, const char *key)
{
    if (cname && strcmp(cname, key) == 0) return 1;
    return csym && strcmp(csym, key) == 0;
}

/* 类声明的**身份键**：优先限定符号名（类的身份），回退源码名
 * cg_class / mc_class 各一份 —— 遍历 cg_classes / g_root 时手里是类节点本身，
 * 直接用它的符号名，源码名不参与 find（同名类会取错那个） */
static const char *cg_key(const struct cg_class *c) { return c ? (c->symname ? c->symname : c->name) : NULL; }
static const char *mc_key(const struct mc_class *c) { return c ? (c->symname ? c->symname : c->name) : NULL; }

/* 父类查找键：优先 sema 盖章的解析结果（符号名）；回退源码名
 * 同名类在不同 namespace 里共存时，源码名会歧义，故解析结果优先 */
static const char *mc_parent_key(const struct mc_class *c)
{
    if (!c || !c->parent) return NULL;
    if (c->parent_ambiguous) return NULL;   /* 依赖闭包内同名多义：禁止按名回退绑错父类 */
    if (c->parent_resolved && c->parent_resolved->symname) return c->parent_resolved->symname;
    return c->parent;
}

/* 沿 extends 链取父类声明（不按源码名猜） */
static struct mc_class *mc_parent(const struct mc_class *c)
{
    const char *k = mc_parent_key(c);
    return k ? find_mc_class(k) : NULL;
}

/* `implements` 列表项的查找键：优先 sema 盖章的解析结果（符号名）；回退源码名
 * 泛型接口 `implements I<s32>` 用**特化实例键**（与 `class_type_name` 对 `I<s32>` 的键一致），
 * catch / IMPL 列表会引用基接口虚表，`I<s32>` 与 `I<s64>` 无法区分 */
static const char *iface_key(const struct mc_node *i)
{
    if (!i || i->kind != MCN_IDENT) return NULL;
    const struct mc_ident *id = (const struct mc_ident *)i;
    if (id->generics && id->iface_resolved && id->iface_resolved->generics) {
        struct mc_type tmp = {0};
        tmp.base.kind = MCN_TYPE;
        tmp.tkind = MT_PRIMARY;
        tmp.name = id->name;
        tmp.ns_qual = id->ns_qual;
        tmp.generics = id->generics;
        tmp.resolved = id->iface_resolved;
        return mangle_spec_type(&tmp);
    }
    if (id->iface_resolved && id->iface_resolved->symname) return id->iface_resolved->symname;
    return id->name;
}

/* 类名哈希表：`find_class` 用**两个链表的线性扫描**，而 `build_vtables` /
 * `gen_program` 对每个类要查若干次父类/字段类型/接口 —— 深继承链下退化成
 * 近立方（2000 层 `--obj` 60s）；这里按**源码名与符号名两个键**建表，
 * 命中 O(1)；未命中仍回退线性扫描（构建期表未填满时的安全网） */
#define CG_HASH_BUCKETS 4096
struct cg_hnode { const char *key; struct cg_class *cls; struct cg_hnode *next; };
static struct cg_hnode *g_chash[CG_HASH_BUCKETS];

static unsigned cg_hash(const char *s)
{
    unsigned h = 2166136261u;           /* FNV-1a */
    for (; s && *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
    return h % CG_HASH_BUCKETS;
}

static void cg_hash_put(const char *key, struct cg_class *c)
{
    if (!key || !*key) return;
    struct cg_hnode *n = (struct cg_hnode *)calloc(1, sizeof *n);
    if (!n) return;                     /* 表只影响性能；分配失败走回退扫描 */
    n->key = key;
    n->cls = c;
    unsigned b = cg_hash(key);
    n->next = g_chash[b];
    g_chash[b] = n;
}

static struct cg_class *cg_hash_get(const char *key)
{
    if (!key || !*key) return NULL;
    for (struct cg_hnode *n = g_chash[cg_hash(key)]; n; n = n->next)
        if (strcmp(n->key, key) == 0) return n->cls;
    return NULL;
}

static struct cg_class *find_class(const char *name)
{
    if (!name) return NULL;
    struct cg_class *hit = cg_hash_get(name);
    if (hit) return hit;
    for (struct cg_class *c = g_classes; c; c = c->next)
        if (class_key_match(c->name, c->symname, name)) return c;
    for (struct cg_class *c = g_ext_classes; c; c = c->next)   /* 库里的类（元数据布局） */
        if (class_key_match(c->name, c->symname, name)) return c;
    return NULL;
}

static struct cg_field *find_field(const struct cg_class *c, const char *name)
{
    for (struct cg_field *f = c->fields; f; f = f->next)
        if (strcmp(f->name, name) == 0) return f;
    return NULL;
}

static int class_is_copy(const char *name);   /* 前向声明（定义见后） */

/* 计算一个类的字段布局（含继承的基类字段） */
static void build_class_layout(struct mc_class *c)
{
    struct cg_class *cg = (struct cg_class *)calloc(1, sizeof *cg);
    cg->name = c->name;
    cg->symname = c->symname;   /* 类身份键（限定符号名）；find_class 两个键都接受 */
    cg->filelocal = (c->decl_ns == NULL);   /* 无 namespace ⇒ 文件局部：符号不导出 */
    cg->weak = c->base.is_external;         /* 外部泛型声明（库导出的泛型接口）的特化实例 */
    cg->is_interface = (c->ckind == MCK_INTERFACE);
    int off = 16;                                /* [0] = 虚表指针、[8] = 动态 drop 指针 */
    int fidx = 0;
    int cls_align = 8;                           /* 自然对齐：对象头两个指针 */
    /* 基类字段在前 */
    if (c->parent) {
        struct cg_class *base = find_class(mc_parent_key(c));
        if (base) {
            for (struct cg_field *f = base->fields; f; f = f->next) {
                struct cg_field *nf = (struct cg_field *)calloc(1, sizeof *nf);
                nf->name = strdup(f->name); nf->offset = f->offset; nf->size = f->size; nf->idx = f->idx;
                nf->type_name = f->type_name ? strdup(f->type_name) : NULL;
                nf->next = cg->fields; cg->fields = nf;
            }
            off = base->fields_size;
            fidx = base->nfields;
            if (base->align > cls_align) cls_align = base->align;
        }
    }
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_FIELD) continue;
        struct mc_member *f = (struct mc_member *)m;
        int sz = type_size(f->type);
        int align = sz < 8 ? sz : 8;   /* 字段自然对齐 */
        if (f->attr_align > align) align = f->attr_align;   /* #align 作为最小对齐（取大） */
        if (align > cls_align) cls_align = align;
        off = (off + align - 1) & ~(align - 1);
        struct cg_field *nf = (struct cg_field *)calloc(1, sizeof *nf);
        nf->name = strdup(f->name); nf->offset = off; nf->size = sz; nf->idx = fidx++;
        /* 字段类键 = 解析出的类的符号名（`class_type_name` 优先 `resolved`）
         * 源码名会命中同名类的另一个，析构/释放路径随之调用错误的 dtor */
        nf->is_array = (f->type && f->type->tkind == MT_ARRAY);
        nf->arr_type = nf->is_array ? f->type : NULL;
        nf->type_name = (f->type && f->type->tkind == MT_PRIMARY) ? strdup(class_type_name(f->type)) : NULL;
        nf->next = cg->fields; cg->fields = nf;
        off += sz;
    }
    cg->nfields = fidx;
    cg->fields_size = (off + 7) & ~7;
    if (c->attr_align > cls_align) cls_align = c->attr_align;
    cg->align = cls_align;
    if (!class_is_copy(mc_key(c))) {
        /* 非复制类（堆对象）在字段末尾预留一个「拥有字段掩码」字（位 i 表示字段 i 拥有） */
        cg->mask_offset = 16 + cg->fields_size; cg->has_mask = 1;
        cg->alloc_size = 24 + cg->fields_size;
    } else {
        cg->alloc_size = 16 + cg->fields_size;
    }
    cg->alloc_size = (cg->alloc_size + cls_align - 1) & ~(cls_align - 1);   /* 尾部填充到类对齐 */
    /* **动态 drop 指针固定在 [8]**（所有类一致）：字段静态类型是基类/接口时，只有运行期才知道
     * 具体类 → 释放走对象自带的 `<类>$drop`；派生对象的拥有字段泄漏
     * 偏移固定才能让「按静态类型释放」的代码对任何具体类都取到正确的函数指针 */
    cg->drop_offset = 8;
    cg->size = cg->alloc_size;
    cg->next = g_classes;
    g_classes = cg;
    cg_hash_put(cg->name, cg);
    cg_hash_put(cg->symname, cg);
}

/* 收集所有类布局（在生成代码前调用）
 * 先建父类布局：按 AST/文件顺序构建时，父类在**后面的文件**且用
 * `extends a.b::Base` 限定名时，子类构建时父布局尚未存在 → 继承字段丢失（d.k 读到对象指针） */
static int g_has_enums = 0;
static int g_has_enum_data = 0;   /* 是否存在带关联数据的枚举常量（需要启动时初始化） */
static int class_in_root(const struct mc_class *c)
{
    for (const struct mc_node *n = g_root; n; n = n->next)
        if (n == (const struct mc_node *)c) return 1;
    return 0;
}
static void collect_one_special(struct mc_class *s);
static void collect_one_class(struct mc_class *c)
{
    if (!c || c->cg_built || !class_in_root(c)) return;
    c->cg_built = 1;   /* 先标记：环已由 sema 拒绝，这里只防重复递归 */
    struct mc_class *p = (struct mc_class *)c->parent_resolved;
    if (!p && c->parent) p = find_mc_class(mc_parent_key(c));
    if (p && p != c) {
        if (p->inst_of) collect_one_special(p);   /* 泛型父类的具体实例：先建其布局 */
        else if (class_in_root(p)) collect_one_class(p);
    }
    build_class_layout(c);
}
/* 特化类的布局：父类实例先建（字段偏移继承自父类实例的最终布局）
 * g_specialized 是头插表，子类可能排在父类前面；这里按 parent_resolved 递归 */
static void collect_one_special(struct mc_class *s)
{
    if (!s || s->cg_built) return;
    s->cg_built = 1;
    struct mc_class *p = (struct mc_class *)s->parent_resolved;
    if (p && p != s && p->inst_of) collect_one_special(p);
    build_class_layout(s);
}
static void collect_classes(const struct mc_node *root)
{
    for (const struct mc_node *n = root; n; n = n->next)
        if (n->kind == MCN_CLASS) {
            if (((struct mc_class *)n)->ckind == MCK_ENUM) {
                g_has_enums = 1;
                for (const struct mc_node *m = ((struct mc_class *)n)->members; m; m = m->next)
                    if (m->kind == MCN_ENUM_CONST && ((struct mc_enum_const *)m)->is_data) g_has_enum_data = 1;
            }
            collect_one_class((struct mc_class *)n);
        }
    for (struct mc_class *s = g_specialized; s; s = (struct mc_class *)s->base.next)
        collect_one_special(s);
}

/* ---------- 虚表 ---------- */
static int mc_key_match(const struct mc_class *c, const char *key)
{
    return class_key_match(c->name, c->symname, key);
}

/* 库里的类（`--lib` 元数据）：按源码名查找（类身份仍是源码名） */
static struct mc_class *find_ext_mc_class(const char *name)
{
    for (int li = 0; li < mc_lib_count(); li++)
        for (const struct mc_node *n = mc_lib_decls_of(li); n; n = n->next)
            if (n->kind == MCN_CLASS && mc_key_match((const struct mc_class *)n, name))
                return (struct mc_class *)n;
    return NULL;
}

/* `find_mc_class` 的**命中缓存**：每次线性扫 g_root（+特化类+外部类），
 * 而 `class_has_dtor` / `emit_class_drop` 的析构链对**每一层祖先**都要查一次
 * ⇒ 深继承链下是立方级（500 层 --obj 中「类 drop 发射」一段 0.255s）
 * 这里做**懒记忆**：未命中仍走上限线性扫描（语义不变），命中后把
 * 源码名与符号名都登记，后续 O(1)；只缓存**成功**结果 */
struct mc_hnode { const char *key; struct mc_class *cls; struct mc_hnode *next; };
static struct mc_hnode *g_mchash[CG_HASH_BUCKETS];

static struct mc_class *mc_hash_get(const char *key)
{
    if (!key || !*key) return NULL;
    for (struct mc_hnode *n = g_mchash[cg_hash(key)]; n; n = n->next)
        if (strcmp(n->key, key) == 0) return n->cls;
    return NULL;
}

static void mc_hash_put(const char *key, struct mc_class *c)
{
    if (!key || !*key) return;
    struct mc_hnode *n = (struct mc_hnode *)calloc(1, sizeof *n);
    if (!n) return;
    n->key = key;
    n->cls = c;
    unsigned b = cg_hash(key);
    n->next = g_mchash[b];
    g_mchash[b] = n;
}

static struct mc_class *find_mc_class(const char *name)
{
    if (!name) return NULL;
    struct mc_class *hit = mc_hash_get(name);
    if (hit) return hit;
    struct mc_class *found = NULL;
    for (const struct mc_node *n = g_root; n; n = n->next)
        if (n->kind == MCN_CLASS && mc_key_match((struct mc_class *)n, name)) {
            found = (struct mc_class *)n;
            break;
        }
    if (!found)
        for (struct mc_class *s = g_specialized; s; s = (struct mc_class *)s->base.next)
            if (mc_key_match(s, name)) { found = s; break; }
    if (!found) found = find_ext_mc_class(name);
    if (found) {
        mc_hash_put(name, found);
        mc_hash_put(found->symname, found);
    }
    return found;
}

/* implements 的**传递闭包**（接口继承链）：IMPL 列表 / 元数据 `impl` 行都要含祖先接口，
 * `class C implements Child`（`Child extends Base`）的实例 `catch (Base e)` 匹配不到
 * 键用 strdup 收集（iface_key 的泛型键走轮转缓冲，不长期持有） */
#define MC_MAX_IFACE_CLOSURE 64
static int iface_closure_has(char *const *keys, int n, const char *k)
{
    for (int i = 0; i < n; i++) if (strcmp(keys[i], k) == 0) return 1;
    return 0;
}
static void iface_closure_collect(struct mc_class *ac, char *keys[], int *n, int depth)
{
    if (!ac || depth > 16 || *n >= MC_MAX_IFACE_CLOSURE) return;
    for (const struct mc_node *im = ac->implements; im && *n < MC_MAX_IFACE_CLOSURE; im = im->next) {
        const char *k = iface_key(im);
        if (!k || !find_class(k)) continue;
        if (iface_closure_has(keys, *n, k)) continue;
        keys[(*n)++] = strdup(k);
        struct mc_class *pc = find_mc_class(k);
        if (pc && pc->implements) iface_closure_collect(pc, keys, n, depth + 1);
    }
}
static void iface_closure_free(char *keys[], int n)
{
    for (int i = 0; i < n; i++) free(keys[i]);
}

/* 类的**发射符号名**（命名空间限定，规范 4/5）：`package myapp; namespace math; class Vec`
 * → `myapp$math$Vec`（sema 收集阶段写入 mc_class.symname；无命名空间时为源码名）
 *
 * 凡**发射**类相关符号的地方都走这里：类名本身、`_ctor`/`_dtor`/`_方法`、`.LVT_<类>`（虚表）、
 * `.LEN_<类>_<常量>`（枚举单例）、`___transform`/`___from`
 * 而**查找**（find_mc_class / find_class / class_has_dtor / type_size）用**源码名**——
 * 两条路径混用会出现"定义了 foo$A_ctor 却调用 A_ctor"这类未定义符号 */
static const char *csym(const char *name)
{
    if (!name) return name;
    struct mc_class *c = find_mc_class(name);
    if (c && c->symname) return c->symname;
    return name;
}

/* ---------- 重载：发射符号与虚表槽键 ---------- */

/* 方法/构造器发射符号：<cls>_<name><sig> / <cls>_ctor<sig>
 * sig_text 为 NULL 时按旧名（无签名）——过渡期兼容：sema 尚未计算签名时行为不变 */
static void member_sym_into(char *buf, size_t n, const char *cls_sym,
                            const char *name, const char *sig_text, int is_ctor)
{
    if (is_ctor)
        snprintf(buf, n, "%s_ctor%s", cls_sym ? cls_sym : "", sig_text ? sig_text : "");
    else
        snprintf(buf, n, "%s_%s%s", cls_sym ? cls_sym : "", name ? name : "",
                 sig_text ? sig_text : "");
}

/* iteration 的固定协议槽键（协议键带固定的 `$0` 签名） */
static const char CG_ITER_SLOT_KEY[] = "__iteration$0";

/* 类的**槽身份**（DESIGN §10.2）：泛型特化克隆回到被特化声明类；用发射符号名
 * 接口槽键用声明身份 —— 特化接口的 symname 带 `$实参`，与经声明静态类型的调用对不上 */
static const char *slot_ident(const struct mc_class *c)
{
    if (!c) return NULL;
    if (c->origin_symname) return c->origin_symname;
    return mc_key(c);
}

/* 接口槽键：$i$<接口声明身份>$<调用名><签名>（DESIGN §10.2）
 * 接口身份保证：不同接口的同名同签名方法不互撞，也不覆盖实现类自身方法的槽 */
static void iface_slot_key_into(char *buf, size_t n, const char *iface_ident,
                                const char *name, const char *sig_text)
{
    snprintf(buf, n, "$i$%s$%s%s", iface_ident ? iface_ident : "",
             name ? name : "", sig_text ? sig_text : "");
}


/* 成员节点的签名文本（METHOD/CONSTRUCTOR/DESTRUCTOR/OVERRIDE）；其它成员与过渡期为 NULL */
static const char *member_sig_text_of(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->sig_text;
    if (m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR ||
        m->kind == MCN_DESTRUCTOR || m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
        return ((const struct mc_member *)m)->sig_text;
    return NULL;
}

/* 构造器签名文本：sig_text 优先；**无参**构造器在 sig 缺失时按 "$0"（DESIGN §10.1 兜底）
 * 发射符号与元数据 mth 第 9 字段用同一份值；跨库链接对不上 */
static const char *ctor_sig_text(const struct mc_member *ct)
{
    if (!ct) return NULL;
    if (ct->sig_text) return ct->sig_text;
    return ct->params ? NULL : "$0";
}

/* 成员节点的实现名（override 槽里放的是它自己的函数名，槽名才是接口方法名） */
static const char *member_impl_name_of(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->name;
    if (m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR ||
        m->kind == MCN_DESTRUCTOR || m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
        return ((const struct mc_member *)m)->name;
    return NULL;
}

/* 虚表槽键：<调用名><签名>；签名为 NULL 时回退旧键（无签名） */
static void slot_key_into(char *buf, size_t n, const char *name, const char *sig_text)
{
    snprintf(buf, n, "%s%s", name ? name : "", sig_text ? sig_text : "");
}

/* override 目标的槽键（DESIGN §10.2）：目标是**接口** → 接口前缀键
 * 目标是类/抽象类的抽象方法 → 普通键（类方法槽键不带接口身份，跨库继承/覆写靠它复用槽号）
 * iface_resolved 由 sema 盖章；缺失时按 `override I::m` 的源码名解析一次 */
static int override_slot_key_into(char *buf, size_t n, const struct mc_override *ov)
{
    const struct mc_class *tgt = ov->iface_resolved;
    if (!tgt && ov->iface) tgt = find_mc_class(ov->iface);
    if (tgt && tgt->ckind != MCK_INTERFACE)
        slot_key_into(buf, n, ov->iface_method, ov->sig_text);
    else if (tgt)
        iface_slot_key_into(buf, n, slot_ident(tgt), ov->iface_method, ov->sig_text);
    else
        iface_slot_key_into(buf, n, ov->iface ? ov->iface : "",
                            ov->iface_method, ov->sig_text);
    return 1;
}

/* 成员节点在**所属类上下文**里的方法槽键（DESIGN §10.2）：
 *  - 接口自身声明的方法（owner 是接口，含特化克隆）→ 接口前缀键（身份回声明类）
 *  - override → 目标接口前缀键
 *  - 类普通方法 → <名><签名>（跨库继承/覆写靠它复用槽号）
 *  - iteration → 固定键
 * owner 为 NULL 时按类普通方法处理；返回 0 表示该节点不占方法槽 */
static int member_slot_key_into(char *buf, size_t n, const struct mc_node *m,
                                const struct mc_class *owner)
{
    if (!m) return 0;
    switch (m->kind) {
    case MCN_METHOD: {
        const struct mc_member *mm = (const struct mc_member *)m;
        if (owner && owner->ckind == MCK_INTERFACE)
            iface_slot_key_into(buf, n, slot_ident(owner), mm->name, mm->sig_text);
        else
            slot_key_into(buf, n, mm->name, mm->sig_text);
        return 1;
    }
    case MCN_OVERRIDE:
        return override_slot_key_into(buf, n, (const struct mc_override *)m);
    case MCN_ITERATION:
        snprintf(buf, n, "%s", CG_ITER_SLOT_KEY);
        return 1;
    default:
        return 0;
    }
}

/* 调用点的槽键：优先 sema 选中的 resolved_member（含 resolved_owner 是否为接口）
 * 无解析结果时按源码名回退（旧行为）；name 为源码调用名（foreach 归一后是 `__iteration`） */
static void call_slot_key_into(char *buf, size_t n, const struct mc_call *c, const char *name)
{
    if (c && c->resolved_member &&
        member_slot_key_into(buf, n, c->resolved_member, c->resolved_owner))
        return;
    if (name && strcmp(name, "__iteration") == 0) {
        snprintf(buf, n, "%s", CG_ITER_SLOT_KEY);
        return;
    }
    snprintf(buf, n, "%s", name ? name : "");
}

/* 调用里 sema 选中的构造器：mc_call 没有 resolved_ctor 字段，构造器盖在 resolved_member 上 */
static const struct mc_node *call_resolved_ctor(const struct mc_call *c)
{
    return (c && c->resolved_member && c->resolved_member->kind == MCN_CONSTRUCTOR)
         ? c->resolved_member : NULL;
}

/* 成员（方法 / 改名 override / iteration）的发射符号
 * 外部成员（库元数据）一律用元数据的 <symbol>（DESIGN §5）；本地成员 = <类符号>_<实现名><签名> */
static void member_emit_sym_into(char *buf, size_t n, const struct mc_node *mem, const char *cls_sym)
{
    if (mem && mem->kind == MCN_ITERATION) {
        snprintf(buf, n, "%s___iteration", cls_sym ? cls_sym : "__iteration");
        return;
    }
    if (mem && mem->is_external) {
        const struct mc_member *mm = (const struct mc_member *)mem;
        if (mm->symname && mm->symname[0]) { snprintf(buf, n, "%s", mm->symname); return; }
    }
    member_sym_into(buf, n, cls_sym, member_impl_name_of(mem), member_sig_text_of(mem), 0);
}

/* 构造器发射符号：外部成员用元数据的 <symbol>；本地成员 <类符号>_ctor<签名> */
static void ctor_emit_sym_into(char *buf, size_t n, const char *cls_sym, const struct mc_node *ctor)
{
    if (ctor && ctor->kind == MCN_CONSTRUCTOR) {
        const struct mc_member *mm = (const struct mc_member *)ctor;
        if (ctor->is_external && mm->symname && mm->symname[0]) {
            snprintf(buf, n, "%s", mm->symname);
            return;
        }
    }
    member_sym_into(buf, n, cls_sym, NULL,
                    (ctor && ctor->kind == MCN_CONSTRUCTOR)
                        ? ctor_sig_text((const struct mc_member *)ctor) : NULL, 1);
}

/* 类**自己**声明的第一个构造器；无则 NULL（构造器不继承） */
static const struct mc_node *class_first_ctor(const struct mc_class *c)
{
    for (const struct mc_node *m = c ? c->members : NULL; m; m = m->next)
        if (m->kind == MCN_CONSTRUCTOR) return m;
    return NULL;
}

/* 在类的成员里按签名找构造器；泛型特化类走这里：声明构造器的形参含类型参数
 * （未替换），克隆成员的形参类型已按实参替换 —— 宽度/所有权判定用后者
 * sig 为 NULL 时取第一个构造器；signature 已知但找不到返回 NULL */
static const struct mc_node *class_ctor_by_sig(const struct mc_class *c, const char *sig)
{
    const struct mc_node *first = NULL;
    for (const struct mc_node *m = c ? c->members : NULL; m; m = m->next) {
        if (m->kind != MCN_CONSTRUCTOR) continue;
        if (!first) first = m;
        const char *csig = member_sig_text_of(m);
        if (sig) {
            if (csig && strcmp(csig, sig) == 0) return m;
        }
    }
    return sig ? NULL : first;
}

/* 类相关全局符号声明：外部泛型基声明的特化实例用 .weak（多个应用单元各自发一份）
 * 见 cg_class.weak */
static void emit_global(struct buf *b, int weak, const char *sym)
{
    if (weak) bfmt(b, ".weak %s\n", sym);
    else bfmt(b, ".global %s\n", sym);
}

/* 虚表符号：`<类的发射符号名>$VT`（规范 15.4 阶段 2）
 * 阶段 1 用的是本地标签 `.LVT_<sym>`：本地符号不进目标文件符号表，**跨单元**引用不到 ——
 * 导入方 `new 库里的类` 需要设置虚表指针、跨单元异常分派需要比对 `__exc_matches` 的目标虚表，
 * 故虚表是**导出的全局符号**并在元数据 `vtb` 行记录（见 3.5p）
 * 缓存（按类的发射符号名）以便在 bfmt 里多次安全使用（避免共用静态缓冲被覆盖） */
struct cg_vtsym { char *cls; char *sym; struct cg_vtsym *next; };
static struct cg_vtsym *g_vtsyms = NULL;

static const char *vt_sym(const char *name)
{
    if (!name) return name;
    /* 外部类的虚表符号**取自元数据**（`vtb` 行，已经是完整的符号名），确保与库对象里
     * 定义的符号逐字一致；本地类才由发射符号名派生 `<sym>$VT` */
    struct mc_class *mc = find_mc_class(name);
    if (mc && mc->base.is_external && mc->ext_vtsym) return mc->ext_vtsym;
    const char *cn = csym(name);
    for (struct cg_vtsym *v = g_vtsyms; v; v = v->next)
        if (strcmp(v->cls, cn) == 0) return v->sym;
    struct cg_vtsym *v = (struct cg_vtsym *)calloc(1, sizeof *v);
    size_t n = strlen(cn) + 4;
    v->cls = strdup(cn);
    v->sym = (char *)malloc(n);
    snprintf(v->sym, n, "%s$VT", cn);
    v->next = g_vtsyms; g_vtsyms = v;
    return v->sym;
}

/* 动态 drop 符号：`<类发射符号名>$drop`（外部类优先用元数据里的符号；未知返回 NULL → 该对象
 * 的 drop 槽存 0，释放时跳过 drop 只 __free，属于「不崩溃但会漏内层」的退路） */
static const char *drop_sym(const char *name)
{
    if (!name) return NULL;
    struct cg_class *cg = find_class(name);
    if (cg && cg->ext_drop) return cg->ext_drop;      /* 外部类：元数据里的 drop 符号 */
    struct mc_class *mc = find_mc_class(name);
    if (mc && mc->base.is_external) return NULL;      /* 库类且元数据没带 → 退路（存 0，跳过 drop） */
    const char *cn = csym(name);
    static struct cg_vtsym *drops = NULL;    /* 独立缓存：与 vt_sym 分开（同名键会互相命中） */
    for (struct cg_vtsym *v = drops; v; v = v->next)
        if (strcmp(v->cls, cn) == 0) return v->sym;
    struct cg_vtsym *v = (struct cg_vtsym *)calloc(1, sizeof *v);
    size_t n = strlen(cn) + 6;
    v->cls = strdup(cn);
    v->sym = (char *)malloc(n);
    snprintf(v->sym, n, "%s$drop", cn);
    v->next = drops; drops = v;
    return v->sym;
}

/* 类是否声明了析构函数 */
static int class_has_dtor(const char *name)
{
    if (!name) return 0;
    struct mc_class *c = find_mc_class(name);
    if (!c) return 0;
    for (const struct mc_node *m = c->members; m; m = m->next)
        if (m->kind == MCN_DESTRUCTOR) return 1;
    return 0;
}

/* 局部变量是否会触发析构：仅 MT_PRIMARY 且对应类声明了析构 */
/* 从**类型**取类查找键：优先解析结果（`mc_type.resolved` → 限定符号名）或泛型实例名
 * 两者都找不到时回退源码名（泛型模板等）——同名类在不同 namespace 共存时，源码名会取错那个 */
static const char *type_cls_key(const struct mc_type *t)
{
    const char *k = class_type_name(t);
    if (k && find_mc_class(k)) return k;
    return t ? t->name : NULL;
}

static int type_has_dtor(const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY) return 0;
    return class_has_dtor(type_cls_key(t));
}

/* 类是否为复制类型（`copy class`，值语义，不拥有堆块） */
static int class_is_copy(const char *name)
{
    struct mc_class *c = name ? find_mc_class(name) : NULL;
    return c ? c->is_copy : 0;
}

/* 是否为枚举类（规范 7.4）；枚举常量是编译期发射的**模块级单例静态对象**，
 * 枚举值因此**不拥有**对象块、不参与析构/__free（会把 .data 里的单例释放掉） */
static int class_is_enum(const char *name)
{
    struct mc_class *c = name ? find_mc_class(name) : NULL;
    return c && c->ckind == MCK_ENUM;
}

/* 无析构的普通类（非 copy / 非标量 / 非枚举）→ 拥有 `new` 分配的堆块，退出作用域需 __free
 * 与运行时数组同模型：只有 `new` 初始化 / 从另一拥有块 move 而来的局部变量标记拥有
 * 来自返回/形参/字段的值不标记拥有（避免字段持有 / getter 返回值导致双重释放） */
static int type_is_owned_cls(const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY) return 0;
    const char *k = type_cls_key(t);
    struct mc_class *c = find_mc_class(k);
    if (!c || c->is_copy || c->ckind == MCK_ENUM) return 0;
    return !class_has_dtor(k);
}

/* 数组元素类型是否需要逐个释放（拥有类：带析构调 ~dtor，无析构 __free 对象块）
 * 运行时数组 `new T[e]` 的元素槽为指向堆对象的指针（T 为类），槽位须先清零，再在销毁时逐槽释放 */
static int type_element_needs_release(const struct mc_type *t)
{
    if (!t || t->tkind != MT_ARRAY || !t->elem) return 0;
    if (type_has_dtor(t->elem) || type_is_owned_cls(t->elem)) return 1;
    /* 复制类型元素：元素槽持有自己的私有块（赋值时逐位拷贝进该块），需逐元素 __free
     * 该判定同时决定「数组分配时是否清零元素槽」（不清零会让「槽为 0 才分配」读到残留指针） */
    const char *en = class_type_name(t->elem);
    return en && class_is_copy(en);
}

/* def_class == NULL 表示「该槽位没有实现」（抽象方法）：虚表槽发射 0，
 * 由具体子类覆盖后填入实现类；抽象方法按 `<类>_<方法>` 发射符号时，
 * 那个函数根本不会生成 → 链接期 undefined reference（或在 --elf 路径静默变成 0 地址） */
/* name 是**槽键**（<调用名><签名>，DESIGN §1.3）；impl_name 是实现函数的自身名字
 * （规范 7.5 允许 `override I::m other` 改名），impl_sig 是实现的签名后缀 */
static void add_vmethod(struct cg_class *c, const char *name, const char *impl_sig,
                        const char *def_class, const char *impl_name)
{
    const char *impl = impl_name ? impl_name : name;
    for (struct cg_vmethod *vm = c->vmethods; vm; vm = vm->next)
        if (strcmp(vm->name, name) == 0) {   /* 已存在：派生类覆盖基类（同槽键 = 同签名） */
            free(vm->def_class);
            free(vm->impl_name);
            free(vm->impl_sig);
            vm->def_class = def_class ? strdup(def_class) : NULL;
            vm->impl_name = strdup(impl);
            vm->impl_sig = impl_sig ? strdup(impl_sig) : NULL;
            return;
        }
    struct cg_vmethod *vm = (struct cg_vmethod *)calloc(1, sizeof *vm);
    vm->name = strdup(name);
    vm->def_class = def_class ? strdup(def_class) : NULL;
    vm->impl_name = strdup(impl);
    vm->impl_sig = impl_sig ? strdup(impl_sig) : NULL;
    vm->slot = global_vslot(name);
    vm->next = c->vmethods; c->vmethods = vm;
}

/* 注册所有类的**槽键**到全局槽位表（先于虚表构建；键带签名） */
static void register_all_methods(void)
{
    for (const struct mc_node *n = g_root; n; n = n->next) {
        if (n->kind != MCN_CLASS) continue;
        struct mc_class *cl = (struct mc_class *)n;
        for (const struct mc_node *m = cl->members; m; m = m->next) {
            /* 泛型方法（骨架/实例）不走虚表：按具体类型解析后用直接调用 */
            if (m->kind == MCN_METHOD &&
                (((struct mc_member *)m)->generics || ((struct mc_member *)m)->is_generic_inst))
                continue;
            /* 静态方法是普通全局函数：不占虚表槽 */
            if (m->kind == MCN_METHOD && ((struct mc_member *)m)->is_static) continue;
            /* 接口自身成员 → 接口前缀键（$i$身份$…）；类方法 → 普通键；override → 目标接口前缀键
             * iteration 是固定协议键：接口声明 + 实现类天然同一槽号（跨库 vtb 复用） */
            char key[1024];
            if (member_slot_key_into(key, sizeof key, m, cl)) global_vslot(key);
        }
    }
}

/* ---------- 接口槽别名 ---------- */

static void build_vtable_for(struct cg_class *c);   /* 前向声明：接口虚表要先建 */
static const struct mc_node *member_params_of(const struct mc_node *m);   /* 定义见成员助手 */

/* 两个类型是否**结构**同一（tkind / 类身份指针 / 源码名 / elem 递归 / 泛型实参递归）
 * 与 cg_type_same（只比顶层名字，transform/from 用）不同：接口别名对齐要把替换后的
 * 接口形参与实现成员形参逐项比对，泛型实参与类身份都要看进去 */
static int cg_type_struct_same(const struct mc_type *a, const struct mc_type *b)
{
    if (!a || !b) return a == b;
    if (a->tkind != b->tkind) return 0;
    if (a->tkind == MT_PRIMARY) {
        if (a->resolved && b->resolved) {
            if (a->resolved != b->resolved) return 0;
        } else if (!a->name || !b->name || strcmp(a->name, b->name) != 0) {
            return 0;
        }
    } else if (!cg_type_struct_same(a->elem, b->elem)) {
        return 0;
    }
    const struct mc_node *ga = a->generics ? a->generics->params : NULL;
    const struct mc_node *gb = b->generics ? b->generics->params : NULL;
    for (; ga && gb; ga = ga->next, gb = gb->next)
        if (!cg_type_struct_same(arg_type((const struct mc_param *)ga),
                                 arg_type((const struct mc_param *)gb)))
            return 0;
    return !ga && !gb;
}

/* 接口方法形参（按 implements 实参替换后）与实现成员形参逐项比对；varargs 标记也要一致 */
static int iface_params_match(const struct mc_node *iface_params, const struct mc_node *impl_params,
                              const struct mc_node *iface_gparams, const struct mc_node *gargs)
{
    const struct mc_node *a = iface_params, *b = impl_params;
    for (; a && b; a = a->next, b = b->next) {
        const struct mc_param *pa = (const struct mc_param *)a;
        const struct mc_param *pb = (const struct mc_param *)b;
        if (pa->varargs != pb->varargs) return 0;
        const struct mc_type *ta = clone_type(pa->type, iface_gparams, gargs);
        if (!cg_type_struct_same(ta, pb->type)) return 0;
    }
    return !a && !b;
}

/* 在实现类（含祖先链，接口方法可由继承来的同名同签名方法实现）里找接口方法 mname 的实现：
 * MCN_METHOD 同名或 MCN_OVERRIDE 的 iface_method 同名，形参按替换后的接口形参比对
 * 精确匹配优先（自派生类向上）；都没有时用「唯一同名同 arity」的成员兜底
 * impl_owner 输出实现所在类（槽内符号要用声明实现的那个类的类符号） */
static const struct mc_node *iface_impl_member(struct mc_class *cl, struct mc_class *iface,
                                               const char *mname, const struct mc_node *iface_params,
                                               const struct mc_node *gargs,
                                               struct mc_class **impl_owner)
{
    if (impl_owner) *impl_owner = cl;
    const struct mc_node *iface_gparams = iface->generics ? iface->generics->params : NULL;
    int npar = 0;
    for (const struct mc_node *q = iface_params; q; q = q->next) npar++;
    /* 第一遍：精确签名匹配（含祖先） */
    for (struct mc_class *w = cl; w; w = mc_parent(w)) {
        for (const struct mc_node *m = w->members; m; m = m->next) {
            if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE) continue;
            if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static) continue;
            const char *mn = member_impl_name_of(m);
            const char *imn = (m->kind == MCN_OVERRIDE)
                            ? ((const struct mc_override *)m)->iface_method : NULL;
            if (!((mn && strcmp(mn, mname) == 0) || (imn && strcmp(imn, mname) == 0))) continue;
            if (iface_params_match(iface_params, member_params_of(m), iface_gparams, gargs)) {
                if (impl_owner) *impl_owner = w;
                return m;
            }
        }
    }
    /* 第二遍：唯一同名同 arity 的成员（深继承/多层替换的保守兜底） */
    for (struct mc_class *w = cl; w; w = mc_parent(w)) {
        const struct mc_node *fallback = NULL;
        int nfallback = 0;
        for (const struct mc_node *m = w->members; m; m = m->next) {
            if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE) continue;
            if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static) continue;
            const char *mn = member_impl_name_of(m);
            const char *imn = (m->kind == MCN_OVERRIDE)
                            ? ((const struct mc_override *)m)->iface_method : NULL;
            if (!((mn && strcmp(mn, mname) == 0) || (imn && strcmp(imn, mname) == 0))) continue;
            int ar = 0;
            for (const struct mc_node *q = member_params_of(m); q; q = q->next) ar++;
            if (ar == npar) { fallback = m; nfallback++; }
        }
        if (nfallback == 1) { if (impl_owner) *impl_owner = w; return fallback; }
    }
    return NULL;
}

/* 当前虚表里是否已有该槽键（继承下来的条目也算） */
static int cg_vmethod_key_present(const struct cg_class *c, const char *key)
{
    for (const struct cg_vmethod *vm = c->vmethods; vm; vm = vm->next)
        if (strcmp(vm->name, key) == 0) return 1;
    return 0;
}

/* 把 iface（含父接口链）的每个方法槽按实现登记到 c 的虚表
 * gargs = iface 的类型实参（implements 项实参，可 NULL；父接口链上用替换后的实参） */
static void add_iface_aliases_for(struct cg_class *c, struct mc_class *cl,
                                  struct mc_class *iface, const struct mc_node *gargs, int depth)
{
    if (!iface || depth > 16) return;
    const struct mc_node *iface_gparams = iface->generics ? iface->generics->params : NULL;
    for (const struct mc_node *m = iface->members; m; m = m->next) {
        if (m->kind != MCN_METHOD) continue;
        const struct mc_member *im = (const struct mc_member *)m;
        if (!im->name) continue;
        char key[1024];
        /* 别名键 = 接口前缀键（DESIGN §10.2）：接口身份 + 方法名 + 接口声明签名 */
        iface_slot_key_into(key, sizeof key, slot_ident(iface), im->name, im->sig_text);
        (void)global_vslot(key);   /* 槽号与接口虚表一致（未登记时按接口注册同序分配） */
        struct mc_class *impl_owner = cl;
        const struct mc_node *impl = iface_impl_member(cl, iface, im->name, im->params, gargs,
                                                       &impl_owner);
        if (impl) {
            int impl_abs = (impl->kind == MCN_METHOD &&
                            ((const struct mc_member *)impl)->is_abstract);
            /* 实现可能继承自祖先类：槽内符号用声明实现的那个类的类符号 */
            add_vmethod(c, key, member_sig_text_of(impl),
                        impl_abs ? NULL : csym(mc_key(impl_owner)),
                        member_impl_name_of(impl));
        } else if (!cg_vmethod_key_present(c, key) &&
                   (cl->ckind == MCK_ABSTRACT || cl->ckind == MCK_INTERFACE)) {
            /* 抽象类/接口未实现 → 占 0 槽（具体子类构建时会重新指向自己的实现） */
            add_vmethod(c, key, NULL, NULL, im->name);
        }
    }
    /* 父接口链：实参按 iface 的类型参数替换 */
    for (const struct mc_node *pim = iface->implements; pim; pim = pim->next) {
        if (pim->kind != MCN_IDENT) continue;
        const struct mc_ident *pid = (const struct mc_ident *)pim;
        struct mc_class *pi = pid->iface_resolved ? (struct mc_class *)pid->iface_resolved
                                                  : find_mc_class(pid->name);
        if (!pi) continue;
        const struct mc_node *pgargs = pid->generics
            ? clone_list(pid->generics->params, iface_gparams, gargs) : NULL;
        struct cg_class *picg = find_class(mc_key(pi));
        if (picg) build_vtable_for(picg);
        add_iface_aliases_for(c, cl, pi, pgargs, depth + 1);
    }
}

/* 继承下来的**抽象槽**（def_class == NULL 且带签名）如果本类有自己的同名同签名实现，
 * 补上实现：
 *   abstract class Figure { abstract s32 area(); }
 *   abstract class Figure implements Shape { abstract s32 area(); }   // 类槽 area$0 = 0
 *   class Rect extends Figure { override Shape::area s32 area() {...} } // 只填了接口前缀槽
 * 经 Figure& 静态类型分派走的是类槽 area$0，不补就会 call 0 → 段错误 */
static void fill_inherited_abstract_slots(struct cg_class *c, struct mc_class *cl)
{
    for (struct cg_vmethod *vm = c->vmethods; vm; vm = vm->next) {
        if (vm->def_class || !vm->impl_name || !vm->impl_sig) continue;
        for (const struct mc_node *m = cl->members; m; m = m->next) {
            if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE) continue;
            if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static) continue;
            if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_abstract) continue;
            const char *mn = member_impl_name_of(m);
            if (!mn || strcmp(mn, vm->impl_name) != 0) continue;
            const char *msig = member_sig_text_of(m);
            if (!msig || strcmp(msig, vm->impl_sig) != 0) continue;
            free(vm->def_class);
            vm->def_class = strdup(cg_key(c));   /* impl_name/impl_sig 已同名同签名，无需改 */
            break;
        }
    }
}

/* override 接管祖先类**同签名类方法**：类方法的槽键是普通键
 * <名><sig>，override 只登记接口前缀键；经祖先静态类型（或本类 this 调用）分派时
 * 仍会落到祖先的实现（docs/05 §5.7 的 this.area() 回归）
 * 沿父链找到同名同签名且返回类型结构一致的类方法后，把普通键也指向本类实现
 * 返回类型不一致时不填（sema 已报错） */
static void fill_override_ancestor_class_slots(struct cg_class *c, struct mc_class *cl)
{
    for (const struct mc_node *m = cl->members; m; m = m->next) {
        if (m->kind != MCN_OVERRIDE) continue;
        const struct mc_override *ov = (const struct mc_override *)m;
        if (!ov->name || !ov->sig_text) continue;
        for (struct mc_class *w = mc_parent(cl); w; w = mc_parent(w)) {
            int hit = 0;
            for (const struct mc_node *mm = w->members; mm; mm = mm->next) {
                if (mm->kind != MCN_METHOD) continue;
                const struct mc_member *mf = (const struct mc_member *)mm;
                if (mf->is_static) continue;
                if (!mf->name || strcmp(mf->name, ov->name) != 0) continue;
                const char *msig = member_sig_text_of(mm);
                if (!msig || strcmp(msig, ov->sig_text) != 0) continue;
                if (!cg_type_struct_same(ov->type, mf->type)) continue;   /* 返回类型不同：sema 报错 */
                hit = 1;
                break;
            }
            if (hit) {   /* 最派生的那个祖先方法 */
                char key[1024];
                slot_key_into(key, sizeof key, ov->name, ov->sig_text);
                add_vmethod(c, key, ov->sig_text, cg_key(c), ov->name);
                break;
            }
        }
    }
}

/* c（含祖先链）的每个 implements 项都做一遍接口槽别名：
 * 接口声明签名（如 add$E）与实现签名（如 add$s32）键不同，经接口静态类型调用时
 * 在实现类虚表里找到同一个槽；每次构建 c 的虚表都跑，子类覆写因此能重新指向 */
static void add_iface_aliases(struct cg_class *c, struct mc_class *cl, struct mc_class *scan, int depth)
{
    if (!scan || depth > 32) return;
    for (const struct mc_node *im = scan->implements; im; im = im->next) {
        if (im->kind != MCN_IDENT) continue;
        const struct mc_ident *id = (const struct mc_ident *)im;
        struct mc_class *iface = id->iface_resolved ? (struct mc_class *)id->iface_resolved
                                                    : find_mc_class(id->name);
        if (!iface || iface->ckind != MCK_INTERFACE) continue;
        struct cg_class *icg = find_class(mc_key(iface));
        if (icg) build_vtable_for(icg);   /* 确保接口槽号已分配 */
        add_iface_aliases_for(c, cl, iface, id->generics ? id->generics->params : NULL, 0);
    }
    struct mc_class *par = mc_parent(scan);
    if (par && par != scan) add_iface_aliases(c, cl, par, depth + 1);
}

static void build_vtable_for(struct cg_class *c)
{
    if (c->vmethods) return;   /* 已构建 */
    struct mc_class *cl = find_mc_class(cg_key(c));
    if (!cl) return;
    if (cl->parent) {
        struct cg_class *base = find_class(mc_parent_key(cl));
        if (base) {
            build_vtable_for(base);
            for (struct cg_vmethod *vm = base->vmethods; vm; vm = vm->next)
                add_vmethod(c, vm->name, vm->impl_sig, vm->def_class, vm->impl_name);
        }
    }
    /* 接口多继承（规范 7.2）：父接口的槽位并进接口自己的虚表；接口的 `extends` 列表存在
     * implements 里（见 parser）；不并的话 `AB& ab; ab.a()`（a 声明在父接口 A）在 AB 的虚表里
     * 找不到槽 → 退化成静态调用 `AB_a` → 汇编期 undefined symbol */
    if (cl->ckind == MCK_INTERFACE) {
        for (const struct mc_node *im = cl->implements; im; im = im->next) {
            const char *inm = iface_key(im);
            struct cg_class *pc = inm ? find_class(inm) : NULL;
            if (!pc) continue;
            build_vtable_for(pc);
            for (struct cg_vmethod *vm = pc->vmethods; vm; vm = vm->next)
                add_vmethod(c, vm->name, vm->impl_sig, vm->def_class, vm->impl_name);
        }
    }
    for (const struct mc_node *m = cl->members; m; m = m->next) {
        char key[1024];
        if (m->kind == MCN_METHOD &&
            (((struct mc_member *)m)->generics || ((struct mc_member *)m)->is_generic_inst))
            continue;   /* 泛型方法不占虚表槽 */
        if (m->kind == MCN_METHOD && ((struct mc_member *)m)->is_static)
            continue;   /* 静态方法不占虚表槽（经类名直接调用） */
        if (m->kind == MCN_METHOD) {
            struct mc_member *mm = (struct mc_member *)m;
            /* 抽象方法没有函数体 → 槽位无实现（emit 0），由具体子类的覆盖填充
             * 接口自身的方法 → 接口前缀键（DESIGN §10.2） */
            member_slot_key_into(key, sizeof key, m, cl);
            add_vmethod(c, key, mm->sig_text, mm->is_abstract ? NULL : cg_key(c), mm->name);
        } else if (m->kind == MCN_OVERRIDE) {
            /* 槽键 = 目标接口前缀键 + 接口方法名+签名；槽内符号 = 覆盖声明自己的函数名 */
            struct mc_override *ov = (struct mc_override *)m;
            member_slot_key_into(key, sizeof key, m, cl);
            add_vmethod(c, key, ov->sig_text, cg_key(c), ov->name);
        } else if (m->kind == MCN_ITERATION) {
            /* iteration：固定槽键 `__iteration$0`；接口无体 → 抽象槽（0），
             * 类有体 → 槽内填本类发射的 `<类>___iteration` */
            struct mc_member *mm = (struct mc_member *)m;
            int has_body = mm->body != NULL && cl->ckind != MCK_INTERFACE;
            add_vmethod(c, CG_ITER_SLOT_KEY, NULL, has_body ? cg_key(c) : NULL, "__iteration");
        }
    }
    /* 接口槽别名：父类与自身成员都登记完之后再对齐接口槽键 ——
     * 接口声明签名与实现签名的槽键不同，经接口静态类型调用要靠这些别名槽命中实现 */
    add_iface_aliases(c, cl, cl, 0);
    /* 继承下来的抽象槽：本类用 override 接口方法实现祖先类的 abstract 方法时，
     * 类槽（经抽象基类静态类型分派）也要指向本类实现 */
    fill_inherited_abstract_slots(c, cl);
    /* 祖先类里同名同签名的**具体/抽象类方法**：普通槽键也要指向本类实现（task-11） */
    fill_override_ancestor_class_slots(c, cl);
}

/* 把方法名登记到**指定槽位**（库元数据里的槽号）
 * 跨 `.lib` 继承 / 实现库接口时子类虚表槽号与库一致；不一致时调用会跳到错误实现
 * 同名方法若已登记在别的槽位 → 两个库的虚表 ABI 冲突，硬报错 */
#define MC_MAX_VTABLE_SLOTS 4096

static void global_vslot_at(const char *name, int slot)
{
    if (!name || slot < 0) return;
    /* 槽号上限：lib.c 已校验一次，这里是第二道；虚表发射循环按槽数展开 */
    if (slot >= MC_MAX_VTABLE_SLOTS) {
        fprintf(stderr, "codegen error: implausible vtable slot %d for method '%s'\n", slot, name);
        g_cg_error = 1;
        return;
    }
    for (struct cg_gmethod *g = g_gmethods; g; g = g->next) {
        if (strcmp(g->name, name) != 0) continue;
        if (g->slot != slot) {
            fprintf(stderr, "codegen error: vtable slot conflict for method '%s' "
                            "(%d in one library, %d in another)\n", name, g->slot, slot);
            g_cg_error = 1;
        }
        return;
    }
    struct cg_gmethod *g = (struct cg_gmethod *)calloc(1, sizeof *g);
    g->name = strdup(name);
    g->slot = slot;
    g->next = g_gmethods; g_gmethods = g;
    if (slot + 1 > g_gmethod_count) g_gmethod_count = slot + 1;
}

/* 预登记已加载库（`--lib`）导出的方法槽号与槽总数（`vtb` 行的 nslot）
 * 在 register_all_methods 之前跑：本单元的方法（含覆写与实现库接口）随后按名字拿到**库的槽号**，
 * 新方法拿到库槽位之后的空位；g_gmethod_count 不小于库的槽数，本单元发射的虚表因此与库兼容 */
static void register_external_method_slots(void)
{
    for (int li = 0; li < mc_lib_count(); li++) {
        for (const struct mc_node *n = mc_lib_decls_of(li); n; n = n->next) {
            if (n->kind != MCN_CLASS) continue;
            const struct mc_class *c = (const struct mc_class *)n;
            for (const struct mc_node *m = c->members; m; m = m->next) {
                if (m->kind != MCN_METHOD) continue;   /* 元数据的 override 记成 METHOD（只有实现名） */
                const struct mc_member *mm = (const struct mc_member *)m;
                if (mm->is_static || !mm->name || mm->ext_slot < 0) continue;
                char key[1024];
                /* 外部成员槽键（DESIGN §10.2）：接口类的方法用接口前缀键（身份 = 该外部接口
                 * symname），其它外部类用普通键（跨库继承/覆写靠它复用槽号） */
                if (c->ckind == MCK_INTERFACE)
                    iface_slot_key_into(key, sizeof key, slot_ident(c), mm->name, mm->sig_text);
                else
                    slot_key_into(key, sizeof key, mm->name, mm->sig_text);
                global_vslot_at(key, mm->ext_slot);
            }
            if (c->ext_nslot > g_gmethod_count) g_gmethod_count = c->ext_nslot;
        }
    }
}

static void build_vtables(void)
{
    register_external_method_slots();   /* 先按库的槽号占位（跨 .lib 继承/实现接口的前提） */
    register_all_methods();
    for (struct cg_class *c = g_classes; c; c = c->next) build_vtable_for(c);
}

/* ---------- 外部类（`--lib` 元数据，规范 15.4 阶段 2） ---------- */
/* 元数据给的字段偏移/大小与虚表槽位是库编译时的**最终结果**，原样采用：
 * 本地按字段类型重算布局（build_class_layout）会与库不一致 → 字段读写错位、槽号错
 * 外部类只进 g_ext_classes（不发射），供 find_class / find_vslot / 分配大小查询使用 */
struct cg_extpair { struct cg_class *cg; struct mc_class *mc; int merged; int iface_merged; struct cg_extpair *next; };
static struct cg_extpair *g_extpairs = NULL;

static void ext_add_field(struct cg_class *cg, const char *name, int off, int sz, const char *tname, int is_array,
                          const struct mc_type *arr_type)
{
    struct cg_field *f = (struct cg_field *)calloc(1, sizeof *f);
    f->name = strdup(name);
    f->offset = off;
    f->size = sz;
    f->idx = 0;
    f->is_array = is_array;
    f->arr_type = arr_type;
    f->type_name = tname ? strdup(tname) : NULL;
    f->next = cg->fields;
    cg->fields = f;
}

static int ext_has_vmethod(const struct cg_class *cg, const char *name)
{
    for (struct cg_vmethod *vm = cg->vmethods; vm; vm = vm->next)
        if (strcmp(vm->name, name) == 0) return 1;
    return 0;
}

/* name 是槽键（外部成员 = 元数据名 + 元数据签名）；impl_sig 用于拼实现符号 */
static void ext_add_vmethod(struct cg_class *cg, const char *name, const char *impl_sig,
                            int slot, const char *def, const char *impl)
{
    struct cg_vmethod *vm = (struct cg_vmethod *)calloc(1, sizeof *vm);
    vm->name = strdup(name);
    vm->slot = slot;
    vm->def_class = def ? strdup(def) : NULL;
    vm->impl_name = strdup(impl ? impl : name);
    vm->impl_sig = impl_sig ? strdup(impl_sig) : NULL;
    vm->next = cg->vmethods;
    cg->vmethods = vm;
}

/* 收集库导出的类：字段（元数据偏移）+ 虚表槽（元数据槽号），并按继承链合并父类字段/槽
 * 继承链用「多趟直到不动点」处理（父类在元数据里的先后顺序不保证） */
static void collect_external_classes(void)
{
    for (int li = 0; li < mc_lib_count(); li++) {
        for (const struct mc_node *n = mc_lib_decls_of(li); n; n = n->next) {
            if (n->kind != MCN_CLASS) continue;
            struct mc_class *mc = (struct mc_class *)n;
            struct cg_class *cg = (struct cg_class *)calloc(1, sizeof *cg);
            cg->name = mc->name;
            cg->symname = mc->symname;
            cg->is_interface = (mc->ckind == MCK_INTERFACE);
            cg->fields_size = mc->ext_fields_size;
            cg->alloc_size = mc->ext_alloc_size;
            cg->align = mc->ext_align > 0 ? mc->ext_align : 8;
            cg->size = cg->alloc_size;
            /* 布局与本地类一致：字段区从 16 起（[0]=虚表、[8]=动态 drop），掩码在字段区之后 */
            cg->mask_offset = mc->is_copy ? 0 : 16 + mc->ext_fields_size;
            cg->has_mask = !mc->is_copy;
            cg->drop_offset = 8;
            cg->ext_drop = mc->ext_drop;
            for (const struct mc_node *m = mc->members; m; m = m->next) {
                if (m->kind == MCN_FIELD) {
                    const struct mc_member *f = (const struct mc_member *)m;
                    const char *tn = (f->type && f->type->tkind == MT_PRIMARY) ? class_type_name(f->type) : NULL;
                    ext_add_field(cg, f->name, f->ext_offset, f->ext_size, tn,
                                  f->type && f->type->tkind == MT_ARRAY, f->type);
                    cg->nfields++;
                } else if (m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE) {
                    const struct mc_member *mm = (const struct mc_member *)m;
                    if (mm->is_static) continue;   /* 静态方法不占虚表槽 / 不参与跨库分派 */
                    /* 抽象方法（接口方法）也登记槽位：`catch (Value v)` 之后 `v.value()` 按
                     * 元数据槽号经虚表分派到实现类（库里的 Counter_value），不查找 `Value_value` */
                    if (mm->ext_slot < 0 || !mm->name) continue;
                    {
                        char key[1024];
                        /* 外部成员槽键（DESIGN §10.2）：接口方法 → 接口前缀键
                         * 普通类方法 → 普通键（跨库继承/覆写的槽号复用依赖它） */
                        if (mc->ckind == MCK_INTERFACE)
                            iface_slot_key_into(key, sizeof key, slot_ident(mc),
                                                mm->name, mm->sig_text);
                        else
                            slot_key_into(key, sizeof key, mm->name, mm->sig_text);
                        if (!ext_has_vmethod(cg, key))
                            /* impl 用**方法名**：库侧元数据的符号就是 `<类键>_<方法名><签名>`，
                             * 发射时由 def_class 前缀拼出（符号 ABI 见 DESIGN §5） */
                            ext_add_vmethod(cg, key, mm->sig_text, mm->ext_slot,
                                            mm->is_abstract ? NULL : mc_key(mc), mm->name);
                    }
                }
            }
            cg->next = g_ext_classes; g_ext_classes = cg;
            cg_hash_put(cg->name, cg);
            cg_hash_put(cg->symname, cg);
            struct cg_extpair *p = (struct cg_extpair *)calloc(1, sizeof *p);
            p->cg = cg; p->mc = mc;
            p->next = g_extpairs; g_extpairs = p;
        }
    }
    /* 合并父类（同库内的单继承链）：父类字段偏移是绝对的，直接并入即可；槽位按名去重 */
    for (int pass = 0; pass < 64; pass++) {
        int progress = 0;
        for (struct cg_extpair *p = g_extpairs; p; p = p->next) {
            if (p->merged || !p->mc->parent) { if (!p->merged) { p->merged = 1; progress = 1; } continue; }
            struct cg_class *base = find_class(mc_parent_key(p->mc));
            if (!base) { p->merged = 1; progress = 1; continue; }   /* 父类不在本库：无法合并 */
            /* 父类同为外部类且尚未合并完 → 等下一趟（保证先并祖父） */
            int base_pending = 0;
            for (struct cg_extpair *q = g_extpairs; q; q = q->next)
                if (q->cg == base && !q->merged) { base_pending = 1; break; }
            if (base_pending) continue;
            for (struct cg_field *f = base->fields; f; f = f->next)
                ext_add_field(p->cg, f->name, f->offset, f->size, f->type_name, f->is_array, f->arr_type);
            for (struct cg_vmethod *vm = base->vmethods; vm; vm = vm->next)
                if (!ext_has_vmethod(p->cg, vm->name))
                    ext_add_vmethod(p->cg, vm->name, vm->impl_sig, vm->slot, vm->def_class, vm->impl_name);
            p->merged = 1;
            progress = 1;
        }
        if (!progress) break;
    }
    /* 合并**父接口**（`implements` 列表，外部接口之间的继承在元数据里是 `impl` 行）：
     * 通过派生接口类型调用继承方法时，槽号与库一致；同样用不动点先并祖父接口 */
    for (int pass = 0; pass < 64; pass++) {
        int progress = 0;
        for (struct cg_extpair *p = g_extpairs; p; p = p->next) {
            if (!p->cg->is_interface || p->iface_merged) continue;
            int pending = 0;
            for (const struct mc_node *im = p->mc->implements; im; im = im->next) {
                const struct mc_class *ic = (im->kind == MCN_IDENT)
                                          ? ((const struct mc_ident *)im)->iface_resolved : NULL;
                if (!ic) continue;
                struct cg_class *icg = find_class(ic->symname ? ic->symname : ic->name);
                if (!icg) continue;
                for (struct cg_extpair *q = g_extpairs; q; q = q->next)
                    if (q->cg == icg && q->cg->is_interface && !q->iface_merged) { pending = 1; break; }
            }
            if (pending) continue;
            for (const struct mc_node *im = p->mc->implements; im; im = im->next) {
                const struct mc_class *ic = (im->kind == MCN_IDENT)
                                          ? ((const struct mc_ident *)im)->iface_resolved : NULL;
                if (!ic) continue;
                struct cg_class *icg = find_class(ic->symname ? ic->symname : ic->name);
                if (!icg) continue;
                for (struct cg_vmethod *vm = icg->vmethods; vm; vm = vm->next)
                    if (!ext_has_vmethod(p->cg, vm->name))
                        ext_add_vmethod(p->cg, vm->name, vm->impl_sig, vm->slot, vm->def_class, vm->impl_name);
            }
            p->iface_merged = 1;
            progress = 1;
        }
        if (!progress) break;
    }
    /* 重算字段序号（掩码位）：库按「基类字段在前、偏移递增」编号；按偏移排序即可复原 */
    for (struct cg_class *cg = g_ext_classes; cg; cg = cg->next) {
        int n = 0;
        for (struct cg_field *f = cg->fields; f; f = f->next) n++;
        if (n == 0) continue;
        struct cg_field **arr = (struct cg_field **)malloc(sizeof(*arr) * (size_t)n);
        int i = 0;
        for (struct cg_field *f = cg->fields; f; f = f->next) arr[i++] = f;
        for (int a = 1; a < n; a++) {   /* 插入排序：字段数很少 */
            struct cg_field *key = arr[a];
            int b = a - 1;
            while (b >= 0 && arr[b]->offset > key->offset) { arr[b + 1] = arr[b]; b--; }
            arr[b + 1] = key;
        }
        for (int k = 0; k < n; k++) arr[k]->idx = k;
        cg->nfields = n;
        free(arr);
    }
}

/* 按槽位取槽键（虚表发射只用来判断该槽有没有方法；符号按 impl_name/impl_sig 拼） */
static const char *vmethod_name(const struct cg_class *c, int slot)
{
    for (struct cg_vmethod *vm = c->vmethods; vm; vm = vm->next)
        if (vm->slot == slot) return vm->name;
    return NULL;
}

/* 按槽位取实现函数名（改名的 override 用这个拼符号） */
static const char *vmethod_impl(const struct cg_class *c, int slot)
{
    for (struct cg_vmethod *vm = c->vmethods; vm; vm = vm->next)
        if (vm->slot == slot) return vm->impl_name ? vm->impl_name : vm->name;
    return NULL;
}

/* 按槽位取实现函数的签名后缀（拼符号用；过渡期为 NULL） */
static const char *vmethod_impl_sig(const struct cg_class *c, int slot)
{
    for (struct cg_vmethod *vm = c->vmethods; vm; vm = vm->next)
        if (vm->slot == slot) return vm->impl_sig;
    return NULL;
}

/* 按槽位取虚方法的定义类 */
static const char *vmethod_def(const struct cg_class *c, int slot)
{
    for (struct cg_vmethod *vm = c->vmethods; vm; vm = vm->next)
        if (vm->slot == slot) return vm->def_class;
    return NULL;
}

/* 查方法在类虚表中的槽位，未找到返回 -1 */
static int find_vslot(const struct cg_class *c, const char *name)
{
    for (struct cg_vmethod *vm = c->vmethods; vm; vm = vm->next)
        if (strcmp(vm->name, name) == 0) return vm->slot;
    /* 回退到**全局槽表**：接口特化实例（`Iterable<s32>`）没有自己的 vmethods，
     * 而槽号是全局按名字分配的（`iteration` 走接口静态类型时靠这条命中，
     * 退化成静态调用 `Iterable___iteration` → undefined symbol） */
    for (struct cg_gmethod *g = g_gmethods; g; g = g->next)
        if (strcmp(g->name, name) == 0) return g->slot;
    return -1;
}

/* 调用点的方法槽位：槽键由 resolved_member 决定，未解析时回退源码名（旧行为） */
static int find_slot_for_call(const struct cg_class *mcl, const struct mc_call *c, const char *name)
{
    if (!mcl) return -1;
    char key[1024];
    call_slot_key_into(key, sizeof key, c, name);
    return find_vslot(mcl, key);
}

/* resolved_member 缺失（过渡期 sema 尚未盖章）时，按接收者类沿父链按名找成员：
 * 让调用点的符号/槽键带上该成员的签名，与定义侧（gen_func/build_vtable_for）一致
 * 同名重载在过渡期只能取第一个（sema 盖章后不会走这里） */
static const struct mc_node *call_fallback_member(const struct cg_class *mcl, const char *name,
                                                  const struct mc_class **owner_out)
{
    if (owner_out) *owner_out = NULL;
    struct mc_class *c = mcl ? find_mc_class(cg_key(mcl)) : NULL;
    for (; c; c = mc_parent(c)) {
        for (const struct mc_node *m = c->members; m; m = m->next) {
            if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE) continue;
            if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static) continue;
            const char *mn = member_impl_name_of(m);
            const char *imn = (m->kind == MCN_OVERRIDE)
                            ? ((const struct mc_override *)m)->iface_method : NULL;
            if ((mn && strcmp(mn, name) == 0) || (imn && strcmp(imn, name) == 0)) {
                if (owner_out) *owner_out = c;
                return m;
            }
        }
    }
    return NULL;
}

/* 同上，但槽键取自给定的成员节点（含签名） */
static int find_slot_for_member(const struct cg_class *mcl, const struct mc_node *rm,
                                const struct mc_class *rm_owner, const char *name)
{
    if (!mcl) return -1;
    char key[1024];
    if (rm && member_slot_key_into(key, sizeof key, rm, rm_owner)) { /* 已写入槽键 */ }
    else call_slot_key_into(key, sizeof key, NULL, name);
    return find_vslot(mcl, key);
}

/* 发射方法调用指令：resolved_member 给出符号来源；无解析结果时按 <类>_<名> 旧名 */
static void emit_member_call_sym(struct buf *b, const struct mc_node *rm,
                                 const char *cls_sym, const char *fallback_name)
{
    char sym[1024];
    if (rm && (rm->is_external || cls_sym)) member_emit_sym_into(sym, sizeof sym, rm, cls_sym);
    else member_sym_into(sym, sizeof sym, cls_sym ? cls_sym : "", fallback_name, NULL, 0);
    bfmt(b, "    call %s\n", sym);
}

/* 发射构造器调用指令 */
static void emit_ctor_call_sym(struct buf *b, const char *cls_sym, const struct mc_node *ctor)
{
    char sym[1024];
    ctor_emit_sym_into(sym, sizeof sym, cls_sym, ctor);
    bfmt(b, "    call %s\n", sym);
}

/* ---------- 局部变量表 ---------- */
struct cg_var { char *name; const char *type_name; const struct mc_type *type;
                int offset; int size; int count;
                int needs_dtor;     /* 类局部变量且类有析构 */
                int is_arr_owned;   /* 运行时（堆）数组局部变量，退出作用域需 __free */
                int arr_stack_owned;/* 定长（栈内联）数组且持拥有类元素：退出作用域逐元素释放，**不** __free 数组本身 */
                int is_owned_cls;   /* 无析构普通类的 `new`/move 局部变量，退出作用域需 __free 对象块 */
                int alive;           /* 尚未被销毁 */
                struct cg_var *next;
                struct cg_var *all_next;   /* 本函数**全部**变量（不随作用域回退；序言清零用） */ };

/* 全局唯一标签序号（移动置 0 / 析构跳转用；符号表按名全局解析，需避免跨函数碰撞） */
static int g_seq = 0;
/* 内联汇编块序号：块内标签改写成 __iasm$<块号>$<名字>（全局唯一、按块不泄漏） */
static int g_iasm_seq = 0;
/* 调试行号：`-g` 时在汇编里发 `.file`/`.loc`（内置汇编器据此产 .debug_line
 * `--emit` 交给 GNU as 也接受同一形式） */
static int g_debug = 0;
/* 汇编文本层函数体去重（ICF，P1）：程序单元默认开启；库单元与 `-g` 不走（见 mc_codegen 末尾） */
static int g_icf = 1;
static int g_opt = 1;
static const char *g_dbg_files[64];
static int g_dbg_nfiles = 0;
static const char *g_cur_src_file = NULL;   /* 当前生成中的函数所属文件（嵌套节点无 src_file） */
void mc_codegen_set_debug(int on) { g_debug = on; }
void mc_codegen_set_icf(int on) { g_icf = on; }
void mc_codegen_set_opt(int on) { g_opt = on; }
static int dbg_file_idx(const char *f)
{
    if (!f) return 1;
    for (int i = 0; i < g_dbg_nfiles; i++)
        if (strcmp(g_dbg_files[i], f) == 0) return i + 1;
    if (g_dbg_nfiles >= 64) return 1;
    g_dbg_files[g_dbg_nfiles++] = f;
    return g_dbg_nfiles;
}
static void emit_dbg_file_table(struct buf *b, const struct mc_node *root)
{
    if (!g_debug) return;
    g_dbg_nfiles = 0;
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->src_file) dbg_file_idx(n->src_file);
        if (n->kind == MCN_CLASS) {
            for (const struct mc_node *m = ((struct mc_class *)n)->members; m; m = m->next)
                if (m->src_file) dbg_file_idx(m->src_file);
        }
    }
    for (int i = 0; i < g_dbg_nfiles; i++)
        bfmt(b, ".file %d \"%s\"\n", i + 1, g_dbg_files[i]);
}
static int dbg_file_known(const char *f)
{
    if (!f) return 1;
    for (int i = 0; i < g_dbg_nfiles; i++)
        if (strcmp(g_dbg_files[i], f) == 0) return 1;
    return 0;
}
static void emit_dbg_loc(struct buf *b, const struct mc_node *n)
{
    const char *f = (n && n->src_file) ? n->src_file : g_cur_src_file;
    if (!g_debug || !n || !f || n->loc.line <= 0) return;
    int known = dbg_file_known(f);
    int idx = dbg_file_idx(f);
    if (!known) bfmt(b, ".file %d \"%s\"\n", idx, f);
    bfmt(b, ".loc %d %d %d\n", idx, n->loc.line, n->loc.col);
}
static int g_drop_depth = 0;   /* 嵌套对象销毁的递归深度（自引用类需要上限） */
#define MC_DROP_MAX_DEPTH 64   /* 上限：链式自引用容器（如 20 节点链表）要够深
                                * 再深就会在编译期展开过多代码，改为按链长截断（文档化） */

/* 码生阶段的错误标志（如 `new` 找不到类）：置位后 mc_codegen 返回 NULL，避免静默生成错误代码 */
static int g_cg_error = 0;

/* 调试开关：数组下标越界检查（`--bounds-check`） */
static int g_bounds_check = 0;
static int new_label(void);
void mc_codegen_set_bounds_check(int on) { g_bounds_check = on; }

static int g_library_mode;   /* 库单元模式（定义见下；nil 检查需要提前判断） */
/* 正在生成 `__iteration` 的体：`return <数组>, <有效长度>;` 的第二值写 rdx
 * codegen 是单趟顺序生成，用全局标志即可（gen_iteration_member 进出时设置） */
static int g_gen_iteration;


/* 调试开关：解引用空指针检查（`--nil-check`）——对象指针为 0 时打印行号并退出 139
 * 只对**可执行单元**（库单元不发射运行时，nil 检查会引用不存在的 `__nil_fail`） */
static int g_nil_check = 0;
void mc_codegen_set_nil_check(int on) { g_nil_check = on; }

/* 调试开关：退出时检查未释放堆块（`--check-leaks`） */
static int g_check_leaks = 0;
void mc_codegen_set_check_leaks(int on) { g_check_leaks = on; }

/* 目标平台（`--target`）：
 *   MC_TARGET_HOST    （默认）Linux 宿主：_start 从栈上读 argc/argv/envp，退出走 exit(60)
 *   MC_TARGET_TENON    Tenon 内核用户态：loader 只设置 rsp（栈顶-8）与 rip（_start），
 *                      **不压 argc**，故 _start 不得读栈参数；退出走 SYS_EXIT(28)、
 *                      控制台输出走 SYS_MORTISE_WRITE(11)（参数是 **NUL 结尾**字符串）
 *   MC_TARGET_WINDOWS  PE32+：加载器不压 argc/argv/envp；退出走 KERNEL32 的 ExitProcess，
 *                      控制台输出走 WriteFile（经 __win_write thunk）
 * 运行时致命路径（未捕获异常/双重释放/OOM/越界/空引用）也按目标选退出序列 */
static int g_target = MC_TARGET_HOST;
void mc_codegen_set_target(int t) { g_target = t; }
static int target_tenon(void) { return g_target == MC_TARGET_TENON; }
static int target_windows(void) { return g_target == MC_TARGET_WINDOWS; }

/* 以寄存器值作为退出码终止进程
 *   host    ：mov eax,60（__NR_exit）—— 宿主内核回收
 *   Tenon   ：mov eax,28（SYS_EXIT）—— 内核 task_exit()，hlt 在 ring3 下 #GP
 *   Windows ：ecx = 退出码 + `call [__imp_ExitProcess]`（Win64 首个整型实参在 ecx） */
static void emit_exit_code(struct buf *b, const char *code_operand)
{
    if (target_windows()) {
        bfmt(b, "    mov ecx, %s\n", code_operand);
        /* Linux exit(2) 只保留低 8 位；ExitProcess 收完整 32 位 —— 取低 8 位以与宿主目标的
         * 退出码口径一致（致命码 70/71/134/137/138/139/140 均 < 256，不受影响） */
        braw(b, "    and ecx, 255\n");
        braw(b, "    call qword ptr [rip + __imp_ExitProcess]\n");
        /* ExitProcess 不返回；万一返回就原地停住 */
        int hl = new_label();
        bfmt(b, ".Lexit_halt_%d:\n", hl);
        bfmt(b, "    jmp .Lexit_halt_%d\n", hl);
        return;
    }
    bfmt(b, "    mov edi, %s\n", code_operand);
    bfmt(b, "    mov eax, %d\n", target_tenon() ? 28 : 60);
    braw(b, "    syscall\n");
    if (target_tenon()) {
        /* SYS_EXIT 不返回；万一返回就原地停住（内置汇编器不支持 jmp $ 写法） */
        int hl = new_label();
        bfmt(b, ".Lexit_halt_%d:\n", hl);
        bfmt(b, "    jmp .Lexit_halt_%d\n", hl);
    }   /* SYS_EXIT 不返回；落空时自陷 */
}
static long g_heap_size = 0;   /* 堆上限：0 = 不限制，由 OS 资源决定（--heap-size 可设硬上限） */
void mc_codegen_set_heap_size(long bytes) { g_heap_size = bytes; }

/* 发射一次边界检查：入口 rcx = 数组基址、rax = 下标（已按宽度扩展，未缩放）
 * 长度头在 [base-8]（`new T[...]` 与字符串常量都带）→ 越界调用 `__bounds_fail`（退出码 134）
 * 只对**数组**类型做（裸指针指向的对象没有长度头，无从判定）
 * `--nil-check`（可执行单元）下：数组基址为 0 走 `__nil_fail`（"null dereference"，139），
 * 非「越界」；只有 `--nil-check` 时也发射基址非 0 检查 */
static void emit_bounds_check_ex(struct buf *b, int is_signed, int line, long long static_len)
{
    int nil_active = g_nil_check && !g_library_mode;
    if (!g_bounds_check && !nil_active) return;
    /* 编译期已知长度的数组（栈上定长 `s32[3] a;` / `new s32[3]`）：没有长度头，直接与常量比较
     * 早先统一读 [base-8] —— 对这类数组那是**相邻栈槽**，判定随布局漂移（可能漏判/误判） */
    if (static_len >= 0 && g_bounds_check) {
        int ok = new_label(), lbf = new_label();
        if (nil_active) {
            int lnil = new_label();
            braw(b, "    test rcx, rcx\n");
            bfmt(b, "    jnz .L%d\n", lnil);
            if (line > 0) bfmt(b, "    mov r8d, %d\n", line);
            braw(b, "    call __nil_fail\n");
            bfmt(b, ".L%d:\n", lnil);
        }
        if (is_signed) { braw(b, "    test rax, rax\n"); bfmt(b, "    js .L%d\n", lbf); }
        bfmt(b, "    cmp rax, %lld\n", static_len);
        bfmt(b, "    jb .L%d\n", ok);
        bfmt(b, ".L%d:\n", lbf);
        if (line > 0) bfmt(b, "    mov r8d, %d\n", line);
        braw(b, "    call __bounds_fail\n");
        bfmt(b, ".L%d:\n", ok);
        return;
    }
    if (!g_bounds_check) {
        int ok = new_label();
        braw(b, "    test rcx, rcx\n");
        bfmt(b, "    jnz .L%d\n", ok);
        if (line > 0) bfmt(b, "    mov r8d, %d\n", line);
        braw(b, "    call __nil_fail\n");
        bfmt(b, ".L%d:\n", ok);
        return;
    }
    int lok = new_label(), lbf = new_label(), lnil = new_label();
    int use_nil = nil_active;
    braw(b, "    test rcx, rcx\n");
    if (use_nil) {
        bfmt(b, "    jnz .L%d\n", lnil);
        if (line > 0) bfmt(b, "    mov r8d, %d\n", line);
        braw(b, "    call __nil_fail\n");
        bfmt(b, ".L%d:\n", lnil);
    } else {
        bfmt(b, "    jz .L%d\n", lbf);
    }
    if (is_signed) { braw(b, "    test rax, rax\n"); bfmt(b, "    js .L%d\n", lbf); }
    braw(b, "    mov rdx, [rcx - 8]\n");          /* 元素个数 */
    braw(b, "    cmp rax, rdx\n");
    bfmt(b, "    jb .L%d\n", lok);
    bfmt(b, ".L%d:\n", lbf);
    if (line > 0) bfmt(b, "    mov r8d, %d\n", line);
    braw(b, "    call __bounds_fail\n");          /* 不返回 */
    bfmt(b, ".L%d:\n", lok);
}

/* 空指针检查：对寄存器里的对象指针做非 0 断言；失败打行号并以 139 退出 */
static void emit_nil_check(struct buf *b, const char *reg, int line)
{
    if (!g_nil_check || g_library_mode) return;
    int ok = new_label();
    bfmt(b, "    test %s, %s\n", reg, reg);
    bfmt(b, "    jnz .L%d\n", ok);
    if (line > 0) bfmt(b, "    mov r8d, %d\n", line);
    braw(b, "    call __nil_fail\n");          /* 不返回 */
    bfmt(b, ".L%d:\n", ok);
}

/* 静态长度：`s32[3] a;` / `new s32[3]` 的类型带字面量长度 ⇒ 返回该值；无静态长度时 -1（用长度头） */
static long long static_array_len(const struct mc_type *at)
{
    if (!at || at->tkind != MT_ARRAY || !at->size) return -1;
    if (at->size->kind != MCN_INT_LIT) return -1;
    long long v = ((struct mc_int_lit *)at->size)->value;
    return v >= 0 ? v : -1;
}

/* 库单元模式（规范 15.4.1）：不发射 `_start` 与运行时实现 —— 库只引用运行时符号
 * （__alloc/__free/__throw/... 留作**未定义外部符号**，由应用单元或 loader 提供），
 * 于是链接后全局只有一个堆/清理链，跨单元的对象分配与释放仍然一致
 * 库单元还会额外发射 `.mortise` 元数据段（见 emit_metadata） */
void mc_codegen_set_library(int on) { g_library_mode = on; }

/* 帧链槽位的寻址文本
 *
 * 应用单元里帧链是**每线程**的：`[r14 + 偏移]`（r14 由 `_start` 指向主线程状态块）
 * 但**库单元**（`--obj`）不发射运行时、也不经过 `_start`，r14 没有定义 ⇒ 库里回退到
 * `[rip + __cleanup_top]` / `[rip + __exc_top]` 这两个全局别名
 *
 * 别名与主线程状态块**同址**（见 `.bss` 里的顺序定义），所以库函数在主线程里调用时
 * 写的就是主线程的槽位，行为与全局写法一致
 *
 * 多线程尚未接入：届时新线程需要把自己的状态块装进 r14，而库代码仍走全局别名
 * —— 这要求库也在编译时知道线程模型；当前阶段多线程不可用，这一点已写进 docs/11 */
static const char *frame_slot_ref(int is_exc)
{
    if (g_library_mode) return is_exc ? "[rip + __exc_top]" : "[rip + __cleanup_top]";
    return is_exc ? "[r14 + 8]" : "[r14]";
}

/* 库单元身份路径（各顶层声明共同的 `pkg.ns`，与 `.mortise` 的 `path` 行同规则）
 * 用于给库的枚举初始化函数生成**跨库唯一**的全局符号（多个库同名 `__enum_init` 会链接冲突） */
static int lib_identity_path(const struct mc_node *root, char *out, size_t n)
{
    const char *fpkg = NULL, *fns = NULL;
    char pkg_fb[512] = {0}, ns_fb[256] = {0};
    for (const struct mc_node *x = root; x; x = x->next) {
        const char *p = NULL, *q = NULL;
        if (x->kind == MCN_CLASS) { p = ((struct mc_class *)x)->decl_pkg; q = ((struct mc_class *)x)->decl_ns; }
        else if (x->kind == MCN_METHOD) { p = ((struct mc_member *)x)->decl_pkg; q = ((struct mc_member *)x)->decl_ns; }
        else if (x->kind == MCN_GLOBAL) { p = ((struct mc_global *)x)->decl_pkg; q = ((struct mc_global *)x)->decl_ns; }
        else if (x->kind == MCN_ANNOT_DECL) { p = ((struct mc_annot_decl *)x)->decl_pkg; q = ((struct mc_annot_decl *)x)->decl_ns; }
        else if (x->kind == MCN_PACKAGE) {
            if (!pkg_fb[0]) {
                const struct mc_lexpath *lp = (const struct mc_lexpath *)x;
                size_t off = 0;
                for (int i = 0; i < lp->nsegs && off + 2 < sizeof pkg_fb; i++)
                    off += (size_t)snprintf(pkg_fb + off, sizeof pkg_fb - off, "%s%s",
                                            i ? "." : "", lp->segs[i]);
            }
            continue;
        } else if (x->kind == MCN_NAMESPACE || x->kind == MCN_LIBRARY) {
            if (!ns_fb[0]) {
                const char *nm = (x->kind == MCN_NAMESPACE)
                               ? ((const struct mc_ident *)x)->name
                               : (((const struct mc_lexpath *)x)->nsegs > 0
                                  ? ((const struct mc_lexpath *)x)->segs[0] : NULL);
                if (nm) snprintf(ns_fb, sizeof ns_fb, "%s", nm);
            }
            continue;
        } else continue;
        if (q && !fns) { fns = q; fpkg = p; }
    }
    if (fns) snprintf(out, n, "%s%s%s", fpkg ? fpkg : "", fpkg ? "." : "", fns);
    else if (ns_fb[0]) snprintf(out, n, "%s%s%s", pkg_fb[0] ? pkg_fb : "",
                                pkg_fb[0] ? "." : "", ns_fb);
    else out[0] = 0;
    return out[0] != 0;
}

static void lib_enum_init_symbol(const struct mc_node *root, char *out, size_t n)
{
    char path[800];
    if (lib_identity_path(root, path, sizeof path)) {
        for (char *p = path; *p; p++) if (*p == '.') *p = '$';
        snprintf(out, n, "%s$enum_init", path);
    } else snprintf(out, n, "__lib_enum_init");
}

/* 正在生成某个 `from <T> v {...}` 体内码时的本类名（供 `construct ...` 简写使用） */
static const char *g_conv_from_cls = NULL;

/* 控制流标签分配：**全局唯一**（`new_label()` 时代每个函数从 0 重新开始，
 * 不同函数会生成同名 `.L0`） */
static int new_label(void) { return g_seq++; }

/* 块作用域：记录进入时的变量链表头与入口缓冲位置，用于离开时反向销毁本块的类局部变量 */
struct cg_scope { struct cg_var *vars_head; struct cg_scope *next; int lab; size_t entry_pos; };

/* 循环快照占位记录：入口与 break/continue 先写标记，函数体生成完按循环内帧计数回填 */
struct cg_loop_meta { int id; int rsp_off, cln_off; int restores; int needs_restore; struct cg_loop_meta *next; };

struct cg_loop { int break_label, continue_label; int fin_depth; struct cg_var *vars_at_entry; struct cg_loop *next;
                int is_switch; struct cg_scope *scope_mark; int id; int frame_base; struct cg_loop_meta *meta; };

/* try/finally 的「待执行 finally」上下文：进入 try 体/各 catch 体时压栈，构造结束弹栈
 *  - return 按内→外顺序执行所有待执行 finally
 *  - break/continue 只执行「比目标循环更内层」的那些（用 fin->loop_depth > loop->fin_depth 过滤）
 *  - 每个上下文对应一个运行时「finally 清理帧」：异常经过 catch 体/本层收尾路径时由 handler 执行 finally */
struct cg_fin { const struct mc_node *body; int loop_depth; struct cg_fin *next; };

struct cg_func {
    struct cg_var *vars;   /* 局部变量（含参数），新变量插表头 */
    struct cg_var *all_vars;   /* 本函数出现过的全部变量（含已出作用域者；序言清零用） */
    int frame;             /* 栈帧大小 */
    int anon;              /* 匿名槽计数（new 对象） */
    struct cg_loop *loops; /* 循环上下文栈（break/continue） */
    struct cg_scope *scopes; /* 块作用域栈 */
    struct cg_fin *fins;   /* 待执行 finally 栈（见 cg_fin） */
    int fin_depth;         /* 当前 finally 栈深度（循环入口快照用） */
    struct cg_loop_meta *loop_metas; /* 循环快照标记记录 */
    int frame_pushes;      /* 已发射运行时清理/异常帧计数（循环快照判定用） */
    const struct mc_type *ret; /* 本函数返回类型（浮点返回宽度转换用） */
    int depth;             /* 递归深度（gen_expr/gen_stmt）：超限报错而非爆栈 */
    int in_finally;        /* 正在生成 finally 体：其 return/break/continue/throw 会覆写待处理异常 */
    int is_iteration;      /* 正在生成 `__iteration` 体：`return a, b;` 的第二值写 rdx */
    struct buf land;       /* try 落地 handler 缓冲区（函数尾发射） */
    /* 内联汇编解析上下文：当前函数声明/源文件/命名空间与全局数据可见性判定 */
    const struct mc_member *fn_member;
    const char *fn_file, *fn_pkg, *fn_ns;
};

static struct cg_var *find_var(struct cg_func *f, const char *name)
{
    for (struct cg_var *v = f->vars; v; v = v->next)
        if (strcmp(v->name, name) == 0) return v;
    return NULL;
}

static struct cg_var *add_var(struct cg_func *f, const char *name, int size, const char *type_name, const struct mc_type *type)
{
    struct cg_var *v = (struct cg_var *)calloc(1, sizeof *v);
    v->name = strdup(name);
    v->type_name = type_name ? strdup(type_name) : NULL;
    v->type = type;
    v->size = size;
    v->alive = 1;
    int slot = (size + 7) & ~7;   /* 槽位对齐到 8 字节 */
    f->frame += slot;
    v->offset = -f->frame;
    v->next = f->vars;
    f->vars = v;
    v->all_next = f->all_vars;
    f->all_vars = v;
    return v;
}

/* sema 的成员声明类 → 当前发射上下文里的对应类
 * `Child<T> extends Base<T>` 的成员在 sema 里解析到 **Base<T> 的父类检查视图**（名字带 T），
 * 而发射侧只有 Base 的具体化实例（Base$s32）；按类身份沿 this 的父链取具体化那个
 * 非泛型声明类原样返回（既有跨类/接口符号规则不变） */
static const struct mc_class *map_member_owner(struct cg_func *f, const struct mc_class *owner)
{
    if (!owner || (!owner->generics && !owner->inst_of)) return owner;
    /* 实例视图的发射名与某个已特化类同名 ⇒ 那个类已经是对应符号的承载者（* `Foo<s32>` 视图与 `Foo$s32` 实例），原样返回；模板视图（`Base<T>`）才需要按身份映射 */
    if (owner->inst_of && find_mc_class(mc_key(owner))) return owner;
    const struct mc_class *want = owner;
    while (want && want->inst_of) want = want->inst_of;
    struct cg_var *tv = find_var(f, "this");
    struct mc_class *cur = (tv && tv->type_name) ? find_mc_class(tv->type_name) : NULL;
    for (const struct mc_class *k = cur; k; k = mc_parent(k)) {
        const struct mc_class *id = k;
        while (id && id->inst_of) id = id->inst_of;
        if (id == want) return k;
    }
    return owner;
}

/* 被调函数/类名的**源码名**（末段）：`f(...)` / `ns::f(...)` / `Type(args)` / `ns::Type(args)`
 * 命名空间限定的名字由 sema 解析（`mc_call.resolved_decl`），此处只取源码名做回退与构造判定
 * 返回 NULL 表示非顶层函数调用（方法调用 / 构造调用） */
static const char *callee_fn_name(const struct mc_node *fn)
{
    if (!fn) return NULL;
    if (fn->kind == MCN_IDENT) return ((struct mc_ident *)fn)->name;
    if (fn->kind == MCN_NS_MEMBER) return ((struct mc_memberx *)fn)->name;
    return NULL;
}

/* 返回调用 c 中第 k 个实参对应的形参类型；无法确定为 NULL
 * 用于判定"按值移交所有权的类实参"（引用形参 MT_REF 会被 type_has_dtor 自然排除） */
static const char *expr_class(struct cg_func *f, const struct mc_node *n);   /* 接收者静态类（callee_params 用） */

static const struct mc_type *expr_type(struct cg_func *f, const struct mc_node *n);   /* 泛型形参替换用 */

/* 成员节点（METHOD/OVERRIDE/CONSTRUCTOR）的形参表 */
static const struct mc_node *member_params_of(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->params;
    if (m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR ||
        m->kind == MCN_DESTRUCTOR || m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
        return ((const struct mc_member *)m)->params;
    return NULL;
}

static const struct mc_node *callee_params(struct cg_func *f, const struct mc_call *c)
{
    const struct mc_node *params = NULL;
    const struct mc_node *fp = c->fn;
    /* 顶层函数：形参直接取 sema 解析出的声明 —— 同名函数存在于多个命名空间时，
     * 「按名字在 g_root 里线性查找」会命中的是另一个命名空间的声明（类型/所有权判定全错） */
    if (c->resolved_decl && c->resolved_decl->kind == MCN_METHOD)
        return ((const struct mc_member *)c->resolved_decl)->params;
    /* 构造调用 `Type(args)`：sema 把选中的构造器盖在 resolved_member 上
     * 泛型特化：声明构造器的形参含类型参数（未替换），改取目标类克隆成员的形参 */
    const struct mc_node *rm = c->resolved_member;
    if (rm && rm->kind == MCN_CONSTRUCTOR) {
        const char *cn0 = (c->resolved_decl && c->resolved_decl->kind == MCN_CLASS)
                        ? mc_key((const struct mc_class *)c->resolved_decl)
                        : callee_fn_name(fp);
        const struct mc_node *act = class_ctor_by_sig(find_mc_class(cn0),
                                                      member_sig_text_of(rm));
        return act ? member_params_of(act) : member_params_of(rm);
    }
    const char *fname = callee_fn_name(fp);
    if (fname) {
        const char *name = fname;
        for (const struct mc_node *n = g_root; n; n = n->next)
            if (n->kind == MCN_METHOD && strcmp(((struct mc_member *)n)->name, name) == 0) {
                params = ((struct mc_member *)n)->params; break;
            }
    } else if (fp->kind == MCN_MEMBER) {
        struct mc_memberx *m = (struct mc_memberx *)fp;
        const struct mc_type *ot = NULL;
        struct cg_var *rv = NULL;    /* 接收者变量（`this` 的 cg_var.type 为 NULL，只有 type_name） */
        if (m->obj->kind == MCN_IDENT) {
            rv = find_var(f, ((struct mc_ident *)m->obj)->name);
            if (rv) ot = rv->type;
        } else if (m->obj->kind == MCN_THIS) {
            rv = find_var(f, "this");
            if (rv) ot = rv->type;
        }
        /* `this.method(...)` 的 this 只有 type_name（type 为 NULL）：回退按名字找类，
         * 形参表查不到 ⇒ 拥有类实参不标记 move（`forward(P q){ this.take(q); }`
         * 会因此双重析构） */
        const char *cn = NULL;
        if (ot && ot->tkind == MT_PRIMARY) cn = class_type_name(ot);
        else if (rv && rv->type_name) cn = rv->type_name;
        else if (m->obj) cn = expr_class(f, m->obj);   /* `this.inner.method(...)` / 链式调用 */
        if (cn) {
            /* `class_type_name` 返回的是**类身份**（通常是限定符号名），故用
             * `class_key_match`（同时接受源码名与符号名）比较 —— 用 `->name`
             * 直接比时文件局部类加了词干前缀后查不到方法，形参类型丢失
             * （f32 形参退化成 f64，实参不再 cvtsd2ss，运行值错） */
            /* 用 `find_mc_class`（同时覆盖**本单元类**与**库元数据里的外部类**）：
             * 只遍历 g_root 时跨库方法调用的形参表查不到 ⇒ 变参不打包、
             * 实参类型（f32 收窄等）也丢失
             * 同名重载按 resolved_member 的签名挑中声明 —— 泛型接收者走
             * 「接收者类 → 成员」查找（特化类成员的类型参数已替换），不用声明成员的形参 */
            struct mc_class *cl = find_mc_class(cn);
            const char *want_sig = member_sig_text_of(rm);
            const struct mc_node *first = NULL, *hit = NULL;
            for (const struct mc_node *mm = cl ? cl->members : NULL; mm; mm = mm->next) {
                if (mm->kind != MCN_METHOD && mm->kind != MCN_OVERRIDE) continue;
                const char *mn = member_impl_name_of(mm);
                const char *imn = (mm->kind == MCN_OVERRIDE)
                                ? ((const struct mc_override *)mm)->iface_method : NULL;
                if (!((mn && strcmp(mn, m->name) == 0) || (imn && strcmp(imn, m->name) == 0)))
                    continue;
                if (!first) first = mm;
                if (!want_sig) { hit = mm; break; }   /* 无签名信息：按名第一个（旧行为） */
                const char *csig = member_sig_text_of(mm);
                if (csig && strcmp(csig, want_sig) == 0) { hit = mm; break; }
            }
            if (!hit && !want_sig) hit = first;       /* 过渡期：resolved_member 尚未盖章 */
            params = hit ? member_params_of(hit) : NULL;
            /* 泛型接收者（声明骨架被命中时）：形参里的类型参数按接收者实参替换，
             * 拥有类实参不标记 move（List<String>.add(s) 双重释放） */
            if (params && cl && cl->generics) {
                const struct mc_type *rt = expr_type(f, m->obj);
                if (rt && rt->generics)
                    params = clone_list(params, cl->generics->params, rt->generics->params);
            }
        }
    }
    /* 类查找失败（或类未知）：回退声明成员的形参表（泛型下类型参数未替换，
     * 只作宽度/所有权判定的最后兜底） */
    if (!params && rm && (rm->kind == MCN_METHOD || rm->kind == MCN_OVERRIDE)) {
        params = member_params_of(rm);
        /* 同上：声明成员形参含类型参数 → 按接收者静态类型的实参替换 */
        if (params && c->resolved_owner && c->resolved_owner->generics && fp->kind == MCN_MEMBER) {
            const struct mc_type *rt = expr_type(f, ((struct mc_memberx *)fp)->obj);
            if (rt && rt->generics)
                params = clone_list(params, c->resolved_owner->generics->params,
                                    rt->generics->params);
        }
    }
    return params;
}

static const struct mc_type *callee_param_type(struct cg_func *f, const struct mc_call *c, int k)
{
    const struct mc_node *params = callee_params(f, c);
    if (!params) return NULL;
    int i = 0;
    for (const struct mc_node *p = params; p; p = p->next) {
        if (i == k) return ((struct mc_param *)p)->type;
        i++;
    }
    return NULL;
}

/* ---------- 表达式静态类型解析（供嵌套成员访问 / 下标 / 调用结果定位字段） ---------- */
static const char *expr_class(struct cg_func *f, const struct mc_node *n);
static const struct mc_type *expr_type(struct cg_func *f, const struct mc_node *n);

/* 成员名/成员类型：MCN_OVERRIDE 是**独立的结构体**（mc_override），
 * 按 struct mc_member 解释会读到 NULL（字段偏移完全不同，按名匹配方法时崩溃） */
static const char *member_name_of(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->name;
    if (m->kind == MCN_METHOD || m->kind == MCN_FIELD || m->kind == MCN_CONSTRUCTOR ||
        m->kind == MCN_DESTRUCTOR || m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
        return ((const struct mc_member *)m)->name;
    return NULL;
}
static const struct mc_type *member_type_of(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->type;
    if (m->kind == MCN_METHOD || m->kind == MCN_FIELD || m->kind == MCN_CONSTRUCTOR ||
        m->kind == MCN_DESTRUCTOR || m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
        return ((const struct mc_member *)m)->type;
    return NULL;
}

/* AST 中类 cls（含继承）的字段类型；无则 NULL */
static const struct mc_type *class_field_type(const char *cls, const char *field)
{
    struct mc_class *c = cls ? find_mc_class(cls) : NULL;
    while (c) {
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_FIELD && strcmp(((struct mc_member *)m)->name, field) == 0)
                return ((struct mc_member *)m)->type;
        c = mc_parent(c);
    }
    return NULL;
}

/* 调用表达式的静态返回类型（顶层函数或类方法）；无则 NULL */
/* 由类名造一个「类型占位」（供 `Type(args)` / `throw Type;` 构造调用表达式使用；池式复用） */
static const struct mc_type *class_name_type(const char *name)
{
    static struct mc_type pool[8];
    static int idx = 0;
    struct mc_type *t = &pool[idx];
    idx = (idx + 1) % 8;
    memset(t, 0, sizeof *t);
    t->tkind = MT_PRIMARY;
    t->name = (char *)name;
    return t;
}

/* 表达式是否为「构造器调用表达式」`Type(args)`：被调用名是类 */
static int call_is_construction(struct cg_func *f, const struct mc_call *c)
{
    (void)f;
    if (!c) return 0;
    /* sema 的解析结果最权威（命名空间限定的 `ns::Type(args)` 也在内） */
    if (c->resolved_decl) return c->resolved_decl->kind == MCN_CLASS;
    const char *nm = callee_fn_name(c->fn);   /* `Type(args)` 或 `ns::Type(args)` */
    return nm && find_mc_class(nm) != NULL;
}

static const struct mc_type *callee_ret_type(struct cg_func *f, const struct mc_call *c)
{
    const struct mc_node *fn = c->fn;
    /* sema 解析出的声明优先：顶层函数返回类型 / 构造调用返回该类 */
    if (c->resolved_decl) {
        if (c->resolved_decl->kind == MCN_METHOD)
            return ((const struct mc_member *)c->resolved_decl)->type;
        if (c->resolved_decl->kind == MCN_CLASS)
            return class_name_type(((const struct mc_class *)c->resolved_decl)->name);
    }
    const char *fname = callee_fn_name(fn);
    if (fname) {
        const char *name = fname;
        if (fn->kind == MCN_IDENT && find_mc_class(name))
            return class_name_type(name);   /* `Type(args)` 构造调用 → 类类型 */
        for (const struct mc_node *n = g_root; n; n = n->next)
            if (n->kind == MCN_METHOD && strcmp(((struct mc_member *)n)->name, name) == 0)
                return ((struct mc_member *)n)->type;
    } else if (fn->kind == MCN_MEMBER) {
        struct mc_memberx *m = (struct mc_memberx *)fn;
        const char *cn = expr_class(f, m->obj);
        struct mc_class *cl = cn ? find_mc_class(cn) : NULL;
        while (cl) {
            for (const struct mc_node *mm = cl->members; mm; mm = mm->next) {
                /* iteration 在 codegen 里的协议名是 `__iteration`，返回类型是 T[] */
                if (mm->kind == MCN_ITERATION) {
                    if (strcmp(m->name, "__iteration") == 0) {
                        const struct mc_member *im = (const struct mc_member *)mm;
                        if (!im->iter_ret) {
                            struct mc_type *arr = (struct mc_type *)calloc(1, sizeof *arr);
                            arr->base.kind = MCN_TYPE;
                            arr->tkind = MT_ARRAY;
                            arr->elem = im->type;
                            ((struct mc_member *)im)->iter_ret = arr;
                        }
                        return im->iter_ret;
                    }
                    continue;
                }
                if (mm->kind == MCN_METHOD || mm->kind == MCN_OVERRIDE) {
                    const char *mn = member_name_of(mm);
                    if (mn && strcmp(mn, m->name) == 0) return member_type_of(mm);
                }
            }
            cl = mc_parent(cl);
        }
    }
    return NULL;
}

/* 调用是否返回「堆运行时数组」（`new T[非常量长度]`，分析见 ast.c）→ 调用方接管数组块所有权
 * 定长栈数组不算：其存储在被调用方栈帧里 */
static int call_returns_heap_array(const struct mc_call *c)
{
    if (!c || !c->fn) return 0;
    /* sema 解析出的声明优先：`ns::f()` 与「不同命名空间的同名函数」都要用**被调的那个**声明
     * （数组块所有权判定会取到另一个函数的返回值语义 → 要么泄漏要么多释放） */
    if (c->resolved_decl && c->resolved_decl->kind == MCN_METHOD)
        return mc_fn_returns_owned_array(g_root, c->resolved_decl);
    if (c->fn->kind != MCN_IDENT) return 0;
    const char *nm = ((struct mc_ident *)c->fn)->name;
    for (const struct mc_node *n = g_root; n; n = n->next) {
        if (n->kind == MCN_METHOD && strcmp(((struct mc_member *)n)->name, nm) == 0)
            return mc_fn_returns_owned_array(g_root, n);
        if (n->kind == MCN_CLASS)
            for (const struct mc_node *m = ((struct mc_class *)n)->members; m; m = m->next)
                if (m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE) {
                    const char *mn = member_name_of(m);
                    if (mn && strcmp(mn, nm) == 0) return mc_fn_returns_owned_array(g_root, m);
                }
    }
    return 0;
}

/* 临时数组分类（与 sema 的 expr_is_temp_array 对应，供 `foreach` 按值遍历判定）：
 *   0 = 非临时数组；1 = 堆数组（块需 __free）；2 = 定长栈数组（只释放元素）
 *   3 = 三元两分支堆/栈混合（无法安全决定是否 __free：不登记块清理，已知边角）
 * **变量**（IDENT）非临时量 —— 具名数组按借用视图处理（除非 `move`） */
static int cg_temp_array_kind(const struct mc_node *e, int depth)
{
    if (!e || depth <= 0) return 0;
    switch (e->kind) {
    case MCN_NEW: {
        const struct mc_new *x = (const struct mc_new *)e;
        const struct mc_type *t = (const struct mc_type *)x->type;
        if (!t || t->tkind != MT_ARRAY || !t->elem) return 0;
        if (x->lit) return 1;                                   /* 字面量：总是堆数组 */
        if (t->size && t->size->kind == MCN_INT_LIT) return 2;  /* 定长：栈内联 */
        return 1;                                               /* 运行时长度：堆 */
    }
    case MCN_CALL:
        return call_returns_heap_array((const struct mc_call *)e) ? 1 : 0;
    case MCN_TERNARY: {
        const struct mc_ternary *t = (const struct mc_ternary *)e;
        int ka = cg_temp_array_kind(t->a, depth - 1);
        int kb = cg_temp_array_kind(t->b, depth - 1);
        if (ka == 0 || kb == 0) return 0;
        return ka == kb ? ka : 3;
    }
    case MCN_CAST:
        return cg_temp_array_kind(((const struct mc_cast *)e)->operand, depth - 1);
    default:
        return 0;
    }
}

/* `Color.Red` / `ns::Color.Red`：成员访问的对象是**类名本身**（枚举常量由类型名限定）
 * 返回该枚举的类名；NULL；类名在单元内唯一，故限定形式只用末段名判定
 * 三个使用点（MCN_MEMBER 的码生 / expr_class / expr_type）一致；不一致时枚举常量访问会静默出错 */
static const char *enum_prefix(const struct mc_node *obj)
{
    const char *nm = NULL;
    if (!obj) return NULL;
    if (obj->kind == MCN_IDENT) nm = ((struct mc_ident *)obj)->name;
    else if (obj->kind == MCN_NS_MEMBER) nm = ((struct mc_memberx *)obj)->name;
    return (nm && class_is_enum(nm)) ? nm : NULL;
}

/* 枚举常量的**声明类**（规范 7.4：子类自动继承父类成员）
 * `Derived.A`（A 声明在父枚举 Base 里）用的是 Base 发射的单例 `.LEN_<Base>_A`：
 * 常量实例只在**声明它的枚举**里发射一份，按子类名去找会引用不存在的符号 */
static const char *enum_const_owner(const char *cls, const char *name)
{
    for (struct mc_class *c = cls ? find_mc_class(cls) : NULL;
         c; c = mc_parent(c)) {
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_ENUM_CONST && ((const struct mc_enum_const *)m)->name &&
                strcmp(((const struct mc_enum_const *)m)->name, name) == 0)
                return c->name;
    }
    return cls;
}

/* 同上，但返回**常量节点本身**（取它的 ival / is_data） */
static const struct mc_enum_const *enum_const_node(const char *cls, const char *name)
{
    for (struct mc_class *c = cls ? find_mc_class(cls) : NULL;
         c; c = mc_parent(c)) {
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_ENUM_CONST && ((const struct mc_enum_const *)m)->name &&
                strcmp(((const struct mc_enum_const *)m)->name, name) == 0)
                return (const struct mc_enum_const *)m;
    }
    return NULL;
}

/* 表达式是否是**枚举类型**（含变量 / 解引用等非恒定形状）
 * 只用 class_type_name 会漏掉 `*p` 这类（它的类型名是 mangled 的），
 * 故再按类型名查一次 class_is_enum */
static int is_enum_expr(struct cg_func *f, const struct mc_node *n)
{
    const struct mc_type *t = expr_type(f, n);
    if (!t) return 0;
    const char *cn = class_type_name(t);
    if (cn && class_is_enum(cn)) return 1;
    return t->name && class_is_enum(t->name);
}

/* 枚举类 `__value`（序号）字段的偏移；没有该字段时退 8
 * 单例的载荷槽就在这个偏移上（比较时按整数取值即读它） */
static int enum_value_offset(const char *cls)
{
    struct cg_class *c = cls ? find_class(cls) : NULL;
    struct cg_field *vf = (c && c->fields) ? find_field(c, "__value") : NULL;
    return vf ? vf->offset : 8;
}

/* 若 n 是**裸的** `Enum.Const`（对象是类型名）且该常量不带关联数据，
 * 取它的 ival（sema 已解析的元数据值）并置 *ok=1；未命中时 *ok=0 */
static long long enum_const_ival(const struct mc_node *n, int *ok)
{
    *ok = 0;
    if (!n || n->kind != MCN_MEMBER) return 0;
    const struct mc_memberx *m = (const struct mc_memberx *)n;
    const char *en = enum_prefix(m->obj);
    if (!en) return 0;
    const struct mc_enum_const *k = enum_const_node(enum_const_owner(en, m->name), m->name);
    if (!k || k->is_data) return 0;
    *ok = 1;
    return k->ival;
}

/* 表达式的静态类名（对象为类实例时）；无则 NULL */
static const char *expr_class(struct cg_func *f, const struct mc_node *n)
{
    if (!n) return NULL;
    if (n->kind == MCN_THIS) { struct cg_var *v = find_var(f, "this"); return v ? v->type_name : NULL; }
    /* `Color.Red` 的类是 Color（对象是类型名） */
    if (n->kind == MCN_MEMBER) {
        const char *en = enum_prefix(((struct mc_memberx *)n)->obj);
        if (en) return en;
    }
    /* 变量只有 `type_name`（没有 `type`）时直接给名字：接口/泛型静态类型下
     * `expr_type` 可能返回 NULL，但 `type_name` 仍带着类名 */
    if (n->kind == MCN_IDENT) {
        struct cg_var *v = find_var(f, ((struct mc_ident *)n)->name);
        if (v && v->type_name) return v->type_name;
    }
    const struct mc_type *t = expr_type(f, n);
    return t ? class_type_name(t) : NULL;
}

static const struct cg_field *bare_field_of(struct cg_func *f, const struct mc_ident *x);
static struct mc_type *field_type_of(const struct cg_field *fd);
static struct mc_type *mk_primary_of(const char *name);
static struct mc_type *arr_of(const struct mc_type *elem);
static void gen_expr(struct buf *b, struct cg_func *f, const struct mc_node *n);   /* 前向声明：变参打包要用 */

static const struct mc_type *expr_type(struct cg_func *f, const struct mc_node *n)
{
    if (!n) return NULL;
    switch (n->kind) {
        case MCN_IDENT: {
            struct mc_ident *id = (struct mc_ident *)n;
            struct cg_var *v = find_var(f, id->name);
            if (v) return v->type;
            if (id->resolved_global && id->resolved_global->kind == MCN_GLOBAL)
                return ((const struct mc_global *)id->resolved_global)->type;
            const struct cg_field *bf = bare_field_of(f, id);
            return bf ? field_type_of(bf) : NULL;
        }
        case MCN_NS_MEMBER: {
            const struct mc_memberx *m = (const struct mc_memberx *)n;
            if (m->resolved_global && m->resolved_global->kind == MCN_GLOBAL)
                return ((const struct mc_global *)m->resolved_global)->type;
            return NULL;
        }
        case MCN_THIS: return NULL;   /* 类名由 expr_class 直接给出 */
        case MCN_SUPER: {             /* 父类（字段布局为同一对象的前缀） */
            struct cg_var *v = find_var(f, "this");
            struct mc_class *c = v && v->type_name ? find_mc_class(v->type_name) : NULL;
            return mc_parent_key(c) ? class_name_type(mc_parent_key(c)) : NULL;
        }
        case MCN_NEW: return (const struct mc_type *)((struct mc_new *)n)->type;   /* `new T(...)` 的静态类型 */
        case MCN_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            /* `Color.Red` / `ns::Color.Red`：静态类型就是枚举 Color（对象是类型名，非值） */
            {
                const char *en = enum_prefix(m->obj);
                if (en) return class_name_type(en);
            }
            const char *pc = expr_class(f, m->obj);
            return pc ? class_field_type(pc, m->name) : NULL;
        }
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            const struct mc_type *at = expr_type(f, x->obj);
            /* 指针基址也要取元素类型；`char** p` 的 `p[1][0]` 外层按 4 字节加载
             * （读到 "hell"，非 'h'） */
            return (at && (at->tkind == MT_ARRAY || at->tkind == MT_PTR)) ? at->elem : NULL;
        }
        case MCN_CALL: return callee_ret_type(f, (const struct mc_call *)n);
        case MCN_BINARY: {
            /* 指针算术的类型仍是指针：*(p + 1) 的 expr_type 若是 NULL，
             * 解引用就按默认 8 字节取值（u8* 上读出多字节垃圾） */
            struct mc_binary *bin = (struct mc_binary *)n;
            const struct mc_type *lt = expr_type(f, bin->l);
            const struct mc_type *rt = expr_type(f, bin->r);
            if (lt && (lt->tkind == MT_PTR || lt->tkind == MT_ARRAY) && rt &&
                rt->tkind == MT_PRIMARY)
                return lt;
            if (rt && (rt->tkind == MT_PTR || rt->tkind == MT_ARRAY) && lt &&
                lt->tkind == MT_PRIMARY)
                return rt;
            return NULL;
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            if (u->op == OP_AMP) return expr_type(f, u->operand);
            /* `*p`：被指向的类型；一律 NULL 时「枚举指针的解引用」拿不到枚举
             * 类型（`*p != 1` 被漏判、不按整数比较，见 known-issues 特性 317 的仍存项） */
            if (u->op == OP_STAR) {
                const struct mc_type *pt = expr_type(f, u->operand);
                return (pt && (pt->tkind == MT_PTR || pt->tkind == MT_ARRAY)) ? pt->elem : NULL;
            }
            return NULL;
        }
        case MCN_TERNARY: {   /* 两分支同类型：取有类型的一支 */
            struct mc_ternary *t = (struct mc_ternary *)n;
            const struct mc_type *a = expr_type(f, t->a);
            return a ? a : expr_type(f, t->b);
        }
        case MCN_CAST: return ((struct mc_cast *)n)->type;   /* 显式转换：目标类型 */
        default: return NULL;
    }
}

/* 全局数据表达式取静态节点（ident/ns::name 由 sema 盖章） */
static const struct mc_global *global_of_ident(const struct mc_ident *id)
{
    if (!id || !id->resolved_global || id->resolved_global->kind != MCN_GLOBAL) return NULL;
    return (const struct mc_global *)id->resolved_global;
}

static const char *global_emit_sym(const struct mc_global *g)
{
    return (g->symname && g->symname[0]) ? g->symname : g->name;
}

static int global_is_copy_object(const struct mc_global *g)
{
    if (!g || !g->type) return 0;
    if (g->type->tkind == MT_PRIMARY && g->type->name) {
        const struct mc_class *c = find_mc_class(g->type->name);
        return c && c->is_copy;
    }
    return 0;
}

static void emit_global_addr(struct buf *b, const struct mc_global *g)
{
    bfmt(b, "    lea rax, [rip + %s]\n", global_emit_sym(g));
}

/* 全局对象作为值载入：数组/复制类给出对象地址；标量/指针按宽度读入 */
static void load_global_value(struct buf *b, const struct mc_global *g)
{
    const struct mc_type *t = g->type;
    if (!t) { braw(b, "    xor eax, eax\n"); return; }
    if (t->tkind == MT_ARRAY || global_is_copy_object(g)) { emit_global_addr(b, g); return; }
    if (t->tkind == MT_PRIMARY && t->name &&
        (strcmp(t->name, "f32") == 0 || strcmp(t->name, "f64") == 0)) {
        if (strcmp(t->name, "f32") == 0) bfmt(b, "    movss xmm0, dword ptr [rip + %s]\n", global_emit_sym(g));
        else bfmt(b, "    movsd xmm0, qword ptr [rip + %s]\n", global_emit_sym(g));
        return;
    }
    int sz = type_size(t);
    int sgn = t->tkind == MT_PRIMARY && t->name && int_name_is_signed(t->name);
    switch (sz) {
        case 1: bfmt(b, "    %s eax, byte ptr [rip + %s]\n", sgn ? "movsx" : "movzx", global_emit_sym(g)); break;
        case 2: bfmt(b, "    %s eax, word ptr [rip + %s]\n", sgn ? "movsx" : "movzx", global_emit_sym(g)); break;
        case 4: bfmt(b, "    mov eax, dword ptr [rip + %s]\n", global_emit_sym(g)); break;
        default: bfmt(b, "    mov rax, qword ptr [rip + %s]\n", global_emit_sym(g)); break;
    }
}

/* 全局标量/指针赋值：值在 rax（或浮点在 xmm0） */
static void store_global_value(struct buf *b, const struct mc_global *g)
{
    const struct mc_type *t = g->type;
    if (!t) return;
    if (t->tkind == MT_PRIMARY && t->name &&
        (strcmp(t->name, "f32") == 0 || strcmp(t->name, "f64") == 0)) {
        if (strcmp(t->name, "f32") == 0) bfmt(b, "    movss dword ptr [rip + %s], xmm0\n", global_emit_sym(g));
        else bfmt(b, "    movsd qword ptr [rip + %s], xmm0\n", global_emit_sym(g));
        return;
    }
    int sz = type_size(t);
    switch (sz) {
        case 1: bfmt(b, "    mov byte ptr [rip + %s], al\n", global_emit_sym(g)); break;
        case 2: bfmt(b, "    mov word ptr [rip + %s], ax\n", global_emit_sym(g)); break;
        case 4: bfmt(b, "    mov dword ptr [rip + %s], eax\n", global_emit_sym(g)); break;
        default: bfmt(b, "    mov qword ptr [rip + %s], rax\n", global_emit_sym(g)); break;
    }
}

/* ---------- 内联汇编语句：原文扫描与重写 ----------
 * `[name]`：局部变量/形参（含 this）→ `[rbp±off]`；可见全局数据 → `[rip + sym]`
 *           寄存器名优先按寄存器原样保留；解析不了的 `[name]` 报编译期错误
 * 块内标签 `name:` 与跳转/调用引用改写成 `__iasm$<块号>$<name>`（不泄漏到其它块）
 * 只改写标记区间，原文其余字节逐字保留 */
struct iasm_label { char *name; char *uniq; };
struct iasm_edit { size_t start, end; char *rep; };
struct iasm_ctx {
    const char *text; size_t len;
    struct cg_func *f;
    const struct mc_member *fn;
    const char *file, *pkg, *ns, *fn_name;
    unsigned body_line;
    int id;
    struct iasm_label *labels; int nlabels, caplabels;
    struct iasm_edit *edits; int nedits, capedits;
    int err; char errbuf[320];
};

static unsigned iasm_src_line(struct iasm_ctx *c, size_t pos)
{
    unsigned line = c->body_line ? c->body_line : 1;
    size_t lim = pos < c->len ? pos : c->len;
    for (size_t k = 0; k < lim; k++)
        if (c->text[k] == '\n') line++;
    return line;
}

static void iasm_err(struct iasm_ctx *c, size_t pos, const char *fmt, ...)
{
    if (c->err) return;
    char msg[220];
    va_list ap; va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    snprintf(c->errbuf, sizeof c->errbuf, "inline asm in function '%s' line %u: %s",
             c->fn_name ? c->fn_name : "?", iasm_src_line(c, pos), msg);
    c->err = 1;
}

static int iasm_lower(int ch) { return (ch >= 'A' && ch <= 'Z') ? ch + 32 : ch; }
static int iasm_eq_ci(const char *s, size_t n, const char *lit)
{
    size_t l = strlen(lit);
    if (n != l) return 0;
    for (size_t k = 0; k < n; k++)
        if (iasm_lower((unsigned char)s[k]) != lit[k]) return 0;
    return 1;
}

/* 寄存器名（含 8/16/32/64 位、r8-r15 变体、xmm/ymm/zmm、rip）：`[name]` 中优先按寄存器 */
static int iasm_is_register(const char *s, size_t n)
{
    static const char *const regs[] = {
        "rax", "eax", "ax", "al", "ah", "rcx", "ecx", "cx", "cl", "ch",
        "rdx", "edx", "dx", "dl", "dh", "rbx", "ebx", "bx", "bl", "bh",
        "rsp", "esp", "sp", "spl", "rbp", "ebp", "bp", "bpl",
        "rsi", "esi", "si", "sil", "rdi", "edi", "di", "dil",
        "rip", "eip", "ip", NULL
    };
    for (int k = 0; regs[k]; k++)
        if (iasm_eq_ci(s, n, regs[k])) return 1;
    if (n >= 2 && (s[0] == 'r' || s[0] == 'R')) {
        size_t k = 1; int num = 0, digits = 0;
        while (k < n && isdigit((unsigned char)s[k])) { num = num * 10 + (s[k] - '0'); k++; digits++; }
        if (digits >= 1 && digits <= 2 && num >= 8 && num <= 15) {
            if (k == n) return 1;
            if (k + 1 == n && (s[k] == 'd' || s[k] == 'w' || s[k] == 'b')) return 1;
        }
    }
    if (n >= 4 && (iasm_eq_ci(s, 3, "xmm") || iasm_eq_ci(s, 3, "ymm") || iasm_eq_ci(s, 3, "zmm"))) {
        size_t k = 3; int digits = 0;
        while (k < n && isdigit((unsigned char)s[k])) { k++; digits++; }
        if (k == n && digits >= 1 && digits <= 2) return 1;
    }
    return 0;
}

static int iasm_name_start(int ch) { return isalpha((unsigned char)ch) || ch == '_' || ch == '.' || ch == '$'; }
static int iasm_name_char(int ch) { return isalnum((unsigned char)ch) || ch == '_' || ch == '.' || ch == '$'; }

static struct iasm_label *iasm_find_label(struct iasm_ctx *c, const char *name)
{
    for (int k = 0; k < c->nlabels; k++)
        if (strcmp(c->labels[k].name, name) == 0) return &c->labels[k];
    return NULL;
}

static void iasm_add_label(struct iasm_ctx *c, size_t pos, const char *name)
{
    if (c->err) return;
    if (iasm_find_label(c, name)) {
        iasm_err(c, pos, "duplicate inline asm label '%s' in the same block", name);
        return;
    }
    if (c->nlabels == c->caplabels) {
        c->caplabels = c->caplabels ? c->caplabels * 2 : 8;
        c->labels = (struct iasm_label *)realloc(c->labels, sizeof *c->labels * (size_t)c->caplabels);
    }
    size_t ul = strlen(name) + 48;
    char *u = (char *)malloc(ul);
    snprintf(u, ul, "__iasm$%d$%s", c->id, name);
    c->labels[c->nlabels].name = strdup(name);
    c->labels[c->nlabels].uniq = u;
    c->nlabels++;
}

static void iasm_add_edit(struct iasm_ctx *c, size_t start, size_t end, const char *rep)
{
    if (c->err) return;
    if (c->nedits == c->capedits) {
        c->capedits = c->capedits ? c->capedits * 2 : 16;
        c->edits = (struct iasm_edit *)realloc(c->edits, sizeof *c->edits * (size_t)c->capedits);
    }
    c->edits[c->nedits].start = start;
    c->edits[c->nedits].end = end;
    c->edits[c->nedits].rep = strdup(rep);
    c->nedits++;
}

static const struct mc_global *iasm_find_global(struct iasm_ctx *c, const char *name, size_t pos)
{
    const struct mc_global *hit = NULL;
    const char *hit_sym = NULL;
    for (const struct mc_node *n = g_root; n; n = n->next) {
        if (n->kind != MCN_GLOBAL) continue;
        const struct mc_global *g = (const struct mc_global *)n;
        if (!g->name || strcmp(g->name, name) != 0) continue;
        int vis = 0;
        if (g->is_export || g->is_extern) vis = 1;
        else if (g->decl_ns) {
            if (c->ns && g->decl_ns && strcmp(c->ns, g->decl_ns) == 0 &&
                ((g->decl_pkg && c->pkg && strcmp(g->decl_pkg, c->pkg) == 0) ||
                 (!g->decl_pkg && !c->pkg)))
                vis = 1;
        } else {
            const char *gf = g->decl_file ? g->decl_file : g->base.src_file;
            if (gf && c->file && strcmp(gf, c->file) == 0) vis = 1;
        }
        if (!vis) continue;
        const char *sym = (g->symname && g->symname[0]) ? g->symname : g->name;
        if (hit) {
            if (hit_sym && strcmp(hit_sym, sym) == 0) continue;
            iasm_err(c, pos, "ambiguous global data name '%s' in inline asm", name);
            return NULL;
        }
        hit = g; hit_sym = sym;
    }
    if (!hit) {
        iasm_err(c, pos, "unknown operand '[%s]' (not a local variable, parameter, or visible global data)", name);
        return NULL;
    }
    return hit;
}

/* 返回 1 = 重写，0 = 原样（寄存器/裸符号），-1 = 错误 */
static int iasm_rewrite_bracket(struct iasm_ctx *c, size_t pos, const char *inner, size_t ilen,
                                char *out, size_t cap)
{
    while (ilen && (inner[0] == ' ' || inner[0] == '\t' || inner[0] == '\r')) { inner++; ilen--; }
    while (ilen && (inner[ilen - 1] == ' ' || inner[ilen - 1] == '\t' || inner[ilen - 1] == '\r')) ilen--;
    if (!ilen) return 0;
    char tmp[512];
    if (ilen >= sizeof tmp) { iasm_err(c, pos, "memory operand too long"); return -1; }
    memcpy(tmp, inner, ilen); tmp[ilen] = 0;
    size_t tl = 0;
    while (tmp[tl] && tmp[tl] != ' ' && tmp[tl] != '\t' && tmp[tl] != '\r' &&
           tmp[tl] != '+' && tmp[tl] != '-' && tmp[tl] != '*') tl++;
    if (!tl) return 0;
    if (iasm_is_register(tmp, tl)) return 0;
    /* 非普通标识符（含 $ / . / 前导点）：按原样交汇编器解析为符号 */
    if (!(isalpha((unsigned char)tmp[0]) || tmp[0] == '_')) return 0;
    for (size_t k = 1; k < tl; k++)
        if (!(isalnum((unsigned char)tmp[k]) || tmp[k] == '_')) return 0;
    long long disp = 0;
    int have_disp = 0;
    const char *rest = tmp + tl;
    while (*rest == ' ' || *rest == '\t' || *rest == '\r') rest++;
    if (*rest) {
        int neg = 0;
        if (*rest == '+') rest++;
        else if (*rest == '-') { neg = 1; rest++; }
        else { iasm_err(c, pos, "unsupported memory operand '[%s]'", tmp); return -1; }
        while (*rest == ' ' || *rest == '\t' || *rest == '\r') rest++;
        errno = 0;
        char *endp = NULL;
        long long v = strtoll(rest, &endp, 0);
        if (endp == rest || errno == ERANGE) {
            iasm_err(c, pos, "invalid displacement in memory operand '[%s]'", tmp);
            return -1;
        }
        rest = endp;
        while (*rest == ' ' || *rest == '\t' || *rest == '\r') rest++;
        if (*rest) { iasm_err(c, pos, "unsupported memory operand '[%s]'", tmp); return -1; }
        disp = neg ? -v : v;
        have_disp = 1;
    }
    char name[256];
    if (tl >= sizeof name) { iasm_err(c, pos, "operand name too long"); return -1; }
    memcpy(name, tmp, tl); name[tl] = 0;
    struct cg_var *v = find_var(c->f, name);
    if (v) {
        long long total = (long long)v->offset + disp;
        if (total == 0) snprintf(out, cap, "[rbp]");
        else snprintf(out, cap, "[rbp%+lld]", total);
        return 1;
    }
    if (have_disp && disp != 0) {
        iasm_err(c, pos, "global data reference '[%s]' does not support a displacement", name);
        return -1;
    }
    const struct mc_global *g = iasm_find_global(c, name, pos);
    if (!g) return -1;
    const char *sym = (g->symname && g->symname[0]) ? g->symname : g->name;
    snprintf(out, cap, "[rip + %s]", sym);
    return 1;
}

static int iasm_is_branch(const char *s, size_t n)
{
    char low[16];
    if (!n || n >= sizeof low) return 0;
    for (size_t k = 0; k < n; k++) low[k] = (char)iasm_lower((unsigned char)s[k]);
    low[n] = 0;
    if (strcmp(low, "call") == 0) return 1;
    if (low[0] == 'j') return 1;
    if (strcmp(low, "loop") == 0 || strcmp(low, "loope") == 0 || strcmp(low, "loopne") == 0)
        return 1;
    return 0;
}

static void iasm_scan(struct iasm_ctx *c, int pass)
{
    const char *t = c->text;
    size_t n = c->len, i = 0;
    int stmt_start = 1, line_start = 1;
    while (i < n && !c->err) {
        char ch = t[i];
        if (ch == '/' && i + 1 < n && t[i + 1] == '*') {
            int nl = 0;
            i += 2;
            while (i + 1 < n && !(t[i] == '*' && t[i + 1] == '/')) {
                if (t[i] == '\n') nl = 1;
                i++;
            }
            if (i + 1 < n) i += 2; else i = n;
            if (nl) { line_start = 1; stmt_start = 1; }
            continue;
        }
        if (ch == '#') {
            while (i < n && t[i] != '\n') i++;
            continue;
        }
        if (ch == '/' && i + 1 < n && t[i + 1] == '/' && line_start) {
            while (i < n && t[i] != '\n') i++;
            continue;
        }
        if (ch == '"') {
            i++;
            while (i < n) {
                if (t[i] == '\\' && i + 1 < n) { i += 2; continue; }
                if (t[i] == '"') { i++; break; }
                i++;
            }
            stmt_start = 0; line_start = 0;
            continue;
        }
        if (ch == '\n') { i++; stmt_start = 1; line_start = 1; continue; }
        if (ch == ';') { i++; stmt_start = 1; line_start = 0; continue; }
        if (ch == '[') {
            size_t close = i + 1;
            while (close < n && t[close] != ']') close++;
            if (close < n) {
                if (pass == 2) {
                    char rep[600];
                    int r = iasm_rewrite_bracket(c, i, t + i + 1, close - (i + 1), rep, sizeof rep);
                    if (r < 0) return;
                    if (r == 1) iasm_add_edit(c, i, close + 1, rep);
                }
                i = close + 1;
                stmt_start = 0; line_start = 0;
                continue;
            }
            stmt_start = 0; line_start = 0; i++;
            continue;
        }
        if (stmt_start) {
            if (ch == ' ' || ch == '\t' || ch == '\r') { i++; continue; }
            if (iasm_name_start((unsigned char)ch)) {
                size_t j = i + 1;
                while (j < n && iasm_name_char((unsigned char)t[j])) j++;
                if (j < n && t[j] == ':') {
                    size_t k = j + 1;
                    while (k < n && (t[k] == ' ' || t[k] == '\t' || t[k] == '\r')) k++;
                    if (k == n || t[k] == '\n' || t[k] == ';' || t[k] == '#') {
                        char nm[256]; size_t nl = j - i;
                        if (nl >= sizeof nm) nl = sizeof nm - 1;
                        memcpy(nm, t + i, nl); nm[nl] = 0;
                        if (pass == 1) iasm_add_label(c, i, nm);
                        else {
                            struct iasm_label *lb = iasm_find_label(c, nm);
                            if (lb) iasm_add_edit(c, i, j, lb->uniq);
                        }
                        i = j + 1;
                        stmt_start = 0; line_start = 0;
                        continue;
                    }
                }
                if (pass == 2 && iasm_is_branch(t + i, j - i)) {
                    size_t q = j;
                    while (q < n && (t[q] == ' ' || t[q] == '\t' || t[q] == '\r')) q++;
                    if (q < n && iasm_name_start((unsigned char)t[q])) {
                        size_t e = q + 1;
                        while (e < n && iasm_name_char((unsigned char)t[e])) e++;
                        char op[256]; size_t ol = e - q;
                        if (ol >= sizeof op) ol = sizeof op - 1;
                        memcpy(op, t + q, ol); op[ol] = 0;
                        struct iasm_label *lb = iasm_find_label(c, op);
                        if (lb && !iasm_is_register(op, ol))
                            iasm_add_edit(c, q, e, lb->uniq);
                    }
                }
                stmt_start = 0; line_start = 0;
                i = j;
                continue;
            }
            stmt_start = 0; line_start = 0;
            continue;
        }
        i++;
    }
}

static void iasm_apply_edits(struct iasm_ctx *c, struct buf *out)
{
    /* 按起点排序 */
    for (int k = 1; k < c->nedits; k++) {
        struct iasm_edit e = c->edits[k];
        int j = k;
        while (j > 0 && c->edits[j - 1].start > e.start) {
            c->edits[j] = c->edits[j - 1];
            j--;
        }
        c->edits[j] = e;
    }
    size_t pos = 0;
    for (int k = 0; k < c->nedits; k++) {
        struct iasm_edit *e = &c->edits[k];
        if (e->start < pos || e->end > c->len) continue;
        braw_n(out, c->text + pos, e->start - pos);
        braw(out, e->rep ? e->rep : "");
        pos = e->end;
    }
    braw_n(out, c->text + pos, c->len - pos);
}

static void iasm_free(struct iasm_ctx *c)
{
    for (int k = 0; k < c->nlabels; k++) { free(c->labels[k].name); free(c->labels[k].uniq); }
    free(c->labels);
    for (int k = 0; k < c->nedits; k++) free(c->edits[k].rep);
    free(c->edits);
}

static void emit_inline_asm(struct buf *b, struct cg_func *f, const struct mc_inline_asm *ia)
{
    struct iasm_ctx c;
    memset(&c, 0, sizeof c);
    c.text = ia->text ? ia->text : "";
    c.len = strlen(c.text);
    c.f = f;
    c.fn = f->fn_member;
    c.file = f->fn_file;
    c.pkg = f->fn_pkg;
    c.ns = f->fn_ns;
    c.fn_name = (f->fn_member && f->fn_member->name) ? f->fn_member->name : "?";
    c.body_line = ia->body_line;
    c.id = ++g_iasm_seq;
    iasm_scan(&c, 1);
    if (!c.err) iasm_scan(&c, 2);
    if (c.err) {
        fprintf(stderr, "codegen error: %s\n", c.errbuf);
        g_cg_error = 1;
        iasm_free(&c);
        return;
    }
    braw(b, "# MORTISE_INLINE_ASM_BEGIN\n");
    if (c.len) {
        struct buf out = {0};
        iasm_apply_edits(&c, &out);
        if (out.s && out.len) {
            braw_n(b, out.s, out.len);
            if (out.len && out.s[out.len - 1] != '\n') braw(b, "\n");
        }
        free(out.s);
    }
    braw(b, "# MORTISE_INLINE_ASM_END\n");
    iasm_free(&c);
}

/* 函数体内（含嵌套块/循环/try/switch）是否存在内联汇编语句 */
static int iasm_list_has(const struct mc_node *n);
static int iasm_node_has(const struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_INLINE_ASM: return 1;
        case MCN_BLOCK: return iasm_list_has(((const struct mc_block *)n)->body);
        case MCN_IF: {
            const struct mc_if *x = (const struct mc_if *)n;
            return iasm_list_has(x->then_body) || iasm_list_has(x->else_body);
        }
        case MCN_FOR: {
            const struct mc_for *x = (const struct mc_for *)n;
            return iasm_node_has(x->init) || iasm_list_has(x->body);
        }
        case MCN_WHILE: return iasm_list_has(((const struct mc_while *)n)->body);
        case MCN_FOREACH: return iasm_list_has(((const struct mc_foreach *)n)->body);
        case MCN_SWITCH: {
            const struct mc_switch *x = (const struct mc_switch *)n;
            for (const struct mc_node *k = x->cases; k; k = k->next)
                if (iasm_node_has(k)) return 1;
            return 0;
        }
        case MCN_CASE: return iasm_list_has(((const struct mc_case *)n)->body);
        case MCN_TRY: {
            const struct mc_try *x = (const struct mc_try *)n;
            if (iasm_list_has(x->body)) return 1;
            for (const struct mc_node *k = x->catches; k; k = k->next)
                if (iasm_node_has(k)) return 1;
            return iasm_list_has(x->finally_body);
        }
        case MCN_CATCH: return iasm_list_has(((const struct mc_catch *)n)->body);
        default: return 0;
    }
}
static int iasm_list_has(const struct mc_node *n)
{
    for (; n; n = n->next)
        if (iasm_node_has(n)) return 1;
    return 0;
}

/* 复制类型（`copy class`，规范 10.4）的「按成员逐位拷贝」
 * 入口：rdi = 目标对象地址，rsi = 源对象地址；展开成若干 8/4/2/1 字节搬运 */
static void emit_byte_copy(struct buf *b, int size)
{
    /* 被拷尺寸恒为 **8 的倍数**：`fields_size` 已按 8 对齐
     * （`(off + 7) & ~7`），`alloc_size` = 16/24 + fields_size；库导入的类也来自
     * 同一个计算；故不需要 4/2/1 字节尾部（原尾部是死代码，已删） */
    int off = 0;
    for (; off + 8 <= size; off += 8) {
        bfmt(b, "    mov rax, [rsi%+d]\n", off);
        bfmt(b, "    mov [rdi%+d], rax\n", off);
    }
}

/* 数组/指针表达式的元素字节宽度（非数组/指针 → 0） */
static int agg_elem_size(const struct mc_type *t)
{
    if (!t) return 0;
    if (t->tkind == MT_ARRAY || t->tkind == MT_PTR) return t->elem ? type_size(t->elem) : 0;
    return 0;
}

/* 复制类型对象的分配大小（含虚表指针；复制类型没有拥有字段掩码字） */
static int copy_obj_size(const char *cls)
{
    struct cg_class *c = cls ? find_class(cls) : NULL;
    return c ? c->alloc_size : 8;
}

/* 把 eax/rax 存入变量（按变量大小选寄存器宽度） */
static void store_var(struct buf *b, struct cg_var *v)
{
    switch (v->size) {
        case 1: bfmt(b, "    mov [rbp%+d], al\n", v->offset); break;
        case 2: bfmt(b, "    mov [rbp%+d], ax\n", v->offset); break;
        case 4: bfmt(b, "    mov [rbp%+d], eax\n", v->offset); break;
        default: bfmt(b, "    mov [rbp%+d], rax\n", v->offset); break;
    }
}

/* 从变量载入 eax/rax；窄的有符号整数（s8/s16）符号扩展；`s8 x = -1; s32 y = x;`
 * 一律 movzx 时读成 255；无符号（u8/u16/char/bool）与其它宽度保持零扩展 */
static void load_var(struct buf *b, struct cg_var *v)
{
    int sgn = v->type && v->type->tkind == MT_PRIMARY && int_name_is_signed(v->type->name);
    switch (v->size) {
        case 1: bfmt(b, "    %s eax, byte ptr [rbp%+d]\n", sgn ? "movsx" : "movzx", v->offset); break;
        case 2: bfmt(b, "    %s eax, word ptr [rbp%+d]\n", sgn ? "movsx" : "movzx", v->offset); break;
        case 4: bfmt(b, "    mov eax, [rbp%+d]\n", v->offset); break;
        default: bfmt(b, "    mov rax, [rbp%+d]\n", v->offset); break;
    }
}

/* 浮点变量：xmm0 载入/存入 */
static void load_var_float(struct buf *b, struct cg_var *v)
{
    if (v->size == 4) bfmt(b, "    movss xmm0, [rbp%+d]\n", v->offset);
    else bfmt(b, "    movsd xmm0, [rbp%+d]\n", v->offset);
}
static void store_var_float(struct buf *b, struct cg_var *v)
{
    if (v->size == 4) bfmt(b, "    movss [rbp%+d], xmm0\n", v->offset);
    else bfmt(b, "    movsd [rbp%+d], xmm0\n", v->offset);
}

/* 分配匿名栈槽（new 对象），返回 rbp 偏移 */
static int alloc_anon(struct cg_func *f, int size)
{
    int slot = (size + 7) & ~7;
    f->frame += slot;
    return -f->frame;
}

/* 对象字段区清零：`__alloc` 复用的块残留上一任对象的字段值，8 字节指针槽会让
 * 「槽为 0 才分配」的复制类型路径跳过分配，字段指向已释放的块 */
static void emit_zero_payload(struct buf *b, int size)
{
    if (size <= 0) return;
    int end = 16 + size;                    /* 跳过虚表指针与动态 drop 指针 */
    int off = 16;
    for (; off + 8 <= end; off += 8) bfmt(b, "    mov qword ptr [rax%+d], 0\n", off);
    if (end - off >= 4) { bfmt(b, "    mov dword ptr [rax%+d], 0\n", off); off += 4; }
    if (end - off >= 2) { bfmt(b, "    mov word ptr [rax%+d], 0\n", off); off += 2; }
    if (end - off >= 1) bfmt(b, "    mov byte ptr [rax%+d], 0\n", off);
}

static void emit_free_array(struct buf *b, const char *reg);
static void emit_release_elem_loop(struct buf *b, int id, int voff, const struct mc_type *elem, int cnt);
static void emit_destroy_var(struct buf *b, struct cg_func *f, struct cg_var *v);

/* drop 胶水：析构类对象前，释放其「拥有」的字段（每对象掩码 mask_offset 的位 i 表示字段 i 拥有）
 * 进入时 rax=对象指针；voff 为该对象变量的栈槽偏移（重取对象指针用）
 * 拥有字段类型：数组（__free）或非复制类（按其析构/自由对象释放；带析构则先 call ~dtor） */
/* 只认 `new C(...)`（保守：构造调用形式可能依赖被调方上下文，不判为「新块」） */
static int expr_is_new_copy(const struct mc_node *e)
{
    if (!e || e->kind != MCN_NEW) return 0;
    const struct mc_type *t = (const struct mc_type *)((struct mc_new *)e)->type;
    if (!t || t->tkind != MT_PRIMARY) return 0;
    const char *k = class_type_name(t);
    return k && class_is_copy(k);
}

/* body 里是否有同名局部变量、且其初始化建立**自有 heap copy 块**（`new P(...)`）
 * `return p;` 把该块所有权交回调用方（返回路径会 null 掉 p 的槽位），故可当“新块”处理
 * `return this.field;` 这类借用来源不算（调用方会释放调用方的块） */
static int body_has_fresh_copy_local(const struct mc_node *body, const char *name)
{
    if (!name) return 0;
    for (const struct mc_node *n = body; n; n = n->next) {
        switch (n->kind) {
            case MCN_VAR_DECL: {
                const struct mc_vardecl *v = (const struct mc_vardecl *)n;
                if (v->name && strcmp(v->name, name) == 0)
                    return expr_is_new_copy(v->init);
                break;
            }
            case MCN_BLOCK: if (body_has_fresh_copy_local(((const struct mc_block *)n)->body, name)) return 1; break;
            case MCN_IF: {
                const struct mc_if *i = (const struct mc_if *)n;
                if (body_has_fresh_copy_local(i->then_body, name)) return 1;
                if (body_has_fresh_copy_local(i->else_body, name)) return 1;
                break;
            }
            case MCN_WHILE: if (body_has_fresh_copy_local(((const struct mc_while *)n)->body, name)) return 1; break;
            case MCN_FOR: {
                const struct mc_for *f = (const struct mc_for *)n;
                if (body_has_fresh_copy_local(f->body, name)) return 1;
                break;
            }
            default: break;
        }
    }
    return 0;
}

static int body_all_returns_new_copy(const struct mc_node *body, int *found)
{
    for (const struct mc_node *n = body; n; n = n->next) {
        switch (n->kind) {
            case MCN_RETURN: {
                const struct mc_return *r = (const struct mc_return *)n;
                *found = 1;
                if (expr_is_new_copy(r->value)) break;
                if (r->value && r->value->kind == MCN_IDENT &&
                    body_has_fresh_copy_local(body, ((const struct mc_ident *)r->value)->name))
                    break;
                return 0;
            }
            case MCN_BLOCK: if (!body_all_returns_new_copy(((const struct mc_block *)n)->body, found)) return 0; break;
            case MCN_IF: {
                const struct mc_if *i = (const struct mc_if *)n;
                if (!body_all_returns_new_copy(i->then_body, found)) return 0;
                if (!body_all_returns_new_copy(i->else_body, found)) return 0;
                break;
            }
            default: break;
        }
    }
    return 1;
}

/* 被调函数的所有 return 是否都返回**刚分配的复制类型对象**（`new C(...)`）：是则调用方接管该块 */
static int call_returns_fresh_copy(const struct mc_call *c)
{
    if (!c->resolved_decl || c->resolved_decl->kind != MCN_METHOD) return 0;
    const struct mc_member *mm = (const struct mc_member *)c->resolved_decl;
    if (!mm->body) return 0;
    const struct mc_type *rt = mm->type;
    if (!rt || rt->tkind != MT_PRIMARY) return 0;
    const char *k = class_type_name(rt);
    if (!k || !class_is_copy(k)) return 0;
    int found = 0;
    return body_all_returns_new_copy(mm->body, &found) && found;
}

static void gen_float_expr(struct buf *b, struct cg_func *f, const struct mc_node *n, int w);
static void gen_int_expr(struct buf *b, struct cg_func *f, const struct mc_node *n, int w);
static int float_type_width(const struct mc_type *t);
static int expr_int_width(struct cg_func *f, const struct mc_node *n);
static void emit_move_out_expr(struct buf *b, struct cg_func *f, const struct mc_node *e);
static int arg_is_move_out(struct cg_func *f, const struct mc_node *a, const struct mc_type *pt);

/* 被调函数的形参链（与 callee_param_type 同规则：解析出的声明 → 顶层同名 → 接收者类的方法）
 * 变参判定与形参类型都走这里，避免两套查找逻辑不一致 */
static const struct mc_node *callee_params(struct cg_func *f, const struct mc_call *c);
static int callee_varargs_index(struct cg_func *f, const struct mc_call *c)
{
    const struct mc_node *params = callee_params(f, c);
    if (!params) return -1;
    int i = 0;
    for (const struct mc_node *p = params; p; p = p->next, i++)
        if (((const struct mc_param *)p)->varargs) return i;
    return -1;
}

/* 把元素类型包成数组类型（仅供 `type_element_needs_release` 之类的判定用） */
static struct mc_type *arr_of(const struct mc_type *elem)
{
    struct mc_type *t = (struct mc_type *)calloc(1, sizeof *t);
    t->base.kind = MCN_TYPE;
    t->tkind = MT_ARRAY;
    t->elem = (struct mc_type *)elem;
    return t;
}

/* 主类型（按名字）——供 field_type_of 用 */
static struct mc_type *mk_primary_of(const char *name)
{
    struct mc_type *t = (struct mc_type *)calloc(1, sizeof *t);
    t->base.kind = MCN_TYPE;
    t->tkind = MT_PRIMARY;
    t->name = (char *)(name ? name : "s32");
    return t;
}

/* 裸字段名（规范 7.11：`text` 即 `this.text`）→ 字段定义（用当前方法的 `this` 类型查） */
static const struct cg_field *bare_field_of(struct cg_func *f, const struct mc_ident *x)
{
    if (!x || !x->bare_field) return NULL;
    struct cg_var *tv = find_var(f, "this");
    if (!tv || !tv->type_name) return NULL;
    struct cg_class *cls = find_class(tv->type_name);
    return cls ? find_field(cls, x->name) : NULL;
}

/* 由字段定义合成一个类型（供 expr_type / 宽度判定用） */
static struct mc_type *field_type_of(const struct cg_field *fd)
{
    if (!fd) return NULL;
    if (fd->is_array) return (struct mc_type *)(fd->arr_type ? fd->arr_type : arr_of(NULL));
    return mk_primary_of(fd->type_name);
}

/* 变参转发：尾部恰有 1 个实参、且它的静态类型就是 `T[]`（与变参元素类型一致）
 *
 *     void logAll(s32... xs) { }
 *     s32  sum(s32... xs) { return forward(xs); }   // 把收到的 xs 再传出去
 *
 * 此时**不做二次打包**（会把数组指针当成一个元素存进去 → 读到垃圾），而是直接把这个数组
 * 当作已打包结果传给被调方；所有权仍在调用方（借用视图），调用后**不释放** */
static int varargs_forwarding_arg(struct cg_func *f, struct mc_node **args, int nargs, int first,
                                  const struct mc_type *elem)
{
    if (!elem || nargs - first != 1) return 0;
    const struct mc_type *at = expr_type(f, args[first]);
    if (!at || at->tkind != MT_ARRAY || !at->elem) return 0;
    return type_size(at->elem) == type_size(elem) && at->elem->tkind == elem->tkind &&
           ((at->elem->tkind != MT_PRIMARY) ||
            (at->elem->name && elem->name && strcmp(at->elem->name, elem->name) == 0));
}

/* 变参打包（规范 6.4）：把 args[first..nargs-1] 求值进一个**运行时堆数组**，
 * 返回 [base_slot, blk_slot]（base = 数组指针、blk = 块首）；拥有类元素按值移交（源被置 0），
 * 数组作为借用视图传给被调方，由调用方在调用返回后释放（见 emit_varargs_free） */
static void emit_varargs_pack(struct buf *b, struct cg_func *f, struct mc_node **args, int nargs, int first,
                              const struct mc_type *elem, int *base_slot, int *blk_slot,
                              int *pack_frame)
{
    int esz = type_size(elem);
    int n = nargs - first;
    int bs = alloc_anon(f, 8), ks = alloc_anon(f, 8);
    bfmt(b, "    mov edi, %d\n", 8 + esz * n);
    braw(b, "    call __alloc\n");
    bfmt(b, "    mov [rbp%+d], rax\n", ks);
    bfmt(b, "    mov qword ptr [rax], %d\n", n);          /* 块首存元素个数（与 new T[n] 一致） */
    braw(b, "    add rax, 8\n");
    bfmt(b, "    mov [rbp%+d], rax\n", bs);
    /* 元素是拥有/复制类时先把全部元素槽清零：打包只完成一部分就抛出时，
     * 清理循环不把复用块里的残留值当对象指针（残留值 = 上一任块的元素个数 → SIGSEGV） */
    if (type_element_needs_release(arr_of(elem))) {
        int z = g_seq++;
        braw(b, "    mov rdi, rax\n");
        bfmt(b, "    mov ecx, %d\n", n);
        /* 零个尾部实参（`f(base)`）时 n==0：没有这道守卫，`sub rcx,1` 会从 0 下溢成
         * 2^64-1 → 清零循环一路写到段错误 */
        braw(b, "    test rcx, rcx\n");
        bfmt(b, "    jz .Lzd%d\n", z);
        bfmt(b, ".Lz%d:\n", z);
        braw(b, "    mov qword ptr [rdi], 0\n");
        braw(b, "    add rdi, 8\n");
        braw(b, "    sub rcx, 1\n");
        bfmt(b, "    jnz .Lz%d\n", z);
        bfmt(b, ".Lzd%d:\n", z);
        bfmt(b, "    mov rax, [rbp%+d]\n", bs);   /* 恢复 rax = 元素基址 */
    }
    /* 打包块的专用清理帧：打包中后续实参抛出时，由 handler 释放已打包元素与块
     * 正常路径在调用返回后（emit_varargs_free 之后）弹出 */
    int vapf = g_seq++;
    f->frame_pushes++;
    braw(b, "    sub rsp, 32\n");
    bfmt(b, "    mov rax, %s\n", frame_slot_ref(0));
    braw(b, "    mov [rsp], rax\n");
    braw(b, "    mov [rsp+8], rbp\n");
    bfmt(b, "    lea rax, [rip + __vapf_%d]\n", vapf);
    braw(b, "    mov [rsp+16], rax\n");
    braw(b, "    mov rax, rsp\n");
    bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
    {
        struct cg_var tmp = {0};
        tmp.offset = bs;
        tmp.type = arr_of(elem);
        tmp.is_arr_owned = 1;
        bfmt(&f->land, "__vapf_%d:\n", vapf);
        braw(&f->land, "    mov rbp, [rdi+8]\n");
        emit_destroy_var(&f->land, f, &tmp);
        braw(&f->land, "    jmp __throw_clean\n");
    }
    if (pack_frame) *pack_frame = vapf;
    for (int k = first; k < nargs; k++) {
        if (type_is_float(elem)) {
            gen_float_expr(b, f, args[k], float_type_width(elem));
            bfmt(b, "    mov rcx, [rbp%+d]\n", bs);
            if (esz == 4) bfmt(b, "    movss [rcx%+d], xmm0\n", (k - first) * esz);
            else bfmt(b, "    movsd [rcx%+d], xmm0\n", (k - first) * esz);
        } else if (elem->tkind == MT_PRIMARY && elem->name && class_is_copy(elem->name)) {
            /* 复制类元素：数组元素槽按值语义持有**自己的块**（赋值路径同规则）；直接存调用方
             * 对象指针会让变参清理把调用方的块当临时块释放 */
            int csz = copy_obj_size(elem->name);
            int tsrc = alloc_anon(f, 8), tdst = alloc_anon(f, 8);
            gen_expr(b, f, args[k]);                 /* rax = 源对象 */
            bfmt(b, "    mov [rbp%+d], rax\n", tsrc);
            bfmt(b, "    mov edi, %d\n", csz);
            braw(b, "    call __alloc\n");
            bfmt(b, "    mov [rbp%+d], rax\n", tdst);
            bfmt(b, "    lea rcx, [%s]\n", vt_sym(elem->name));
            braw(b, "    mov [rax], rcx\n");
            {
                const char *ds = drop_sym(elem->name);
                if (ds) { bfmt(b, "    lea rcx, [%s]\n", ds); braw(b, "    mov [rax+8], rcx\n"); }
                else braw(b, "    mov qword ptr [rax+8], 0\n");
            }
            bfmt(b, "    mov rdi, [rbp%+d]\n", tdst);
            bfmt(b, "    mov rsi, [rbp%+d]\n", tsrc);
            emit_byte_copy(b, csz);
            /* RHS 是临时量（`new P(...)` / 返回新 copy 的调用）：拷贝后释放临时块 */
            if (args[k]->kind == MCN_NEW ||
                (args[k]->kind == MCN_CALL &&
                 (call_is_construction(f, (struct mc_call *)args[k]) ||
                  call_returns_fresh_copy((struct mc_call *)args[k])))) {
                bfmt(b, "    mov rdi, [rbp%+d]\n", tsrc);
                braw(b, "    call __free\n");
            }
            bfmt(b, "    mov rax, [rbp%+d]\n", tdst);
            bfmt(b, "    mov rcx, [rbp%+d]\n", bs);
            bfmt(b, "    mov [rcx%+d], rax\n", (k - first) * esz);
        } else {
            /* 拥有类元素：**place / 标识符**实参当场移出所有权（源被置 0）；`new`/调用结果按值求值 */
            int owned_elem = type_has_dtor(elem) || type_is_owned_cls(elem);
            if (owned_elem && (arg_is_move_out(f, args[k], elem) || args[k]->kind == MCN_IDENT))
                emit_move_out_expr(b, f, args[k]);
            else gen_int_expr(b, f, args[k], expr_int_width(f, args[k]));
            bfmt(b, "    mov rcx, [rbp%+d]\n", bs);
            bfmt(b, "    mov [rcx%+d], rax\n", (k - first) * esz);
        }
    }
    *base_slot = bs;
    *blk_slot = ks;
}

/* 释放变参打包出来的数组（元素先释放，再释放整块）；调用期间的结果（rax/xmm0）先保住 */
static void emit_varargs_free(struct buf *b, struct cg_func *f, int base_slot, const struct mc_type *elem)
{
    int ro = alloc_anon(f, 8);
    bfmt(b, "    mov [rbp%+d], rax\n", ro);
    braw(b, "    sub rsp, 16\n    movsd [rsp], xmm0\n");
    if (type_element_needs_release(arr_of(elem)))
        emit_release_elem_loop(b, g_seq++, base_slot, elem, -1);
    bfmt(b, "    mov rdi, [rbp%+d]\n", base_slot);
    emit_free_array(b, "rdi");
    braw(b, "    movsd xmm0, [rsp]\n    add rsp, 16\n");
    bfmt(b, "    mov rax, [rbp%+d]\n", ro);
}

/* 实参是否为**刚分配的复制类型临时量**（`new C(...)` / 构造调用 `C(...)`）：
 * 复制类型按值传参后没人释放 → 调用方在调用返回后负责 `__free`（具名变量不算，变量自己持有块） */
static int arg_is_fresh_copy(struct cg_func *f, const struct mc_node *a)
{
    if (!a) return 0;
    const struct mc_type *t = NULL;
    if (a->kind == MCN_NEW) t = (const struct mc_type *)((struct mc_new *)a)->type;
    else if (a->kind == MCN_CALL && call_is_construction(f, (struct mc_call *)a))
        t = callee_ret_type(f, (struct mc_call *)a);
    else if (a->kind == MCN_CALL && call_returns_fresh_copy((struct mc_call *)a))
        t = callee_ret_type(f, (struct mc_call *)a);
    if (!t || t->tkind != MT_PRIMARY) return 0;
    const char *k = class_type_name(t);
    return k && class_is_copy(k);
}

/* 左右是**同一个字段**（`h.xs = h.xs` / `this.xs = this.xs`，sema 允许）：值没变，
 * 既不释放旧值（会把即将写回的值释放掉 → use-after-free），也不改掩码位 */
static int same_member_place(const struct mc_node *l, const struct mc_node *r)
{
    if (!l || !r || l->kind != MCN_MEMBER || r->kind != MCN_MEMBER) return 0;
    const struct mc_memberx *ml = (const struct mc_memberx *)l, *mr = (const struct mc_memberx *)r;
    if (!ml->name || !mr->name || strcmp(ml->name, mr->name) != 0) return 0;
    if (!ml->obj || !mr->obj) return 0;
    if (ml->obj->kind == MCN_THIS && mr->obj->kind == MCN_THIS) return 1;
    if (ml->obj->kind == MCN_IDENT && mr->obj->kind == MCN_IDENT)
        return strcmp(((const struct mc_ident *)ml->obj)->name, ((const struct mc_ident *)mr->obj)->name) == 0;
    return 0;
}

/* 发射一个类的**动态 drop** 函数 `<类>$drop`（rdi = 对象）：按自己的布局释放拥有字段
 * 字段是拥有类/复制类时**动态**取子对象的 drop（`[子对象+8]`）→ 静态类型是基类/接口也没问题
 * 运行期递归（无编译期深度上限）
 * 帧：[rbp-8]、[rbp-16] 为保存的 rbx；[rbp-24]=对象、[rbp-32]=字段值（调用破坏寄存器，逐次重取） */
/* 释放对象**已构造**的拥有字段（掩码/非空过滤；不调用本类用户析构）
 * 约定：对象指针在 [rbp-24]、临时槽 [rbp-32]；drop 与「构造器抛出」部分清理共用 */
static void emit_field_release_loop(struct buf *b, struct cg_class *c)
{
    for (struct cg_field *f = c->fields; f; f = f->next) {
        int copyf = f->type_name && class_is_copy(f->type_name);
        int owned = 0;
        if (f->is_array) owned = 1;
        else if (copyf) owned = 1;
        else if (f->type_name && find_class(f->type_name) && !class_is_enum(f->type_name)) owned = 1;
        if (!owned) continue;
        int sk = g_seq++;
        if (c->has_mask && !copyf) {
            braw(b, "    mov rax, [rbp-24]\n");
            bfmt(b, "    mov rdx, [rax%+d]\n", c->mask_offset);
            bfmt(b, "    mov ecx, %d\n", 1 << f->idx);
            braw(b, "    test rdx, rcx\n");
            bfmt(b, "    jz .Ldp%d\n", sk);
        }
        braw(b, "    mov rax, [rbp-24]\n");
        bfmt(b, "    mov rdi, [rax%+d]\n", f->offset);
        braw(b, "    test rdi, rdi\n");
        bfmt(b, "    jz .Ldp%d\n", sk);
        if (f->is_array) {
            braw(b, "    mov [rbp-32], rdi\n");
            if (f->arr_type && type_element_needs_release(f->arr_type))
                emit_release_elem_loop(b, g_seq++, -32, f->arr_type->elem, -1);
            braw(b, "    mov rdi, [rbp-32]\n");
            emit_free_array(b, "rdi");
        } else {
            braw(b, "    mov [rbp-32], rdi\n");
            braw(b, "    mov rax, [rdi+8]\n");        /* 子对象的动态 drop（固定偏移 8） */
            braw(b, "    test rax, rax\n");
            bfmt(b, "    jz .Ldpn%d\n", sk);
            braw(b, "    call rax\n");
            bfmt(b, ".Ldpn%d:\n", sk);
            braw(b, "    mov rdi, [rbp-32]\n");
            braw(b, "    call __free\n");
        }
        bfmt(b, ".Ldp%d:\n", sk);
    }
}

static void emit_class_drop(struct buf *b, struct cg_class *c)
{
    if (!c || c->is_interface) return;
    const char *ds = drop_sym(cg_key(c));
    if (!ds) return;
    /* 文件局部的类：符号不导出（内建汇编器/ELF 写入器对未标 .global 的已定义符号
     * 不进符号表，故分 .o 编译时不会跨单元撞符号 —— 见 elf.c 的符号表注释） */
    if (!c->filelocal) bfmt(b, ".global %s\n", ds);
    bfmt(b, "%s:\n", ds);
    braw(b, "    push rbp\n    mov rbp, rsp\n    push rbx\n    push rbx\n    sub rsp, 16\n");
    braw(b, "    mov [rbp-24], rdi\n");
    /* 用户析构：本类 → 逐级父类（父类析构不被子类的析构自动带跑，显式链接）
     * 任何「动态 drop」都自带整条析构链，父类/数组元素无需知道子类的 dtor */
    {
        struct cg_class *k = c;
        while (k) {
            struct mc_class *kac = find_mc_class(cg_key(k));
            if (kac && class_has_dtor(cg_key(k))) {
                braw(b, "    mov rdi, [rbp-24]\n");
                bfmt(b, "    call %s_dtor\n", csym(cg_key(k)));
            }
            k = kac ? find_class(mc_parent_key(kac)) : NULL;
        }
    }
    for (struct cg_field *f = c->fields; f; f = f->next) {
        int copyf = f->type_name && class_is_copy(f->type_name);
        int owned = 0;
        if (f->is_array) owned = 1;
        else if (copyf) owned = 1;
        else if (f->type_name && find_class(f->type_name) && !class_is_enum(f->type_name)) owned = 1;
        if (!owned) continue;
        int sk = g_seq++;
        if (c->has_mask && !copyf) {
            braw(b, "    mov rax, [rbp-24]\n");
            bfmt(b, "    mov rdx, [rax%+d]\n", c->mask_offset);
            bfmt(b, "    mov ecx, %d\n", 1 << f->idx);
            braw(b, "    test rdx, rcx\n");
            bfmt(b, "    jz .Ldp%d\n", sk);
        }
        braw(b, "    mov rax, [rbp-24]\n");
        bfmt(b, "    mov rdi, [rax%+d]\n", f->offset);
        braw(b, "    test rdi, rdi\n");
        bfmt(b, "    jz .Ldp%d\n", sk);
        if (f->is_array) {
            braw(b, "    mov [rbp-32], rdi\n");
            if (f->arr_type && type_element_needs_release(f->arr_type))
                emit_release_elem_loop(b, g_seq++, -32, f->arr_type->elem, -1);
            braw(b, "    mov rdi, [rbp-32]\n");
            emit_free_array(b, "rdi");
        } else {
            braw(b, "    mov [rbp-32], rdi\n");
            braw(b, "    mov rax, [rdi+8]\n");        /* 子对象的动态 drop（固定偏移 8） */
            braw(b, "    test rax, rax\n");
            bfmt(b, "    jz .Ldpn%d\n", sk);
            braw(b, "    call rax\n");
            bfmt(b, ".Ldpn%d:\n", sk);
            braw(b, "    mov rdi, [rbp-32]\n");
            braw(b, "    call __free\n");
        }
        bfmt(b, ".Ldp%d:\n", sk);
    }
    braw(b, "    lea rsp, [rbp-16]\n    pop rbx\n    pop rbx\n    pop rbp\n    ret\n");
}

/* 构造器抛出时的部分清理：只释放已构造的拥有字段，不调用本类用户析构；调用方随后 __free 对象块 */
static void emit_class_partial(struct buf *b, struct cg_class *c)
{
    if (!c->partial_label) return;
    bfmt(b, "%s:\n", c->partial_label);
    braw(b, "    push rbp\n    mov rbp, rsp\n    push rbx\n    push rbx\n    sub rsp, 16\n");
    braw(b, "    mov [rbp-24], rdi\n");
    emit_field_release_loop(b, c);
    braw(b, "    lea rsp, [rbp-16]\n    pop rbx\n    pop rbx\n    pop rbp\n    ret\n");
}

static const char *ensure_partial(struct cg_class *c)
{
    if (!c->partial_label) {
        char lb[48];
        snprintf(lb, sizeof lb, "__pd_%d", g_seq++);
        c->partial_label = strdup(lb);
    }
    return c->partial_label;
}

static void emit_release_field_value(struct buf *b, struct cg_func *f, struct cg_class *c, struct cg_field *fd, int objoff)
{
    int skip = g_seq++;
    int copyf = fd->type_name && class_is_copy(fd->type_name);
    if (c->has_mask && !copyf) {
        bfmt(b, "    mov rax, [rbp%+d]\n", objoff);
        bfmt(b, "    mov rdx, [rax%+d]\n", c->mask_offset);
        bfmt(b, "    mov ecx, %d\n", 1 << fd->idx);
        braw(b, "    test rdx, rcx\n");
        bfmt(b, "    jz .Lr%d\n", skip);
    }
    bfmt(b, "    mov rax, [rbp%+d]\n", objoff);
    bfmt(b, "    mov rdi, [rax%+d]\n", fd->offset);
    braw(b, "    test rdi, rdi\n");
    bfmt(b, "    jz .Lr%d\n", skip);
    if (fd->is_array) {
        if (fd->arr_type && type_element_needs_release(fd->arr_type)) {
            struct cg_var *tv = add_var(f, "__arrfld", 8, NULL, NULL);
            bfmt(b, "    mov [rbp%+d], rdi\n", tv->offset);
            emit_release_elem_loop(b, g_seq++, tv->offset, fd->arr_type->elem, -1);
            bfmt(b, "    mov rax, [rbp%+d]\n", objoff);
            bfmt(b, "    mov rdi, [rax%+d]\n", fd->offset);
        }
        emit_free_array(b, "rdi");
    } else {
        /* 动态 drop（子对象 [8]）：已含子类自己的 ~dtor 与字段释放 → 静态类型是基类/接口也正确 */
        {
            int nd = g_seq++;
            bfmt(b, "    mov rax, [rbp%+d]\n", objoff);
            bfmt(b, "    mov rax, [rax%+d]\n", fd->offset);
            braw(b, "    test rax, rax\n");
            bfmt(b, "    jz .Lrd%d\n", nd);
            braw(b, "    mov rdi, rax\n");
            braw(b, "    mov rax, [rdi+8]\n");
            braw(b, "    test rax, rax\n");
            bfmt(b, "    jz .Lrd%d\n", nd);
            braw(b, "    call rax\n");
            bfmt(b, ".Lrd%d:\n", nd);
        }
        bfmt(b, "    mov rax, [rbp%+d]\n", objoff);
        bfmt(b, "    mov rdi, [rax%+d]\n", fd->offset);
        braw(b, "    call __free\n");
    }
    if (c->has_mask) {
        bfmt(b, "    mov rax, [rbp%+d]\n", objoff);
        bfmt(b, "    and qword ptr [rax%+d], %d\n", c->mask_offset, ~(1 << fd->idx));
    }
    bfmt(b, ".Lr%d:\n", skip);
}

/* 逐个释放「拥有类元素」数组的元素槽（槽为指向堆对象的 8B 指针）：
 * 带析构类先 `call ~dtor` 再 __free 对象块，无析构类只 __free；未赋值/已释放的空槽跳过
 * 下标记在 rbx（被调用方保护），每轮从变量栈槽重取基址——~dtor/__free 是函数调用，会破坏 rax/rcx/rdx
 * cnt >= 0：定长栈数组，元素数编译期已知；cnt < 0：运行时堆数组，元素数存于 [array_ptr-8]
 * 进入与退出时 rax 均可能被破坏，调用方需要时自行重取 */
static void emit_release_elem_loop(struct buf *b, int id, int voff, const struct mc_type *elem, int cnt)
{
    /* 带析构类走动态 drop（含 ~dtor）；无析构的**拥有类**同样有 <类>$drop（释放其拥有字段），
     * 调用它再 __free；String 这类「无显式析构、但有拥有字段」的元素会漏掉内部缓冲
     * （拥有类数组字面量 --check-leaks 泄漏）；copy class 保持只 __free */
    int hasd = type_has_dtor(elem) || type_is_owned_cls(elem);
    braw(b, "    xor rbx, rbx\n");                    /* rbx = 下标 i */
    bfmt(b, ".LE%d:\n", id);
    bfmt(b, "    mov rax, [rbp%+d]\n", voff);         /* 数组基址 */
    if (cnt >= 0) bfmt(b, "    mov ecx, %d\n", cnt); /* 定长：元素数编译期已知 */
    else braw(b, "    mov rcx, [rax-8]\n");          /* 运行时：块首存元素个数 */
    braw(b, "    cmp rbx, rcx\n");
    bfmt(b, "    jge .LD%d\n", id);
    braw(b, "    mov rcx, rbx\n");
    braw(b, "    imul rcx, rcx, 8\n");               /* i*8 */
    braw(b, "    add rax, rcx\n");                   /* &slot[i] */
    braw(b, "    mov rdi, [rax]\n");                 /* 元素指针 */
    braw(b, "    test rdi, rdi\n");
    bfmt(b, "    jz .LX%d\n", id);
    if (hasd) {
        /* 保存/恢复下标：元素的 drop（含其 dtor）内部可能再跑同类元素释放循环（嵌套），或用 __throw
         * 回绕（__throw 也用 rbx），而 r0–r7 里只有 rbx 被调用方保护 → 跨调用显式保护
         * 用 16 字节栈槽保持调用前的 16 字节对齐；异常回绕会由 try 落地 handler 从 try 帧恢复 rsp */
        braw(b, "    sub rsp, 16\n");
        braw(b, "    mov [rsp], rbx\n");
        braw(b, "    mov rax, [rdi+8]\n");            /* 元素的动态 drop（已含其 ~dtor） */
        braw(b, "    test rax, rax\n");
        bfmt(b, "    jz .LXd%d\n", id);
        braw(b, "    call rax\n");
        bfmt(b, ".LXd%d:\n", id);
        braw(b, "    mov rbx, [rsp]\n");
        braw(b, "    add rsp, 16\n");
        bfmt(b, "    mov rax, [rbp%+d]\n", voff);     /* 重取基址 */
        braw(b, "    mov rcx, rbx\n");
        braw(b, "    imul rcx, rcx, 8\n");
        braw(b, "    add rax, rcx\n");
        braw(b, "    mov rdi, [rax]\n");              /* 重取元素指针 */
    }
    braw(b, "    call __free\n");
    bfmt(b, ".LX%d:\n", id);
    braw(b, "    add rbx, 1\n");
    bfmt(b, "    jmp .LE%d\n", id);
    bfmt(b, ".LD%d:\n", id);
}

/* 发射析构/释放代码（无条件，不改动编译期 alive 标记）
 * 供异常回绕 handler 使用：运行时会话作用域在抛出点可能仍是打开的（slot 值在运行时判定）
 * move 语义：某变量被赋值/传参/返回后，其槽位被置 0（所有权已转移），
 * 此处读取槽位并跳过已转移的（避免重复析构/释放/双重 free） */
/* 释放运行时数组块：数组基址 = 块首+16（块首+8 存元素个数），而 __free 期望块首+8 */
static void emit_free_array(struct buf *b, const char *reg)
{
    bfmt(b, "    lea %s, [%s-8]\n", reg, reg);
    braw(b, "    call __free\n");
}

/* 释放「调用返回的堆数组临时实参」（借用视图入参，调用后没人用）：
 * 先释放拥有类元素（若有），再 __free 整块；空指针（null 或堆数组 API 的失败分支）跳过
 * 调用方需自行保存/恢复返回值（rax/xmm0）；修 `eq(lineAt(...), "a")` 这类
 * 临时数组实参泄漏（`--check-leaks` 体检最后一个 stdlib 夹具模式） */
static void emit_free_temp_array(struct buf *b, int slot, const struct mc_type *array_type)
{
    int id = g_seq++;
    bfmt(b, "    mov rax, [rbp%+d]\n", slot);
    braw(b, "    test rax, rax\n");
    bfmt(b, "    jz .Lta%d\n", id);
    if (array_type && type_element_needs_release(array_type))
        emit_release_elem_loop(b, id, slot, array_type->elem, -1);
    bfmt(b, "    mov rdi, [rbp%+d]\n", slot);
    emit_free_array(b, "rdi");
    bfmt(b, ".Lta%d:\n", id);
}

/* 拥有类元素数组字面量的**部分构造清理 handler**：元素逐个构造期间抛出时，
 * 由 __throw 跳到本帧：释放已构造的 [0, made) 个元素（动态 drop + __free，空槽跳过），
 * 再 __free 数组块并继续外抛；base/made 是调用方分配的两个匿名栈槽偏移
 * 进入时 rdi = 清理帧，[rdi+8] = 保存的 rbp（与 __ctorf_ 部分清理帧同一布局） */
static void emit_lit_partial_handler(struct buf *b, int id, int base, int made, const struct mc_type *elem)
{
    int hasd = type_has_dtor(elem) || type_is_owned_cls(elem);   /* 同上：无析构拥有类也要跑 $drop */
    bfmt(b, "__litf_%d:\n", id);
    braw(b, "    mov rbp, [rdi+8]\n");
    braw(b, "    xor rbx, rbx\n");                     /* rbx = 下标（被调用方保护） */
    bfmt(b, ".Llr%d:\n", id);
    bfmt(b, "    mov rcx, [rbp%+d]\n", made);
    braw(b, "    cmp rbx, rcx\n");
    bfmt(b, "    jge .Lld%d\n", id);
    bfmt(b, "    mov rax, [rbp%+d]\n", base);
    braw(b, "    mov rdi, [rax+rbx*8]\n");              /* 元素指针槽 */
    braw(b, "    test rdi, rdi\n");
    bfmt(b, "    jz .Lln%d\n", id);
    if (hasd) {
        /* 元素的动态 drop（含其 ~dtor）内部可能再次抛出/嵌套释放循环 → 跨调用保护下标 */
        braw(b, "    sub rsp, 16\n");
        braw(b, "    mov [rsp], rbx\n");
        braw(b, "    mov rax, [rdi+8]\n");
        braw(b, "    test rax, rax\n");
        bfmt(b, "    jz .Lls%d\n", id);
        braw(b, "    call rax\n");
        bfmt(b, ".Lls%d:\n", id);
        braw(b, "    mov rbx, [rsp]\n");
        braw(b, "    add rsp, 16\n");
        bfmt(b, "    mov rax, [rbp%+d]\n", base);
        braw(b, "    mov rdi, [rax+rbx*8]\n");
    }
    braw(b, "    call __free\n");
    bfmt(b, ".Lln%d:\n", id);
    braw(b, "    add rbx, 1\n");
    bfmt(b, "    jmp .Llr%d\n", id);
    bfmt(b, ".Lld%d:\n", id);
    bfmt(b, "    mov rdi, [rbp%+d]\n", base);
    emit_free_array(b, "rdi");
    braw(b, "    jmp __throw_clean\n");
}

static void emit_destroy_var(struct buf *b, struct cg_func *f, struct cg_var *v)
{
    (void)f;   /* 释放不再内联展开 drop（改为调用对象自带的动态 drop），f 仅为调用点一致性保留 */
    int id = g_seq++;
    bfmt(b, "    mov rax, [rbp%+d]\n", v->offset);
    bfmt(b, "    test rax, rax\n");
    bfmt(b, "    jz .LB%d\n", id);
    if (v->arr_stack_owned && v->type && type_element_needs_release(v->type)) {
        /* 定长栈数组持拥有类元素：元素（指向堆对象的指针）逐个释放；数组本身在栈上，**不** __free */
        emit_release_elem_loop(b, id, v->offset, v->type->elem, v->count);
    } else if (v->is_arr_owned && v->type && type_element_needs_release(v->type)) {
        /* 运行时数组持有拥有类元素（元素槽为指向堆对象的指针，8B）：逐个非空槽释放 */
        emit_release_elem_loop(b, id, v->offset, v->type->elem, -1);
        bfmt(b, "    mov rax, [rbp%+d]\n", v->offset);   /* 重取数组基址 */
        bfmt(b, "    mov rdi, rax\n");
        emit_free_array(b, "rdi");
    } else {
        if (v->is_arr_owned) {
            /* 无析构数组块：仅 __free（基址需 -8 才是块首+8） */
            bfmt(b, "    mov rdi, rax\n");
            emit_free_array(b, "rdi");
        } else {
            /* **动态 drop**：对象自带 `<类>$drop`（固定 [obj+8]）→ 静态类型是基类/接口也能释放到
             * 具体类的拥有字段，且运行期递归（无深度上限） */
            {
                int nd = g_seq++;
                bfmt(b, "    mov rax, [rbp%+d]\n", v->offset);
                braw(b, "    mov rax, [rax+8]\n");
                braw(b, "    test rax, rax\n");
                bfmt(b, "    jz .Lnd%d\n", nd);
                bfmt(b, "    mov rdi, [rbp%+d]\n", v->offset);
                braw(b, "    call rax\n");
                bfmt(b, ".Lnd%d:\n", nd);
            }
            bfmt(b, "    mov rax, [rbp%+d]\n", v->offset);
            bfmt(b, "    mov rdi, rax\n");
            braw(b, "    call __free\n");
        }
    }
    bfmt(b, ".LB%d:\n", id);
}

/* 调用析构/释放一个拥有资源的局部变量（编译期已 tracked 为存活时才发射） */
static void destroy_var(struct buf *b, struct cg_func *f, struct cg_var *v)
{
    if (!v->alive) return;
    emit_destroy_var(b, f, v);
    v->alive = 0;
}

/* finally 体里的控制转移（return/break/continue）或再次 throw 会**丢弃**正在传播的异常：
 * 异常对象由 `__exc_value` 拥有（`__exc_is_obj` 非 0 时是堆对象的指针），不释放就泄漏
 * （`finally { return 7; }` 吞掉 `throw new E()` ⇒ --check-leaks 报 1 块）
 * 被 catch 接管的异常会把 `__exc_value` 清零，因此这里只看「尚未接管」的残留值 */
static void emit_drop_pending_exc(struct buf *b, struct cg_func *f)
{
    int lskip = new_label();
    char nm[40];
    snprintf(nm, sizeof nm, "__exc_tmp_%d", g_seq++);
    struct cg_var *tv = add_var(f, nm, 8, NULL, NULL);
    tv->is_owned_cls = 1;
    braw(b, "    mov rax, [rip + __exc_value]\n");
    braw(b, "    test rax, rax\n");
    bfmt(b, "    jz .L%d\n", lskip);
    braw(b, "    mov rcx, [rip + __exc_is_obj]\n");
    braw(b, "    test rcx, rcx\n");
    bfmt(b, "    jz .L%d\n", lskip);
    bfmt(b, "    mov [rbp%+d], rax\n", tv->offset);
    braw(b, "    mov qword ptr [rip + __exc_value], 0\n");
    braw(b, "    mov qword ptr [rip + __exc_is_obj], 0\n");
    destroy_var(b, f, tv);
    bfmt(b, ".L%d:\n", lskip);
}

/* 该变量是否持有需在退出作用域时析构/释放的资源 */
static int var_owns(struct cg_var *v)
{
    return v->needs_dtor || v->is_arr_owned || v->arr_stack_owned || v->is_owned_cls;
}

/* 移动所有权后，把源变量槽位置 0（该变量不再拥有；作用域退出时据此跳过析构/释放）
 * 只适用于 8 字节槽位（类实例指针 / 数组指针） */
static void null_var(struct buf *b, struct cg_var *v)
{
    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", v->offset);
}

/* 销毁所有仍存活的拥有资源/需析构的局部变量（return / 函数结束前） */
static void destroy_live(struct buf *b, struct cg_func *f)
{
    for (struct cg_var *v = f->vars; v; v = v->next)
        if (var_owns(v)) destroy_var(b, f, v);
}

#define CG_MAX_DESTROY 256

/* 返回路径的析构：发射后恢复 alive 标志
 * 返回是终结路径，同一变量的析构在后续的非返回路径（循环体末尾 scope_pop、函数末尾 epilogue）
 * 还要各自发射一次；在这里清掉 alive 会让那些路径的析构不发射，循环体内的对象每轮泄漏 */
static void destroy_until(struct buf *b, struct cg_func *f, struct cg_var *stop)
{
    struct cg_var *vs[CG_MAX_DESTROY];
    int n = 0;
    for (struct cg_var *v = f->vars; v && v != stop && n < CG_MAX_DESTROY; v = v->next)
        if (var_owns(v) && v->alive) vs[n++] = v;
    int save[CG_MAX_DESTROY];
    for (int i = 0; i < n; i++) { save[i] = vs[i]->alive; destroy_var(b, f, vs[i]); }
    for (int i = 0; i < n; i++) vs[i]->alive = save[i];
}

/* break 出 switch：只析构**嵌套块**里的变量（switch 作用域自身的变量由 lend 处的 scope_pop 处理，
 * 这里若一并析构会双重释放——`case 1: P q = new P(); break;` 双释放） */
static void destroy_above_scope(struct buf *b, struct cg_func *f, struct cg_scope *mark)
{
    struct cg_scope *sc = f->scopes;
    struct cg_var *boundary = f->vars;
    while (sc && sc != mark) {
        if (sc->next == mark) { boundary = sc->vars_head; break; }
        sc = sc->next;
    }
    if (!sc) return;   /* 不在 expect 的作用域链上（防御） */
    destroy_until(b, f, boundary);
}

/* 作用域入口把本作用域**拥有资源**的变量槽清零：块/switch 可能被 `continue`/`break`/`case`
 * 跳进跳过声明语句的路径（循环第二轮、switch 未命中的 case），槽里是上一次的旧指针
 * 作用域退出/异常 handler 的析构会把它当有效块二次释放（`case 1: P q = new P(); break;` 双释放）
 * 清零后 emit_destroy_var 的 null 判断自然跳过 */
static void emit_zero_owned_scope(struct buf *b, struct cg_func *f, struct cg_scope *sc)
{
    if (!sc) return;
    for (struct cg_var *v = f->vars; v && v != sc->vars_head; v = v->next)
        if (var_owns(v)) bfmt(b, "    mov qword ptr [rbp%+d], 0\n", v->offset);
}

static void destroy_live_on_return(struct buf *b, struct cg_func *f)
{
    destroy_until(b, f, NULL);
}

/* ---------- try/finally 支持 ---------- */

/* 压入一个待执行 finally 上下文（body 为 finally 体 AST） */
static struct cg_fin *fin_push(struct cg_func *f, const struct mc_node *body)
{
    struct cg_fin *x = (struct cg_fin *)calloc(1, sizeof *x);
    x->body = body;
    x->loop_depth = f->fin_depth;   /* 压入时的 finally 栈深度：与 loop->fin_depth 比较可判「是否在目标循环体内」 */
    x->next = f->fins;
    f->fins = x;
    f->fin_depth++;
    return x;
}

/* 弹出最近的 n 个 finally 上下文（不生成代码） */
static void fin_pop_ctx(struct cg_func *f, struct cg_fin *upto)
{
    while (f->fins && f->fins != upto) {
        struct cg_fin *d = f->fins;
        f->fins = d->next;
        f->fin_depth--;
        free(d);
    }
}

/* 执行「待执行 finally」：链是内→外，逐个生成其 finally 体
 * filter_loop 非 0 时只执行「在目标循环体内压入」的那些（用压入时的 finally 栈深度与循环入口深度比较）
 * 生成某个 finally 体时把它自身及其内层从栈上摘掉，避免体内 return/break 递归重复生成同一 finally */
static void gen_stmt(struct buf *b, struct cg_func *f, const struct mc_node *n);

static void emit_pending_fins(struct buf *b, struct cg_func *f, int filter_loop)
{
    int target = (filter_loop && f->loops) ? f->loops->fin_depth : 0;
    for (struct cg_fin *x = f->fins; x; x = x->next) {
        if (filter_loop && x->loop_depth < target) break;   /* 该 finally 在目标循环之外 → 不执行 */
        struct cg_fin *keep = f->fins;
        int keep_if = f->in_finally;
        f->fins = x->next;                                  /* 暂时摘掉自身及其内层 */
        f->in_finally = 1;
        if (x->body) gen_stmt(b, f, x->body);
        f->in_finally = keep_if;
        f->fins = keep;
    }
}

/* 作用域直接声明的拥有型变量 */
static int scope_direct_owned(struct cg_func *f, struct cg_scope *s)
{
    for (struct cg_var *v = f->vars; v && v != s->vars_head; v = v->next)
        if (var_owns(v)) return 1;
    return 0;
}

/* 进入块作用域：记账；清理帧在变量表确定后由 scope_pop 按需回填 */
static void scope_push(struct buf *b, struct cg_func *f)
{
    struct cg_scope *s = (struct cg_scope *)calloc(1, sizeof *s);
    s->vars_head = f->vars;
    s->next = f->scopes;
    s->lab = g_seq++;
    s->entry_pos = b->len;
    f->scopes = s;
}

/* 离开块作用域：无直接拥有型变量时省略清理帧与 handler
 * 有则回填入口压帧与槽位清零，并在正常路径弹帧、在 f->land 写块清理 handler */
static void scope_pop(struct buf *b, struct cg_func *f)
{
    struct cg_scope *s = f->scopes;
    if (!s) return;
    if (scope_direct_owned(f, s)) {
        f->frame_pushes++;
        struct buf head = {0};
        /* 运行时清理帧（32 B）：[+0]=next [+8]=rbp [+16]=handler(__bsc_<lab>) */
        braw(&head, "    sub rsp, 32\n");
        bfmt(&head, "    mov rax, %s\n", frame_slot_ref(0));
        braw(&head, "    mov [rsp], rax\n");
        braw(&head, "    mov [rsp+8], rbp\n");
        bfmt(&head, "    lea rax, [rip + __bsc_%d]\n", s->lab);
        braw(&head, "    mov [rsp+16], rax\n");
        braw(&head, "    mov rax, rsp\n");
        bfmt(&head, "    mov %s, rax\n", frame_slot_ref(0));
        emit_zero_owned_scope(&head, f, s);
        buf_insert(b, s->entry_pos, head.s ? head.s : "");
        free(head.s);
        /* 弹出运行时清理帧（rsp 此刻指向该帧 [+0]=next） */
        braw(b, "    mov rax, [rsp]\n");
        bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
        braw(b, "    add rsp, 32\n");
        /* 块清理 handler：异常回绕经过本块时析构「本块直接拥有」的变量（alive 过滤掉已由嵌套块帧处理的） */
        bfmt(&f->land, "__bsc_%d:\n", s->lab);
        braw(&f->land, "    mov rbp, [rdi+8]\n");
        for (struct cg_var *v = f->vars; v && v != s->vars_head; v = v->next)
            if (var_owns(v) && v->alive) emit_destroy_var(&f->land, f, v);
        braw(&f->land, "    jmp __throw_clean\n");
    }
    /* 正常销毁本块拥有变量/需析构 */
    for (struct cg_var *v = f->vars; v && v != s->vars_head; v = v->next)
        if (var_owns(v)) destroy_var(b, f, v);
    /* 变量表随作用域一起回退；不回退的后果：内层块里的**同名**变量在块结束后仍是「最近的」，
     * 之后对同名变量的引用会解析到已出作用域的槽 —— find_var 是「最近优先」，但作用域已经结束
     * 两例：`{ s32 v = 3; } return v;` 返回 3（应为 7）；嵌套 try 的外层 `catch (s32 e)`
     * 读到内层 catch 的 e 槽（值错）；cg_var 节点本身不释放（缓冲区里已按值写入偏移） */
    f->vars = s->vars_head;
    f->scopes = s->next;
    free(s);
}

/* 调用实参一次性收集的上限（寄存器 + 栈上传参共用）；超过此数的调用会被截断，
 * nargs 与实际收集数不一致会越界读实参数组 */
#define MC_MAX_ARGS 32

/* 类型大小（字节） */
static int type_size(const struct mc_type *t)
{
    if (!t) return 8;
    switch (t->tkind) {
        case MT_PTR: case MT_REF: return 8;
        case MT_ARRAY: return 8;   /* 数组 = 指针 */
        case MT_PRIMARY:
            if (!t->name) return 8;
            if (strcmp(t->name, "bool") == 0 || strcmp(t->name, "char") == 0 ||
                strcmp(t->name, "u8") == 0 || strcmp(t->name, "s8") == 0 ||
                strcmp(t->name, "byte") == 0) return 1;
            if (strcmp(t->name, "u16") == 0 || strcmp(t->name, "s16") == 0 ||
                strcmp(t->name, "dword") == 0) return 2;
            if (strcmp(t->name, "u32") == 0 || strcmp(t->name, "s32") == 0 ||
                strcmp(t->name, "f32") == 0) return 4;
            return 8;   /* u64/s64/f64/usize/ssize/qword/类 */
    }
    return 8;
}

/* ---------- 前向声明 ---------- */
static void gen_stmt(struct buf *b, struct cg_func *f, const struct mc_node *n);
/* 类/接口链是否声明了成员 member（类沿父链、接口沿 implements/extends 链递归）
 * 一个类型参数可有多条 require 要求，成员符号要按**声明该成员的那条要求**拼 */
static int class_chain_has_member(const struct mc_class *c, const char *member, int depth)
{
    if (!c || !member || depth > 16) return 0;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        const struct mc_member *mm = (const struct mc_member *)m;
        if (mm->name && strcmp(mm->name, member) == 0) return 1;
    }
    if (class_chain_has_member(mc_parent(c), member, depth + 1)) return 1;
    for (const struct mc_node *im = c->implements; im; im = im->next) {
        if (im->kind != MCN_IDENT) continue;
        const struct mc_ident *id = (const struct mc_ident *)im;
        if (id->iface_resolved && (const struct mc_class *)id->iface_resolved != c &&
            class_chain_has_member((const struct mc_class *)id->iface_resolved, member, depth + 1))
            return 1;
    }
    return 0;
}

/* 类型参数名 → 用于成员 member 解析的**要求类名**；非类型参数就原样返回
 * 泛型模板体也会被发射（运行的是特化副本），`this.v.speak()` 里 v 的静态类型是 `T`，
 * 直接拼符号会得到 `T_speak` → 汇编期 undefined symbol；按要求类拼即可
 * 多条 require（<T require A & B>）时挑出声明该成员的那条（符号/槽键会指向错误接口）
 * 都不含该成员或无要求时回退第一条要求；调用点若已有 sema 盖章的 resolved_owner 优先用后者 */
static const char *resolve_type_param_bound_for(struct cg_func *f, const char *name, const char *member)
{
    if (!name) return NULL;
    struct cg_var *tv = find_var(f, "this");
    struct mc_class *mc = (tv && tv->type_name) ? find_mc_class(tv->type_name) : NULL;
    if (!mc || !mc->generics) return name;
    for (const struct mc_node *p = mc->generics->params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (!pa->name || strcmp(pa->name, name) != 0) continue;
        const char *first = NULL;
        if (pa->bounds) {
            for (const struct mc_node *b = pa->bounds; b; b = b->next) {
                const struct mc_type *bt = (const struct mc_type *)b;
                if (!bt->name) continue;
                if (!first) first = bt->name;
                struct mc_class *bc = bt->resolved ? (struct mc_class *)bt->resolved : find_mc_class(bt->name);
                if (member && class_chain_has_member(bc, member, 0)) return bt->name;
            }
        } else if (pa->has_bound && pa->type && pa->type->name) {
            first = pa->type->name;
            struct mc_class *bc = pa->type->resolved ? (struct mc_class *)pa->type->resolved
                                                     : find_mc_class(pa->type->name);
            if (member && class_chain_has_member(bc, member, 0)) return pa->type->name;
        }
        return first ? first : name;
    }
    return name;
}


static int char_lit_value(const char *text);   /* 定义见下方「字符字面量」处 */

/* 数组字面量用：把常量整数表达式折叠成值（`{1,,9}` 的填充边界要它）
 * sema 已保证两侧是常量整数，这里只覆盖实际会出现的形态（字面量 / 字符 / 一元负号），
 * 折叠失败返回 0（调用方跳过该填充段——不会产出错误代码，sema 已先报错） */
static int cg_const_int(const struct mc_node *n, long long *out)
{
    if (!n) return 0;
    if (n->kind == MCN_INT_LIT) { *out = ((const struct mc_int_lit *)n)->value; return 1; }
    if (n->kind == MCN_CHAR_LIT) {
        const char *t = ((const struct mc_str_lit *)n)->text;
        if (!t) return 0;
        *out = char_lit_value(t);   /* 复用字符字面量解析（含 '\n' 这类转义） */
        return 1;
    }
    if (n->kind == MCN_UNARY) {
        const struct mc_unary *u = (const struct mc_unary *)n;
        if (u->op == OP_MINUS) {
            long long v = 0;
            if (cg_const_int(u->operand, &v)) { *out = -v; return 1; }
        }
    }
    return 0;
}

/* 数组字面量用：把常量存进 `rdx` 指向的元素槽（第 idx 个元素，宽度 esz）
 * 立即数按宽度截断 —— 与变量初始化的收窄语义一致（sema 已做 check_const_fits） */
static void store_scalar_imm(struct buf *b, int esz, long long v, long long idx)
{
    long long off = idx * (long long)esz;
    switch (esz) {
        case 1: bfmt(b, "    mov byte ptr [rdx%+lld], %d\n", off, (int)(unsigned char)v); break;
        case 2: bfmt(b, "    mov word ptr [rdx%+lld], %d\n", off, (int)(unsigned short)v); break;
        case 4: bfmt(b, "    mov dword ptr [rdx%+lld], %d\n", off, (int)(unsigned int)v); break;
        default: bfmt(b, "    mov qword ptr [rdx%+lld], %lld\n", off, v); break;
    }
}

/* 数组字面量用：把 gen_expr 的结果（整数在 rax / 浮点在 xmm0）存进 `rdx` 指向的元素槽
 * `need_sign_ext` 用于 8 字节元素：`-1` 这类表达式的结果可能只在 32 位寄存器里（如一元负号发
 * `neg eax`），直接存 rax 会把高 32 位残留写进去 ⇒ 按 32 位符号扩展到 64 位再存 */
static void store_scalar_reg(struct buf *b, int esz, long long idx, int need_sign_ext)
{
    long long off = idx * (long long)esz;
    switch (esz) {
        case 1: bfmt(b, "    mov byte ptr [rdx%+lld], al\n", off); break;
        case 2: bfmt(b, "    mov word ptr [rdx%+lld], ax\n", off); break;
        case 4: bfmt(b, "    mov dword ptr [rdx%+lld], eax\n", off); break;
        default:
            if (need_sign_ext) {
                braw(b, "    movsxd rax, eax\n");
            }
            bfmt(b, "    mov qword ptr [rdx%+lld], rax\n", off);
            break;
    }
}

static void gen_expr(struct buf *b, struct cg_func *f, const struct mc_node *n);
static void gen_expr_inner(struct buf *b, struct cg_func *f, const struct mc_node *n);
static void gen_stmt_inner(struct buf *b, struct cg_func *f, const struct mc_node *n);
/* 递归深度上限：码生每层栈帧较大（2 万层嵌套块 --emit ⇒ SIGSEGV）⇒ 取 2048 */
#define MC_CG_MAX_DEPTH 2048
static int int_name_is_signed(const char *n);
static int expr_int_width(struct cg_func *f, const struct mc_node *n);
static int expr_unsigned(struct cg_func *f, const struct mc_node *n);
static void gen_int_expr(struct buf *b, struct cg_func *f, const struct mc_node *n, int w);
static void gen_test_zero(struct buf *b, struct cg_func *f, const struct mc_node *n);
static int emit_user_conv(struct buf *b, struct cg_func *f, const struct mc_node *n, const struct mc_type *dst);

/* 构造器体第一条语句是否为 `super(args);`（规范 7.10） */
static const struct mc_call *first_super_call(const struct mc_node *body)
{
    if (body && body->kind == MCN_BLOCK) body = ((const struct mc_block *)body)->body;
    if (!body || body->kind != MCN_EXPR_STMT) return NULL;
    struct mc_stmtexpr *e = (struct mc_stmtexpr *)body;
    if (e->expr && e->expr->kind == MCN_CALL && ((struct mc_call *)e->expr)->fn->kind == MCN_SUPER)
        return (const struct mc_call *)e->expr;
    return NULL;
}

/* 祖先链上的「无参」构造器（隐式 super() 用）：签名已计算时按 sig_text == "$0"，
 * 按形参表为空（过渡期旧行为） */
static const struct mc_node *class_zero_arg_ctor(const char *cls, int *has)
{
    struct mc_class *c = cls ? find_mc_class(cls) : NULL;
    if (has) *has = 0;
    for (; c; c = mc_parent(c)) {
        for (const struct mc_node *m = c->members; m; m = m->next) {
            if (m->kind != MCN_CONSTRUCTOR) continue;
            if (has) *has = 1;
            const struct mc_member *ct = (const struct mc_member *)m;
            int zero = ct->sig_text ? (strcmp(ct->sig_text, "$0") == 0) : (ct->params == NULL);
            if (zero) return m;
        }
    }
    return NULL;
}

/* 祖先链上第一个构造器（构造器解析未盖章时的 super(args) 回退用，
 * 符号要带它的签名）；无则 NULL */
static const struct mc_node *class_first_ctor_chain(const char *cls)
{
    for (struct mc_class *c = cls ? find_mc_class(cls) : NULL; c; c = mc_parent(c))
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_CONSTRUCTOR) return m;
    return NULL;
}

/* ---------- place move（按值使用一个位置 = 所有权移出） ---------- */

/* 表达式的静态类型是否为「拥有类」（非复制普通类：带析构或无析构的普通类） */
static int expr_is_owning_class(struct cg_func *f, const struct mc_node *n)
{
    const struct mc_type *t = expr_type(f, n);
    if (!t) return 0;
    return type_has_dtor(t) || type_is_owned_cls(t);
}

/* 该实参是否需要在调用点「当场移出所有权」：形参为拥有类 且 实参是位置/三元/转换（非变量，
 * 变量走调用后的 null_var —— 这样方法接收者等其它实参的求值顺序不受影响） */
static int arg_is_move_out(struct cg_func *f, const struct mc_node *arg, const struct mc_type *pt)
{
    if (!arg || !pt) return 0;
    if (arg->kind != MCN_MEMBER && arg->kind != MCN_INDEX &&
        arg->kind != MCN_TERNARY && arg->kind != MCN_CAST) return 0;
    if (!(type_has_dtor(pt) || type_is_owned_cls(pt))) return 0;
    return expr_is_owning_class(f, arg);
}

/* 表达式在「按值取用」语境下是否把所有权交给接收方（与 sema 的 expr_yields_ownership 对应） */
static int expr_yields_ownership(struct cg_func *f, const struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_NEW: case MCN_CALL: case MCN_MEMBER: case MCN_INDEX: return 1;
        case MCN_IDENT: {
            struct cg_var *v = find_var(f, ((struct mc_ident *)n)->name);
            return v && var_owns(v);
        }
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            return expr_yields_ownership(f, t->a) && expr_yields_ownership(f, t->b);
        }
        case MCN_CAST: return expr_yields_ownership(f, ((struct mc_cast *)n)->operand);
        default: return 0;
    }
}

/* 该表达式在拥有类目标/形参语境下是否需要「按值取用」（移出/移交） */
static int expr_needs_move_out(struct cg_func *f, const struct mc_node *n)
{
    if (!n) return 0;
    if (n->kind != MCN_MEMBER && n->kind != MCN_INDEX &&
        n->kind != MCN_TERNARY && n->kind != MCN_CAST) return 0;
    return expr_is_owning_class(f, n);
}

/* 读出一个拥有类 place（成员/下标）的值到 rax，并把该位置「忘掉」：
 *  - 成员：清该对象的「拥有字段掩码」对应位 + 字段置 0
 *  - 下标：元素槽置 0（数组逐元素释放循环会跳过空槽）
 * 从而所有权移出该位置，避免既移出又重复释放（或留下悬空指针）；退出时 rax = 对象指针 */
static void emit_move_out_place(struct buf *b, struct cg_func *f, const struct mc_node *n);

/* 按值取用一个表达式（拥有类语境）：三元按分支各自移出/求值，显式转换递归到操作数，
 * 成员/下标移出该位置，其余（变量 / new / 调用结果 / 字面量）普通求值；退出时 rax = 值 */
static void emit_move_out_expr(struct buf *b, struct cg_func *f, const struct mc_node *n)
{
    if (!n) return;
    if (n->kind == MCN_TERNARY) {
        struct mc_ternary *t = (struct mc_ternary *)n;
        gen_expr(b, f, t->cond);
        braw(b, "    test eax, eax\n");
        int lfalse = new_label(), lend = new_label();
        bfmt(b, "    jz .L%d\n", lfalse);
        emit_move_out_expr(b, f, t->a);
        bfmt(b, "    jmp .L%d\n", lend);
        bfmt(b, ".L%d:\n", lfalse);
        emit_move_out_expr(b, f, t->b);
        bfmt(b, ".L%d:\n", lend);
        return;
    }
    if (n->kind == MCN_CAST) { emit_move_out_expr(b, f, ((struct mc_cast *)n)->operand); return; }
    if (n->kind == MCN_MEMBER || n->kind == MCN_INDEX) { emit_move_out_place(b, f, n); return; }
    if (n->kind == MCN_IDENT) {
        /* 变量移出：取出值后置 0 其槽位（仅限拥有资源的变量） */
        struct cg_var *v = find_var(f, ((struct mc_ident *)n)->name);
        gen_expr(b, f, n);
        if (v && var_owns(v)) null_var(b, v);
        return;
    }
    gen_expr(b, f, n);
}

static void emit_move_out_place(struct buf *b, struct cg_func *f, const struct mc_node *n)
{
    if (n->kind == MCN_MEMBER) {
        struct mc_memberx *m = (struct mc_memberx *)n;
        const char *cls = expr_class(f, m->obj);
        struct cg_class *c = cls ? find_class(cls) : NULL;
        struct cg_field *fd = c ? find_field(c, m->name) : NULL;
        if (!fd || !c) { gen_expr(b, f, n); return; }
        gen_expr(b, f, m->obj);                              /* rax = 对象指针 */
        braw(b, "    mov rcx, rax\n");
        bfmt(b, "    mov rdx, [rcx%+d]\n", fd->offset);      /* rdx = 字段值（对象指针） */
        if (c->has_mask)
            bfmt(b, "    and qword ptr [rcx%+d], %d\n", c->mask_offset, ~(1 << fd->idx));
        bfmt(b, "    mov qword ptr [rcx%+d], 0\n", fd->offset);
        braw(b, "    mov rax, rdx\n");
        return;
    }
    if (n->kind == MCN_INDEX) {
        struct mc_index *x = (struct mc_index *)n;
        int esz = 8;                                         /* 拥有类元素：指向堆对象的指针 */
        const struct mc_type *ot = expr_type(f, x->obj);
        if (ot && ot->tkind == MT_ARRAY && ot->elem) esz = type_size(ot->elem);
        gen_expr(b, f, x->obj);                              /* rax = 数组基址 */
        braw(b, "    push rax\n");
        gen_expr(b, f, x->idx);                              /* eax = 下标 */
        braw(b, "    pop rcx\n");
        bfmt(b, "    imul eax, eax, %d\n", esz);
        braw(b, "    add rcx, rax\n");                       /* rcx = &a[i] */
        braw(b, "    mov rdx, [rcx]\n");
        braw(b, "    mov qword ptr [rcx], 0\n");             /* 元素槽置 0 */
        braw(b, "    mov rax, rdx\n");
        return;
    }
    gen_expr(b, f, n);
}

/* 判断函数/方法调用是否返回浮点，返回宽度（4/8）或 0 */
static int call_float_width(struct cg_func *f, const struct mc_call *c)
{
    /* 统一走 callee_ret_type：它覆盖 IDENT / 成员方法 / **`ns::f(...)` 限定调用** /
     * sema 解析出的声明；只处理 IDENT 与成员方法时 `ns::f()` 返回浮点宽度算成 0
     * （调用结果被当作整数处理），同名函数存在于多个命名空间时还会取到另一个声明 */
    const struct mc_type *rt = callee_ret_type(f, c);
    if (rt && rt->tkind == MT_PRIMARY) {
        if (strcmp(rt->name, "f32") == 0) return 4;
        if (strcmp(rt->name, "f64") == 0) return 8;
    }
    return 0;
}

static int expr_float_width(struct cg_func *f, const struct mc_node *n);   /* 见下：表达式浮点宽度 */

/* 整数（值在 rax/eax）→ xmm0；按**源宽度/符号性**选转换：
 *   - 8 字节有符号 `cvtsi2sd rax`（一律用 eax 时大 s64 只转低 32 位，静默错值）
 *   - 8 字节无符号走「符号位分支 + 两倍」算法（u64 ≥2^63 直接 cvtsi2sd 会错）
 *   - 4 字节无符号先 `mov ecx, eax` 零扩展到 64 位（u32 ≥2^31 直接当有符号会得负数） */
static void emit_int_to_float_reg(struct buf *b, int iw, int uns, int to_w)
{
    char sfx = (to_w == 4) ? 's' : 'd';
    if (iw >= 8) {
        if (!uns) { bfmt(b, "    cvtsi2s%c xmm0, rax\n", sfx); return; }
        int lsmall = new_label(), ldone = new_label();
        braw(b, "    test rax, rax\n");
        bfmt(b, "    jns .L%d\n", lsmall);
        braw(b, "    mov rcx, rax\n    shr rcx, 1\n    and eax, 1\n    or rcx, rax\n");
        bfmt(b, "    cvtsi2s%c xmm0, rcx\n", sfx);
        bfmt(b, "    add%s xmm0, xmm0\n", to_w == 4 ? "ss" : "sd");
        bfmt(b, "    jmp .L%d\n", ldone);
        bfmt(b, ".L%d:\n", lsmall);
        bfmt(b, "    cvtsi2s%c xmm0, rax\n", sfx);
        bfmt(b, ".L%d:\n", ldone);
    } else if (uns) {
        braw(b, "    mov ecx, eax\n");
        bfmt(b, "    cvtsi2s%c xmm0, rcx\n", sfx);
    } else {
        bfmt(b, "    cvtsi2s%c xmm0, eax\n", sfx);
    }
}

/* 浮点 xmm0 → 整数（结果在 rax/eax）；目标 8 字节且有符号用带符号转换
 * 目标 8 字节无符号：`d < 2^63` 走带符号；减 2^63 再置位（覆盖 u64 全范围
 * 一律 `cvttsd2si` 时 `(u64)1e19` 会得 INT64_MIN） */
static void emit_float_to_int_reg(struct buf *b, int sw, int dw, int uns)
{
    char s2 = (sw == 4) ? 's' : 'd';
    if (dw >= 8) {
        if (!uns) { bfmt(b, "    cvtts%c2si rax, xmm0\n", s2); return; }
        int lc = add_fconst(9223372036854775808.0);
        int lsmall = new_label(), ldone = new_label();
        bfmt(b, "    mov%s xmm1, [.LC%d]\n", (sw == 4) ? "ss" : "sd", lc);
        bfmt(b, "    ucomi%s xmm0, xmm1\n", (sw == 4) ? "ss" : "sd");
        bfmt(b, "    jb .L%d\n", lsmall);
        bfmt(b, "    sub%s xmm0, xmm1\n", (sw == 4) ? "ss" : "sd");
        bfmt(b, "    cvtts%c2si rax, xmm0\n", s2);
        braw(b, "    mov rcx, 9223372036854775808\n    or rax, rcx\n");
        bfmt(b, "    jmp .L%d\n", ldone);
        bfmt(b, ".L%d:\n", lsmall);
        bfmt(b, "    cvtts%c2si rax, xmm0\n", s2);
        bfmt(b, ".L%d:\n", ldone);
    } else if (uns) {
        /* u32 范围 [2^31,2^32) 需要 64 位转换后取低 32 位 */
        bfmt(b, "    cvtts%c2si rax, xmm0\n", s2);
    } else {
        bfmt(b, "    cvtts%c2si eax, xmm0\n", s2);
    }
}

static void gen_float_expr(struct buf *b, struct cg_func *f, const struct mc_node *n, int to_w)
{
    int sw = expr_float_width(f, n);
    if (sw) {
        gen_expr(b, f, n);
        if (sw != to_w) braw(b, sw == 4 ? "    cvtss2sd xmm0, xmm0\n" : "    cvtsd2ss xmm0, xmm0\n");
        return;
    }
    int iw = expr_int_width(f, n);
    int uns = expr_unsigned(f, n);
    gen_expr(b, f, n);
    emit_int_to_float_reg(b, iw, uns, to_w);
}

/* 按浮点宽度 w 把 xmm0 存入 [rbp+off] */
static void store_xmm(struct buf *b, int w, int off)
{
    if (w == 4) bfmt(b, "    movss [rbp%+d], xmm0\n", off);
    else bfmt(b, "    movsd [rbp%+d], xmm0\n", off);
}

/* 浮点类型的宽度（f32 → 4，f64 → 8，非浮点 → 0） */
static int float_type_width(const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY || !t->name) return 0;
    if (strcmp(t->name, "f32") == 0) return 4;
    if (strcmp(t->name, "f64") == 0) return 8;
    return 0;
}

/* 表达式浮点宽度（4/8），非浮点返回 0 */
static int expr_float_width(struct cg_func *f, const struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_FLOAT_LIT: return 8;
        case MCN_IDENT: {
            struct mc_ident *id = (struct mc_ident *)n;
            struct cg_var *v = find_var(f, id->name);
            const char *tn = v ? v->type_name : NULL;
            if (!tn) {
                const struct cg_field *bf = bare_field_of(f, id);
                tn = bf ? bf->type_name : NULL;
            }
            if (!tn) {
                const struct mc_global *gg = global_of_ident(id);
                if (gg && gg->type && gg->type->tkind == MT_PRIMARY) tn = gg->type->name;
            }
            if (tn) {
                if (strcmp(tn, "f32") == 0) return 4;
                if (strcmp(tn, "f64") == 0) return 8;
            }
            return 0;
        }
        case MCN_CAST: {
            struct mc_cast *c = (struct mc_cast *)n;
            if (c->type && c->type->tkind == MT_PRIMARY) {
                if (strcmp(c->type->name, "f32") == 0) return 4;
                if (strcmp(c->type->name, "f64") == 0) return 8;
            }
            return 0;
        }
        case MCN_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            const char *cn = expr_class(f, m->obj);
            struct cg_class *c = cn ? find_class(cn) : NULL;
            struct cg_field *fd = c ? find_field(c, m->name) : NULL;
            if (fd && fd->type_name) {
                if (strcmp(fd->type_name, "f32") == 0) return 4;
                if (strcmp(fd->type_name, "f64") == 0) return 8;
            }
            return 0;
        }
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            const struct mc_type *at = expr_type(f, x->obj);
            if (at && at->tkind == MT_ARRAY && at->elem)
                return type_is_float(at->elem) ? type_size(at->elem) : 0;
            return 0;
        }
        case MCN_CALL: return call_float_width(f, (struct mc_call *)n);
        case MCN_BINARY: {   /* 任一操作数为浮点 → 结果浮点（宽度取较宽者） */
            struct mc_binary *x = (struct mc_binary *)n;
            if (x->op == OP_AND || x->op == OP_OR) return 0;   /* 逻辑运算结果为 bool */
            int wa = expr_float_width(f, x->l), wb = expr_float_width(f, x->r);
            if (!wa && !wb) return 0;
            return (wa == 8 || wb == 8) ? 8 : 4;
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            if (u->op == OP_MINUS || u->op == OP_PLUS) return expr_float_width(f, u->operand);
            if (u->op == OP_STAR) {
                /* `*p`（浮点指针解引用）：宽度取自被指向类型，与 OP_STAR 的码生分支
                 * （`if (elt && type_is_float(elt))` → movss/movsd）一致；这里返回 0 时
                 * `(s32)(*p)` 走整数路径把**指针本身**当结果（特性 274） */
                const struct mc_type *pt = expr_type(f, u->operand);
                const struct mc_type *elt =
                    (pt && (pt->tkind == MT_PTR || pt->tkind == MT_REF)) ? pt->elem : NULL;
                return float_type_width(elt);
            }
            return 0;
        }
        case MCN_POSTFIX: return expr_float_width(f, ((struct mc_unary *)n)->operand);
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            int wa = expr_float_width(f, t->a), wb = expr_float_width(f, t->b);
            return (wa == 8 || wb == 8) ? 8 : (wa ? wa : wb);
        }
        default: return 0;
    }
}

/* 字符字面量文本（`'A'` / `'\n'` / `'\0'` / `'\\''`）→ 字节值
 * 与 lexer 的 lex_escape 支持同一组转义 */
static int char_lit_value(const char *text)
{
    if (!text || !text[0]) return 0;
    if (text[1] == '\\' && text[2]) {
        switch (text[2]) {
            case 'n': return '\n';
            case 't': return '\t';
            case 'r': return '\r';
            case '0': return 0;
            case '\\': return '\\';
            case '\'': return '\'';
            case '"': return '"';
            case 'x': {
                /* `'\xNN'`：最多两位十六进制，与 lexer 的 `lex_escape` 语义一致 ✓
                 * 没有这一支时落到 default，取到反斜杠后的 'x'（= 120）✗
                 * —— `'\x41'` 得 120、应为 65；这里手写判断，
                 * 自写 isxdigit，不引入 <ctype.h> */
                int v = 0, i = 3, n = 0;
                for (; n < 2; n++) {
                    char d = text[i];
                    int hv;
                    if (d >= '0' && d <= '9') hv = d - '0';
                    else if (d >= 'a' && d <= 'f') hv = d - 'a' + 10;
                    else if (d >= 'A' && d <= 'F') hv = d - 'A' + 10;
                    else break;
                    v = v * 16 + hv;
                    i++;
                }
                return n ? v : (unsigned char)text[2];   /* `'\x'` 无十六进制位：按原样字符（容错） */
            }
            default: return (unsigned char)text[2];
        }
    }
    return (unsigned char)text[1];
}

/* 判断表达式结果是否为浮点（结果在 xmm0 而非 eax） */
static int expr_float(struct cg_func *f, const struct mc_node *n)
{
    return expr_float_width(f, n) != 0;
}

/* ==================== 整数宽度（1/2/4/8 字节）与符号性 ====================
 * 目标后端约定：
 *   - 整数表达式的静态宽度 ≤ 4 → 结果在 eax；宽度 = 8 → 结果在 rax
 *   - 一处 4 字节值流入 8 字节位置（8 字节变量/字段/元素/形参/返回值）时，按
 *     源类型的符号性显式扩展（有符号 `cdqe`，无符号 `mov eax` 已零扩展）
 *   - 8 字节类型（s64/u64/usize/ssize/qword/指针/引用/数组/类）的四则运算、除法、比较、
 *     移位一律用 64 位寄存器形式；无符号类型的除法/右移/比较用无符号指令 */

/* 整数类型字节宽度；非整数（浮点/void/未知）返回 0
 * 指针/引用/数组/类都按 8 字节（它们承载的是 64 位地址） */
static int int_type_width(const struct mc_type *t)
{
    if (!t) return 0;
    if (t->tkind == MT_PTR || t->tkind == MT_REF || t->tkind == MT_ARRAY) return 8;
    if (t->tkind != MT_PRIMARY || !t->name) return 0;
    if (strcmp(t->name, "f32") == 0 || strcmp(t->name, "f64") == 0 ||
        strcmp(t->name, "void") == 0 || strcmp(t->name, "null") == 0) return 0;
    return type_size(t);   /* bool/char/u8/s8=1 … u64/s64/usize/qword=8；类名（对象指针）=8 */
}

/* 无符号整数类型？（char 按无符号字节处理，bool 亦为无符号） */
static int int_type_unsigned(const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY || !t->name) return 0;
    static const char *us[] = {"u8","u16","u32","u64","usize","uptr","char","bool","byte", NULL};
    for (int i = 0; us[i]; i++) if (strcmp(t->name, us[i]) == 0) return 1;
    return 0;
}

/* 类型名是否为有符号整数（s8/s16/s32/s64/ssize）；用于窄整数载入的符号扩展判定 */
static int int_name_is_signed(const char *n)
{
    if (!n) return 0;
    static const char *ss[] = {"s8","s16","s32","s64","ssize","sptr", NULL};
    for (int i = 0; ss[i]; i++) if (strcmp(n, ss[i]) == 0) return 1;
    return 0;
}

/* ---------- 标量异常的类型标签（规范第 12 章：多 catch 逐个按声明类型匹配） ----------
 * 类实例用 `__exc_is_obj` + `__exc_matches`（含基类链 / implements）；基本类型与指针/数组
 * 用运行期全局 `__exc_kind`，于是 `catch (s32 e)` **不会**吞掉 f64 异常
 * 匹配到**类别**粒度：有符号整型 / 无符号整型 / f32 / f64 / 指针·数组 ——
 *   * 整型宽度不区分：语言有隐式整数转换（`throw s8值` 可被 `catch (s32 e)` 接收）
 *   * 浮点宽度**区分**：f32/f64 的位模式与 catch 侧转回宽度不同，混了会读出错误值 */
enum { EK_NONE = 0, EK_SINT = 1, EK_UINT = 2, EK_F32 = 3, EK_F64 = 4, EK_PTR = 5, EK_OBJ = 6 };

static int exc_kind_of_type(const struct mc_type *t)
{
    if (!t) return EK_NONE;
    switch (t->tkind) {
        case MT_PTR: case MT_ARRAY: case MT_REF: return EK_PTR;
        case MT_PRIMARY:
            if (!t->name) return EK_NONE;
            if (find_mc_class(t->name)) return EK_OBJ;   /* 类实例：标签只作兜底，实际走 __exc_matches */
            if (strcmp(t->name, "f32") == 0) return EK_F32;
            if (strcmp(t->name, "f64") == 0) return EK_F64;
            return int_name_is_signed(t->name) ? EK_SINT : EK_UINT;
        default: return EK_NONE;
    }
}

static int expr_int_width(struct cg_func *f, const struct mc_node *n);

/* 二元整数运算的运算宽度：任一操作数为 8 字节 → 8；常量移位计数 ≥ 32 也提升为 8
 * （32 位 x86 移位按 5 位取模，`1 << 40` 会退化成 `1 << 8`） */
static int expr_binop_width(struct cg_func *f, const struct mc_binary *x)
{
    if ((x->op == OP_SHL || x->op == OP_SHR) && x->r->kind == MCN_INT_LIT &&
        ((struct mc_int_lit *)x->r)->value >= 32) return 8;
    int a = expr_int_width(f, x->l), b = expr_int_width(f, x->r);
    return (a == 8 || b == 8) ? 8 : 4;
}

/* 表达式整数宽度：8 或 4；非整数（浮点/无类型）返回 0 */
static int expr_int_width(struct cg_func *f, const struct mc_node *n)
{
    if (!n) return 0;
    if (expr_float_width(f, n)) return 0;
    switch (n->kind) {
        case MCN_INT_LIT: {
            long long v = ((struct mc_int_lit *)n)->value;
            return (v > 2147483647LL || v < -2147483648LL) ? 8 : 4;
        }
        case MCN_CHAR_LIT: case MCN_BOOL_LIT: return 4;
        case MCN_STRING_LIT: case MCN_NULL_LIT: return 8;
        case MCN_BINARY: {
            struct mc_binary *x = (struct mc_binary *)n;
            /* 关系/相等/逻辑运算的结果是 bool（4 字节） */
            if (x->op == OP_AND || x->op == OP_OR || x->op == OP_EQ || x->op == OP_NEQ ||
                x->op == OP_LT || x->op == OP_LE || x->op == OP_GT || x->op == OP_GE) return 4;
            return expr_binop_width(f, x);
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            if (u->op == OP_NOT || u->op == OP_AMP || u->op == OP_STAR) {
                if (u->op == OP_NOT) return 4;
                if (u->op == OP_AMP) return 8;
                return int_type_width(expr_type(f, u->operand)) ? 8 : 4;   /* *p：与指针同宽 */
            }
            return expr_int_width(f, u->operand);
        }
        case MCN_POSTFIX: return expr_int_width(f, ((struct mc_unary *)n)->operand);
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            int a = expr_int_width(f, t->a), b = expr_int_width(f, t->b);
            return (a == 8 || b == 8) ? 8 : 4;
        }
        default: {
            int w = int_type_width(expr_type(f, n));
            return w >= 8 ? 8 : (w ? 4 : 8);   /* 类型未知 → 按 64 位（指针/对象）保守处理 */
        }
    }
}

/* 表达式是否无符号（决定除法/右移/比较用无符号指令） */
static int expr_unsigned(struct cg_func *f, const struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_BOOL_LIT: case MCN_CHAR_LIT: case MCN_STRING_LIT: case MCN_NULL_LIT: return 1;
        case MCN_INT_LIT: return ((struct mc_int_lit *)n)->value > 2147483647LL;   /* 超出 s32 的大字面量按无符号 */
        case MCN_BINARY: {
            struct mc_binary *x = (struct mc_binary *)n;
            if (x->op == OP_AND || x->op == OP_OR || x->op == OP_EQ || x->op == OP_NEQ ||
                x->op == OP_LT || x->op == OP_LE || x->op == OP_GT || x->op == OP_GE) return 1;  /* 结果 bool */
            return expr_unsigned(f, x->l) && expr_unsigned(f, x->r);
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            if (u->op == OP_NOT || u->op == OP_AMP) return 1;
            return expr_unsigned(f, u->operand);
        }
        case MCN_POSTFIX: return expr_unsigned(f, ((struct mc_unary *)n)->operand);
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            return expr_unsigned(f, t->a) || expr_unsigned(f, t->b);
        }
        default: return int_type_unsigned(expr_type(f, n));
    }
}

/* 生成整数表达式并把结果规范到 w 字节宽度（w=8 时 rax 为完整 64 位值）
 * 4 字节值流入 8 字节语境时按源符号性扩展；8 字节值流入 4 字节语境时低位即正确 */
static void gen_int_expr(struct buf *b, struct cg_func *f, const struct mc_node *n, int w)
{
    if (w < 8 || expr_float_width(f, n)) { gen_expr(b, f, n); return; }
    int nw = expr_int_width(f, n);
    gen_expr(b, f, n);
    if (nw != 8 && !expr_unsigned(f, n)) braw(b, "    cdqe\n");   /* eax → 符号扩展的 rax */
}

/* 按整数宽度发 `test`（零判定）；非整数表达式按 32 位处理 */
static void gen_test_zero(struct buf *b, struct cg_func *f, const struct mc_node *n)
{
    if (expr_int_width(f, n) == 8) braw(b, "    test rax, rax\n");
    else braw(b, "    test eax, eax\n");
}

/* 二元整数运算的发射：入口 rax/eax = 左，rcx/ecx = 右；出口 rax/eax = 结果
 * w = 8 → 64 位形式；uns = 1 → 无符号除法/右移/比较 */
static void emit_int_binop(struct buf *b, enum mc_punct_op op, int w, int uns)
{
    const char *R = (w == 8) ? "rax" : "eax";
    const char *C = (w == 8) ? "rcx" : "ecx";
    const char *D = (w == 8) ? "rdx" : "edx";
    switch (op) {
        case OP_PLUS:  bfmt(b, "    add %s, %s\n", R, C); break;
        case OP_MINUS: bfmt(b, "    sub %s, %s\n", R, C); break;
        case OP_STAR:  bfmt(b, "    imul %s, %s\n", R, C); break;
        case OP_SLASH:
            if (uns) bfmt(b, "    xor %s, %s\n    div %s\n", D, D, C);
            else bfmt(b, "    %s\n    idiv %s\n", (w == 8) ? "cqo" : "cdq", C);
            break;
        case OP_PERCENT:
            if (uns) bfmt(b, "    xor %s, %s\n    div %s\n", D, D, C);
            else bfmt(b, "    %s\n    idiv %s\n", (w == 8) ? "cqo" : "cdq", C);
            bfmt(b, "    mov %s, %s\n", R, D);
            break;
        case OP_AMP:   bfmt(b, "    and %s, %s\n", R, C); break;
        case OP_PIPE:  bfmt(b, "    or %s, %s\n", R, C); break;
        case OP_CARET: bfmt(b, "    xor %s, %s\n", R, C); break;
        case OP_SHL:   bfmt(b, "    shl %s, cl\n", R); break;                    /* 计数取 cl（= rcx 低 8 位） */
        case OP_SHR:   bfmt(b, "    %s %s, cl\n", uns ? "shr" : "sar", R); break; /* 无符号 → 逻辑右移 */
        case OP_LT:  bfmt(b, "    cmp %s, %s\n    set%s al\n    movzx eax, al\n", R, C, uns ? "b" : "l"); break;
        case OP_LE:  bfmt(b, "    cmp %s, %s\n    set%s al\n    movzx eax, al\n", R, C, uns ? "be" : "le"); break;
        case OP_GT:  bfmt(b, "    cmp %s, %s\n    set%s al\n    movzx eax, al\n", R, C, uns ? "a" : "g"); break;
        case OP_GE:  bfmt(b, "    cmp %s, %s\n    set%s al\n    movzx eax, al\n", R, C, uns ? "ae" : "ge"); break;
        case OP_EQ:  bfmt(b, "    cmp %s, %s\n    sete al\n    movzx eax, al\n", R, C); break;
        case OP_NEQ: bfmt(b, "    cmp %s, %s\n    setne al\n    movzx eax, al\n", R, C); break;
        default: break;
    }
}

/* 左值地址 → rax；返回该位置的字节宽度（0 = 不支持的左值形式） */
static int emit_lvalue_addr(struct buf *b, struct cg_func *f, const struct mc_node *n)
{
    if (!n) return 0;
    if (n->kind == MCN_IDENT) {
        struct mc_ident *id = (struct mc_ident *)n;
        struct cg_var *v = find_var(f, id->name);
        if (v) {
            bfmt(b, "    lea rax, [rbp%+d]\n", v->offset);
            return v->size;
        }
        const struct mc_global *gg = global_of_ident(id);
        if (gg) {
            emit_global_addr(b, gg);
            const struct mc_type *gt = gg->type;
            if (gt && gt->tkind == MT_ARRAY) return 8;
            if (global_is_copy_object(gg)) return 8;
            return gt ? type_size(gt) : 8;
        }
        braw(b, "    xor eax, eax\n");
        return 0;
    }
    if (n->kind == MCN_NS_MEMBER) {
        const struct mc_memberx *nm = (const struct mc_memberx *)n;
        if (nm->resolved_global && nm->resolved_global->kind == MCN_GLOBAL) {
            const struct mc_global *gg = (const struct mc_global *)nm->resolved_global;
            emit_global_addr(b, gg);
            if (gg->type && gg->type->tkind == MT_ARRAY) return 8;
            if (global_is_copy_object(gg)) return 8;
            return gg->type ? type_size(gg->type) : 8;
        }
        return 0;
    }
    if (n->kind == MCN_MEMBER) {
        struct mc_memberx *m = (struct mc_memberx *)n;
        const char *cls = expr_class(f, m->obj);
        struct cg_class *c = cls ? find_class(cls) : NULL;
        struct cg_field *fd = c ? find_field(c, m->name) : NULL;
        gen_expr(b, f, m->obj);                       /* 对象指针 → rax */
        if (!fd) return 0;
        if (fd->offset) bfmt(b, "    add rax, %d\n", fd->offset);
        return fd->size;
    }
    if (n->kind == MCN_UNARY) {
        /* `*p = v` / `(*p)++`：解引用左值 → 地址即指针本身 */
        struct mc_unary *u = (struct mc_unary *)n;
        if (u->op != OP_STAR) return 0;
        const struct mc_type *pt = expr_type(f, u->operand);
        const struct mc_type *elt = (pt && (pt->tkind == MT_PTR || pt->tkind == MT_REF)) ? pt->elem : NULL;
        gen_expr(b, f, u->operand);                  /* 指针 → rax */
        return elt ? type_size(elt) : 8;
    }
    if (n->kind == MCN_INDEX) {
        struct mc_index *x = (struct mc_index *)n;
        const struct mc_type *at = expr_type(f, x->obj);
        int esz = agg_elem_size(at);
        if (esz <= 0) esz = 4;
        int iw = expr_int_width(f, x->idx);
        gen_expr(b, f, x->obj);                       /* 基址 → rax */
        braw(b, "    push rax\n");
        gen_int_expr(b, f, x->idx, iw);
        braw(b, "    pop rcx\n");
        if (iw == 8) bfmt(b, "    imul rax, rax, %d\n", esz);
        else bfmt(b, "    imul eax, eax, %d\n", esz);
        braw(b, "    add rax, rcx\n");
        return esz;
    }
    return 0;
}

/* 自增/自减（前缀 `++x` 与后缀 `x++` 共用）：delta = ±1；postfix → 结果为旧值 */
static void emit_incdec(struct buf *b, struct cg_func *f, const struct mc_node *n, int delta, int postfix)
{
    const char *opn = (delta > 0) ? "add" : "sub";
    /* 浮点左值：xmm0 承载，结果即新值/旧值 */
    int fw = expr_float_width(f, n);
    if (fw) {
        const char *sfx = (fw == 4) ? "ss" : "sd";
        int lc = add_fconst(1.0);
        emit_lvalue_addr(b, f, n);                  /* rax = &l */
        braw(b, "    mov rcx, rax\n");
        if (fw == 4) braw(b, "    movss xmm0, [rcx]\n");
        else braw(b, "    movsd xmm0, [rcx]\n");
        if (postfix) bfmt(b, "    mov%s xmm2, xmm0\n", sfx);
        bfmt(b, "    mov%s xmm1, [.LC%d]\n", sfx, lc);
        bfmt(b, "    %s%s xmm0, xmm1\n", opn, sfx);
        if (fw == 4) braw(b, "    movss [rcx], xmm0\n");
        else braw(b, "    movsd [rcx], xmm0\n");
        if (postfix) bfmt(b, "    mov%s xmm0, xmm2\n", sfx);
        return;
    }
    const struct mc_type *lt = expr_type(f, n);
    int sw = emit_lvalue_addr(b, f, n);             /* 存储宽度 1/2/4/8 */
    if (!sw) { braw(b, "    xor eax, eax\n"); return; }
    int w = (sw >= 8) ? 8 : 4;                      /* 计算宽度 */
    int sgn = !int_type_unsigned(lt);
    const char *R = (w == 8) ? "rax" : "eax";
    const char *D = (w == 8) ? "rdx" : "edx";
    braw(b, "    mov rcx, rax\n");                  /* rcx = &l */
    if (sw == 1) bfmt(b, "    %s eax, byte ptr [rcx]\n", sgn ? "movsx" : "movzx");
    else if (sw == 2) bfmt(b, "    %s eax, word ptr [rcx]\n", sgn ? "movsx" : "movzx");
    else if (sw == 4) braw(b, "    mov eax, [rcx]\n");
    else braw(b, "    mov rax, [rcx]\n");
    if (postfix) bfmt(b, "    mov %s, %s\n", D, R);       /* 保存旧值（后缀结果） */
    bfmt(b, "    %s %s, 1\n", opn, R);
    if (sw == 1) braw(b, "    mov [rcx], al\n");
    else if (sw == 2) braw(b, "    mov [rcx], ax\n");
    else if (sw == 4) braw(b, "    mov [rcx], eax\n");
    else braw(b, "    mov [rcx], rax\n");
    if (postfix) bfmt(b, "    mov %s, %s\n", R, D);
}

static void gen_stmt_list(struct buf *b, struct cg_func *f, const struct mc_node *stmts)
{
    for (const struct mc_node *s = stmts; s; s = s->next) gen_stmt(b, f, s);
}


/* ==================== 用户定义转换 transform / from（规范第 7.11 节）====================
 * `transform <T> { ... }`：本类 → T；`from <S> v { ... }`：S → 本类
 * 两者都编译成类方法 `<类>___transform` / `<类>___from`（见 gen_program），
 * 隐式转换点（初始化 / 赋值 / 实参 / 返回 / 字段与元素写入）由 emit_user_conv 发射调用 */

/* 类型名是否相等（只比较顶层名字/数组元素） */
static int cg_type_same(const struct mc_type *a, const struct mc_type *b)
{
    if (!a || !b) return 0;
    if (a->tkind != b->tkind) return 0;
    if (a->tkind == MT_PRIMARY) return a->name && b->name && strcmp(a->name, b->name) == 0;
    if (a->tkind == MT_PTR || a->tkind == MT_REF || a->tkind == MT_ARRAY) return cg_type_same(a->elem, b->elem);
    return 0;
}

/* 类 cls 是否声明了 `transform <目标类型>`；返回该成员的转换目标类型，无则 NULL */
/* 用户转换的符号后缀：把目标/源类型 mangling 成符号安全片段（`Box<s32>` → `Box_s32_`）
 * 同一类可以有**多个** `transform`/`from`（不同目标/源类型），符号按类型区分
 * 不区分时撞成重复符号（`transform s32` + `transform f64` ⇒ duplicate symbol） */
static void conv_type_suffix_into(const struct mc_type *t, char *out, int n)
{
    char raw[256];
    mangle_type_into(t, raw, sizeof raw);
    size_t o = 0;
    for (const char *p = raw; *p && o + 1 < (size_t)n; p++)
        out[o++] = ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                    (*p >= '0' && *p <= '9') || *p == '_' || *p == '$') ? *p : '_';
    out[o] = '\0';
    if (!out[0]) snprintf(out, n, "void");
}

/* `<类符号>___transform$<目标类型>` / `<类符号>___from$<源类型>` */
static void conv_symbol_into(char *out, int n, const char *cls_sym, int is_transform,
                             const struct mc_type *t)
{
    char suf[256];
    conv_type_suffix_into(t, suf, sizeof suf);
    snprintf(out, n, "%s___%s$%s", cls_sym, is_transform ? "transform" : "from", suf);
}

/* 查找类（含父类）到 dst 的 transform；命中时同时带回**声明该 transform 的类** */
static struct mc_member *find_transform_to(const char *cls, const struct mc_type *dst,
                                           const struct mc_class **owner)
{
    struct mc_class *c = cls ? find_mc_class(cls) : NULL;
    for (; c; c = mc_parent(c))
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_TRANSFORM && cg_type_same(((struct mc_member *)m)->type, dst)) {
                if (owner) *owner = c;
                return (struct mc_member *)m;
            }
    return NULL;
}

/* 类 cls（含父类）是否有 `from <源类型>`；返回成员与该成员所在类 */
static struct mc_member *find_from_src(const char *cls, const struct mc_type *src,
                                       const struct mc_class **owner)
{
    struct mc_class *c = cls ? find_mc_class(cls) : NULL;
    for (; c; c = mc_parent(c))
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_FROM && cg_type_same(((struct mc_member *)m)->type, src)) {
                if (owner) *owner = c;
                return (struct mc_member *)m;
            }
    return NULL;
}

/* 把表达式 n 转成目标类型 dst 的值；若需要并已发射用户定义转换则返回 1
 * 调用者应在普通求值之前调用它 */
/* 表达式用于转换匹配的静态类型：字面量在 expr_type 里没有类型，按规范默认类型补齐
 * （整数/字符 → s32，布尔 → bool，字符串 → char[]） */
static const struct mc_type *expr_conv_type(struct cg_func *f, const struct mc_node *n)
{
    const struct mc_type *t = expr_type(f, n);
    if (t) return t;
    if (!n) return NULL;
    /* `this` 没有静态类型条目（expr_type 返回 NULL，类名由 expr_class 给出）⇒
     * 显式转换 `(s32)this` 绕过用户 transform，直接 `cdqe` 把对象指针当值返回
     * （类里 `(s32)this` 得 184，应为 6）；这里补上类型以便走 transform 路径 */
    if (n->kind == MCN_THIS) {
        const char *cls = expr_class(f, n);
        if (cls) return class_name_type(cls);
    }
    static struct mc_type arr_buf, prim_buf[4];
    static int idx = 0;
    struct mc_type *elem;
    switch (n->kind) {
        case MCN_INT_LIT: case MCN_CHAR_LIT:
        case MCN_BOOL_LIT: case MCN_STRING_LIT: case MCN_FLOAT_LIT: break;
        default: return NULL;
    }
    elem = &prim_buf[idx & 3];
    idx++;
    memset(elem, 0, sizeof *elem);
    elem->tkind = MT_PRIMARY;
    elem->name = (char *)((n->kind == MCN_BOOL_LIT) ? "bool" :
                          (n->kind == MCN_CHAR_LIT) ? "char" :
                          (n->kind == MCN_FLOAT_LIT) ? "f64" :
                          (n->kind == MCN_STRING_LIT) ? "char" : "s32");   /* char[] = 字符串 */
    memset(&arr_buf, 0, sizeof arr_buf);
    arr_buf.tkind = MT_ARRAY;
    arr_buf.elem = elem;
    return (n->kind == MCN_STRING_LIT) ? &arr_buf : elem;
}

static int emit_user_conv(struct buf *b, struct cg_func *f, const struct mc_node *n, const struct mc_type *dst)
{
    if (!n || !dst) return 0;
    const struct mc_type *st = expr_conv_type(f, n);
    const char *scn = class_type_name(st);
    const char *dcn = class_type_name(dst);
    if (scn && dcn && strcmp(scn, dcn) == 0) return 0;    /* 同类型无需转换 */
    /* 源是类，且该类有到 dst 的 transform（浮点的 transform 由下面的 from 分支处理） */
    const struct mc_class *owner = NULL;
    struct mc_member *tm = (scn && !expr_float_width(f, n))
                               ? find_transform_to(scn, dst, &owner) : NULL;
    if (tm) {
        gen_expr(b, f, n);                                /* 源对象指针 → rax */
        braw(b, "    mov rdi, rax\n");
        if (tm->symname) bfmt(b, "    call %s\n", tm->symname);   /* 跨库：用元数据记录的符号 */
        else {
            char sym[400];
            conv_symbol_into(sym, sizeof sym, csym(owner && owner->name ? owner->name : scn), 1, dst);
            bfmt(b, "    call %s\n", sym);
        }
        return 1;
    }
    /* 目标是类，且该类有从源类型构造的 from（源可为整数/浮点/数组/类） */
    if (dcn) {
        const struct mc_class *fowner = NULL;
        struct mc_member *fm = find_from_src(dcn, st, &fowner);
        struct mc_type *fs = fm ? fm->type : NULL;
        if (!fs && expr_float_width(f, n)) {   /* 浮点源：f32/f64 隐式互转后匹配 */
            fm = find_from_src(dcn, class_name_type(expr_float_width(f, n) == 4 ? "f32" : "f64"), &fowner);
            fs = fm ? fm->type : NULL;
        }
        if (fs) {
            int fw = float_type_width(fs);
            if (fw) gen_float_expr(b, f, n, fw);          /* 浮点源 → xmm0 */
            else {
                gen_int_expr(b, f, n, int_type_width(fs) >= 8 ? 8 : 4);
                braw(b, "    mov rdi, rax\n");
            }
            if (fm && fm->symname) bfmt(b, "    call %s\n", fm->symname);
            else {
                char sym[400];
                conv_symbol_into(sym, sizeof sym, csym(fowner && fowner->name ? fowner->name : dcn), 0, fs);
                bfmt(b, "    call %s\n", sym);
            }
            return 1;
        }
    }
    return 0;
}

/* 内建 asm()/asmVoid() 调用点：每个调用点登记一个合成裸汇编函数，
 * 实参 a0..a5 按 SysV 进 rdi/rsi/rdx/rcx/r8/r9，然后按普通调用发射 */
static struct cg_asm_builtin *cg_asm_builtin_add(const char *code)
{
    struct cg_asm_builtin *e = (struct cg_asm_builtin *)calloc(1, sizeof *e);
    char sym[64];
    snprintf(sym, sizeof sym, "__asm_builtin$%d", g_asm_builtin_seq++);
    if (!e) { g_cg_error = 1; return NULL; }
    e->sym = strdup(sym);
    e->code = strdup(code ? code : "");
    if (!e->sym || !e->code) { g_cg_error = 1; return NULL; }
    if (g_asm_builtins_tail) g_asm_builtins_tail->next = e;
    else g_asm_builtins = e;
    g_asm_builtins_tail = e;
    return e;
}

static void emit_asm_builtin_call(struct buf *b, struct cg_func *f, struct mc_call *c)
{
    struct mc_node *args[6];
    int nargs = 0;
    for (struct mc_node *a = c->args ? c->args->next : NULL; a && nargs < 6; a = a->next)
        args[nargs++] = a;
    const char *raw = (c->args && c->args->kind == MCN_STRING_LIT)
                    ? ((const struct mc_str_lit *)c->args)->text : "\"\"";
    int clen = 0;
    char *code = decode_string(raw, &clen);
    struct cg_asm_builtin *e = cg_asm_builtin_add(code ? code : "");
    free(code);
    int slot[6];
    for (int k = 0; k < nargs; k++) {
        slot[k] = alloc_anon(f, 8);
        const struct mc_type *pt = callee_param_type(f, c, k + 1);
        if (!emit_user_conv(b, f, args[k], pt)) gen_int_expr(b, f, args[k], 8);
        bfmt(b, "    mov [rbp%+d], rax\n", slot[k]);
    }
    static const char *const regs[6] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
    for (int k = 0; k < nargs; k++)
        bfmt(b, "    mov %s, [rbp%+d]\n", regs[k], slot[k]);
    if (e) bfmt(b, "    call %s\n", e->sym);
}

/* 生成表达式，结果在 eax */
static void gen_expr(struct buf *b, struct cg_func *f, const struct mc_node *n)
{
    if (!n) return;
    if (f->depth >= MC_CG_MAX_DEPTH) {
        fprintf(stderr, "codegen error: expression nesting too deep (limit %d)\n", MC_CG_MAX_DEPTH);
        g_cg_error = 1;
        return;
    }
    f->depth++;
    gen_expr_inner(b, f, n);
    f->depth--;
}

static void gen_expr_inner(struct buf *b, struct cg_func *f, const struct mc_node *n)
{
    if (!n) return;
    switch (n->kind) {
        case MCN_INT_LIT: {
            struct mc_int_lit *x = (struct mc_int_lit *)n;
            /* 超出 int32 的立即数用 `mov r64, imm64`（movabs）；32 位 mov 会截断
             * 小的十进制字面量仍用 32 位 mov（写 eax 已把 rax 高 32 位清零） */
            if (x->value > 2147483647LL || x->value < -2147483648LL)
                bfmt(b, "    mov rax, %lld\n", x->value);
            else
                bfmt(b, "    mov eax, %lld\n", x->value);
            break;
        }
        case MCN_FLOAT_LIT: {
            struct mc_float_lit *x = (struct mc_float_lit *)n;
            int l = add_fconst(x->value);
            bfmt(b, "    movsd xmm0, [.LC%d]\n", l);
            break;
        }
        case MCN_STRING_LIT: {
            struct mc_str_lit *x = (struct mc_str_lit *)n;
            int l = add_sconst(x->text);
            bfmt(b, "    lea rax, [.LS%d]\n", l);
            break;
        }
        case MCN_BOOL_LIT: {
            struct mc_ident *x = (struct mc_ident *)n;
            bfmt(b, "    mov eax, %d\n", strcmp(x->name, "true") == 0 ? 1 : 0);
            break;
        }
        case MCN_CHAR_LIT: {
            /* 字符字面量：没有发射码时值取 eax 里的残留数据 */
            struct mc_str_lit *x = (struct mc_str_lit *)n;
            bfmt(b, "    mov eax, %d\n", char_lit_value(x->text));
            break;
        }
        case MCN_NULL_LIT: {
            /* `null` = 空指针 0（没有发射码时取 rax 里的残留数据，
             * 于是 `this.next = null;` 会把上一个表达式的值（甚至栈地址）存进字段，
             * 后续释放该字段即崩溃/破坏栈） */
            braw(b, "    xor eax, eax\n");
            break;
        }
        case MCN_IDENT: {
            struct mc_ident *x = (struct mc_ident *)n;
            struct cg_var *v = find_var(f, x->name);
            if (v) {
                if (v->type_name && (strcmp(v->type_name, "f32") == 0 || strcmp(v->type_name, "f64") == 0))
                    load_var_float(b, v);
                else
                    load_var(b, v);
                break;
            }
            {
                const struct mc_global *gg = global_of_ident(x);
                if (gg) { load_global_value(b, gg); break; }
            }
            /* 裸字段名（规范 7.11）：`text` 即 `this.text` */
            const struct cg_field *bf = bare_field_of(f, x);
            if (bf) {
                struct cg_var *tv = find_var(f, "this");
                bfmt(b, "    mov rax, [rbp%+d]\n", tv->offset);
                if (bf->type_name && (strcmp(bf->type_name, "f32") == 0 || strcmp(bf->type_name, "f64") == 0)) {
                    if (bf->size == 4) bfmt(b, "    movss xmm0, [rax%+d]\n", bf->offset);
                    else bfmt(b, "    movsd xmm0, [rax%+d]\n", bf->offset);
                } else if (bf->size == 1) bfmt(b, "    movzx eax, byte ptr [rax%+d]\n", bf->offset);
                else if (bf->size == 2) bfmt(b, "    movzx eax, word ptr [rax%+d]\n", bf->offset);
                else if (bf->size == 4) bfmt(b, "    mov eax, [rax%+d]\n", bf->offset);
                else bfmt(b, "    mov rax, [rax%+d]\n", bf->offset);
            }
            break;
        }
        case MCN_ASSIGN: {
            struct mc_assign *a = (struct mc_assign *)n;
            /* 复合赋值 `x op= e`（只按 `x = e` 处理时运算符被忽略）：
             * 求左值地址 → 取值 → 与右侧做对应运算 → 存回；结果为新值 */
            /* 复制类型赋值 `b = a;` / `obj.f = a;` / `arr[i] = a;`（规范 10.4）：
             * **逐位拷贝到目标自己的对象**，原值与副本都有效（只把指针赋过去时两者别名）
             * 目标槽位统一按「取左值地址 → 解引用得到对象指针」处理（变量槽/字段槽/元素槽都存指针）
             * 目标尚无对象（0）时先分配一个堆对象（字段/元素的生命周期长于本帧，
             * 用本帧栈对象会悬空 —— 这是 `this.f = new T(...)` 堆分配的原因） */
            if (a->op == OP_ASSIGN) {
                const struct mc_type *lt = expr_type(f, a->l);
                if (lt && lt->tkind == MT_PRIMARY && lt->name && class_is_copy(lt->name)) {
                    const struct mc_type *rt = expr_type(f, a->r);
                    /* RHS 是新建对象（`new T(...)` / 构造调用）：目标按位拷贝到自己的块，
                     * 临时块随后释放（不释放则每次写入泄漏一块） */
                    int fresh = a->r->kind == MCN_NEW ||
                                (a->r->kind == MCN_CALL &&
                                 (call_is_construction(f, (struct mc_call *)a->r) ||
                                  call_returns_fresh_copy((struct mc_call *)a->r)));
                    if (rt && rt->tkind == MT_PRIMARY && rt->name && class_is_copy(rt->name) &&
                        strcmp(rt->name, lt->name) == 0) {
                        int csz = copy_obj_size(lt->name);
                        int tsrc = alloc_anon(f, 8), taddr = alloc_anon(f, 8);
                        gen_expr(b, f, a->r);                       /* rax = 源对象 */
                        bfmt(b, "    mov [rbp%+d], rax\n", tsrc);
                        emit_lvalue_addr(b, f, a->l);               /* rax = &目标槽 */
                        bfmt(b, "    mov [rbp%+d], rax\n", taddr);
                        braw(b, "    mov rax, [rax]\n");
                        braw(b, "    test rax, rax\n");
                        int lhave = new_label();
                        bfmt(b, "    jnz .L%d\n", lhave);
                        bfmt(b, "    mov edi, %d\n", csz);
                        braw(b, "    call __alloc\n");
                        bfmt(b, "    lea rcx, [%s]\n", vt_sym(lt->name));
                        braw(b, "    mov [rax], rcx\n");
                        {
                            const char *ds = drop_sym(lt->name);
                            if (ds) { bfmt(b, "    lea rcx, [%s]\n", ds); braw(b, "    mov [rax+8], rcx\n"); }
                            else braw(b, "    mov qword ptr [rax+8], 0\n");
                        }
                        bfmt(b, "    mov rcx, [rbp%+d]\n", taddr);
                        braw(b, "    mov [rcx], rax\n");
                        bfmt(b, ".L%d:\n", lhave);
                        bfmt(b, "    mov rsi, [rbp%+d]\n", tsrc);
                        bfmt(b, "    mov rdi, [rbp%+d]\n", taddr);
                        braw(b, "    mov rdi, [rdi]\n");
                        emit_byte_copy(b, csz);
                        if (fresh) {
                            bfmt(b, "    mov rdi, [rbp%+d]\n", tsrc);
                            braw(b, "    call __free\n");
                        }
                        break;
                    }
                }
            }
            /* `*p = v`（裸指针写回）：目标地址 = 指针值，宽度 = 被指向类型 */
            if (a->op == OP_ASSIGN && a->l->kind == MCN_UNARY &&
                ((struct mc_unary *)a->l)->op == OP_STAR) {
                const struct mc_type *pt = expr_type(f, ((struct mc_unary *)a->l)->operand);
                const struct mc_type *elt = (pt && pt->tkind == MT_PTR) ? pt->elem : NULL;
                int dw = elt ? type_size(elt) : 4;
                if (elt && type_is_float(elt)) {
                    gen_float_expr(b, f, a->r, dw);
                    gen_expr(b, f, ((struct mc_unary *)a->l)->operand);
                    if (dw == 4) braw(b, "    movss [rax], xmm0\n");
                    else braw(b, "    movsd [rax], xmm0\n");
                } else {
                    gen_int_expr(b, f, a->r, dw >= 8 ? 8 : 4);
                    braw(b, "    push rax\n");
                    gen_expr(b, f, ((struct mc_unary *)a->l)->operand);
                    braw(b, "    mov rcx, rax\n    pop rax\n");
                    if (dw == 1) braw(b, "    mov [rcx], al\n");
                    else if (dw == 2) braw(b, "    mov [rcx], ax\n");
                    else if (dw == 4) braw(b, "    mov [rcx], eax\n");
                    else braw(b, "    mov [rcx], rax\n");
                }
                break;
            }
            if (a->op != OP_ASSIGN) {
                enum mc_punct_op bop = OP_NONE;
                switch (a->op) {
                    case OP_ADD_ASSIGN: bop = OP_PLUS; break;
                    case OP_SUB_ASSIGN: bop = OP_MINUS; break;
                    case OP_MUL_ASSIGN: bop = OP_STAR; break;
                    case OP_DIV_ASSIGN: bop = OP_SLASH; break;
                    case OP_MOD_ASSIGN: bop = OP_PERCENT; break;
                    case OP_AND_ASSIGN: bop = OP_AMP; break;
                    case OP_OR_ASSIGN:  bop = OP_PIPE; break;
                    case OP_XOR_ASSIGN: bop = OP_CARET; break;
                    case OP_SHL_ASSIGN: bop = OP_SHL; break;
                    case OP_SHR_ASSIGN: bop = OP_SHR; break;
                    default: break;
                }
                /* 浮点左值（f32/f64 字段、元素、变量）：用 xmm 走浮点运算，
                 * 按整数加载/存回会错（只处理整数目标时 `c.d += 0.5` 结果错） */
                const struct mc_type *lt0 = expr_type(f, a->l);
                int lfw = float_type_width(lt0);
                if (lfw && bop != OP_NONE &&
                    (bop == OP_PLUS || bop == OP_MINUS || bop == OP_STAR || bop == OP_SLASH)) {
                    const char *sfx = (lfw == 4) ? "ss" : "sd";
                    int swf = emit_lvalue_addr(b, f, a->l);
                    if (swf) {
                        braw(b, "    push rax\n");                       /* [rsp] = &l */
                        bfmt(b, "    mov%s xmm1, [rax]\n", sfx);
                        gen_float_expr(b, f, a->r, lfw);                 /* xmm0 = 右值 */
                        braw(b, "    pop rcx\n");
                        if (bop == OP_PLUS)       bfmt(b, "    add%s xmm1, xmm0\n", sfx);
                        else if (bop == OP_MINUS) bfmt(b, "    sub%s xmm1, xmm0\n", sfx);
                        else if (bop == OP_STAR)  bfmt(b, "    mul%s xmm1, xmm0\n", sfx);
                        else                      bfmt(b, "    div%s xmm1, xmm0\n", sfx);
                        bfmt(b, "    mov%s [rcx], xmm1\n", sfx);
                        bfmt(b, "    mov%s xmm0, xmm1\n", sfx);         /* 表达式值 = 新值 */
                        break;
                    }
                }
                int sw = emit_lvalue_addr(b, f, a->l);
                const struct mc_type *lt = expr_type(f, a->l);
                if (sw && bop != OP_NONE) {
                    int w = (sw >= 8) ? 8 : 4;
                    int uns = int_type_unsigned(lt);
                    int sgn = int_name_is_signed(lt ? lt->name : NULL);
                    const char *R = (w == 8) ? "rax" : "eax";
                    const char *C = (w == 8) ? "rcx" : "ecx";
                    braw(b, "    push rax\n");                  /* [rsp] = &l */
                    if (sw == 1) bfmt(b, "    %s eax, byte ptr [rax]\n", sgn ? "movsx" : "movzx");
                    else if (sw == 2) bfmt(b, "    %s eax, word ptr [rax]\n", sgn ? "movsx" : "movzx");
                    else if (sw == 4) braw(b, "    mov eax, [rax]\n");
                    else braw(b, "    mov rax, [rax]\n");
                    braw(b, "    push rax\n");                  /* [rsp] = 左值 */
                    gen_int_expr(b, f, a->r, w);
                    bfmt(b, "    mov %s, %s\n", C, R);
                    braw(b, "    pop rax\n");
                    emit_int_binop(b, bop, w, uns);
                    braw(b, "    pop rcx\n");
                    if (sw == 1) braw(b, "    mov [rcx], al\n");
                    else if (sw == 2) braw(b, "    mov [rcx], ax\n");
                    else if (sw == 4) braw(b, "    mov [rcx], eax\n");
                    else braw(b, "    mov [rcx], rax\n");
                    break;
                }
                /* 左值不支持地址化（罕见）：退化为普通赋值 */
            }
            /* 目标是否为「拥有类」变量/字段/元素：决定右侧 place 是否当场移出所有权、以及是否标为拥有 */
            struct cg_var *lv = (a->l->kind == MCN_IDENT) ? find_var(f, ((struct mc_ident *)a->l)->name) : NULL;
            const struct mc_global *lglobal = NULL;
            if (a->l->kind == MCN_IDENT && !lv)
                lglobal = global_of_ident((const struct mc_ident *)a->l);
            else if (a->l->kind == MCN_NS_MEMBER) {
                const struct mc_memberx *lm = (const struct mc_memberx *)a->l;
                if (lm->resolved_global && lm->resolved_global->kind == MCN_GLOBAL)
                    lglobal = (const struct mc_global *)lm->resolved_global;
            }
            struct cg_class *lmemc = NULL; struct cg_field *lmemf = NULL;
            if (a->l->kind == MCN_MEMBER) {
                struct mc_memberx *lm = (struct mc_memberx *)a->l;
                const char *lc = expr_class(f, lm->obj);
                lmemc = lc ? find_class(lc) : NULL;
                lmemf = lmemc ? find_field(lmemc, lm->name) : NULL;
            }
            int lhs_owning_cls = 0;
            if (lv) lhs_owning_cls = (lv->needs_dtor || type_is_owned_cls(lv->type));
            else if (lmemf) lhs_owning_cls = (lmemf->type_name && find_class(lmemf->type_name) &&
                                              !class_is_copy(lmemf->type_name));
            else if (a->l->kind == MCN_INDEX) {
                struct mc_index *lx = (struct mc_index *)a->l;
                const struct mc_type *lt = expr_type(f, lx->obj);
                if (lt && lt->tkind == MT_ARRAY && lt->elem)
                    lhs_owning_cls = (type_has_dtor(lt->elem) || type_is_owned_cls(lt->elem));
            }
            /* 目标浮点宽度（f32/f64 隐式转换：整数→浮点、f32↔f64） */
            int lhs_fw = 0;
            if (lv) lhs_fw = float_type_width(lv->type);
            else if (lglobal) lhs_fw = float_type_width(lglobal->type);
            else if (lmemf && lmemf->type_name)
                lhs_fw = (strcmp(lmemf->type_name, "f32") == 0) ? 4 :
                         (strcmp(lmemf->type_name, "f64") == 0) ? 8 : 0;
            else if (a->l->kind == MCN_INDEX) {
                struct mc_index *lx2 = (struct mc_index *)a->l;
                const struct mc_type *lt = expr_type(f, lx2->obj);
                if (lt && lt->tkind == MT_ARRAY && lt->elem && type_is_float(lt->elem))
                    lhs_fw = type_size(lt->elem);
            }
            /* 目标整数宽度（8 字节目标需把窄的右侧按符号性扩展到 64 位） */
            int lhs_iw = 4;
            if (lv) lhs_iw = (lv->size >= 8) ? 8 : 4;
            else if (lglobal) lhs_iw = (lglobal->type && type_size(lglobal->type) >= 8) ? 8 : 4;
            else if (lmemf) lhs_iw = (lmemf->size >= 8) ? 8 : 4;
            else if (a->l->kind == MCN_INDEX) {
                struct mc_index *lx3 = (struct mc_index *)a->l;
                const struct mc_type *lt3 = expr_type(f, lx3->obj);
                if (lt3 && lt3->tkind == MT_ARRAY && lt3->elem && type_size(lt3->elem) >= 8) lhs_iw = 8;
            }
            /* S7：`a = a` / `h.x = h.x`（同一 place）非移动 —— 源槽不清 0、不移动自己
             * （对象字段/局部自赋值会把源清空 → dtor 不跑 + 对象泄漏） */
            int self_assign = 0;
            if (a->l->kind == MCN_IDENT && a->r->kind == MCN_IDENT)
                self_assign = strcmp(((struct mc_ident *)a->l)->name, ((struct mc_ident *)a->r)->name) == 0;
            if (same_member_place(a->l, a->r)) self_assign = 1;
            /* 右侧 place（成员/下标）赋给拥有类目标 → 当场把该位置移出（清掩码位/清槽），避免双重释放或悬空 */
            int rhs_move = !lhs_fw && !self_assign && expr_needs_move_out(f, a->r);
            const struct mc_type *lt_conv = lv ? lv->type : (lglobal ? lglobal->type : (lmemf ? class_field_type(expr_class(f, ((struct mc_memberx *)a->l)->obj), a->l->kind == MCN_MEMBER ? ((struct mc_memberx *)a->l)->name : NULL) : NULL));
            if (a->l->kind == MCN_INDEX) lt_conv = expr_type(f, a->l);
            /* 隐式用户转换（transform/from）的产物是**新对象**，这个标记要参与
             * 字段拥有掩码判定（字段路径漏标 → this.s = "abc" 的 String 泄漏） */
            int rhs_conv = emit_user_conv(b, f, a->r, lt_conv);
            if (rhs_conv) {
                if (a->l->kind == MCN_IDENT && lv && type_is_owned_cls(lv->type)) lv->is_owned_cls = 1;
            }
            else if (lhs_fw) gen_float_expr(b, f, a->r, lhs_fw);   /* 浮点目标：规范化宽度 */
            else if (rhs_move && lhs_owning_cls) emit_move_out_expr(b, f, a->r);
            else gen_int_expr(b, f, a->r, lhs_iw);
            /* S6：给**已拥有**的局部变量重新赋值 → 先销毁旧值（旧值既不析构也不释放：
             * 10 万轮耗尽堆；带析构类的 dtor 不跑）；顺序：右侧先求值（可能引用该变量）→
             * 结果存临时槽 → 销毁旧值 → 取回结果写回；`a = a` 自赋值不算（见 self_assign） */
            int rel_local = 0;
            if (a->op == OP_ASSIGN && a->l->kind == MCN_IDENT && !self_assign && !lhs_fw) {
                struct mc_ident *lid = (struct mc_ident *)a->l;
                struct cg_var *lvv = find_var(f, lid->name);
                if (lvv && var_owns(lvv) && lvv->alive) {
                    rel_local = 1;
                    int sv = alloc_anon(f, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", sv);
                    braw(b, "    sub rsp, 16\n    movsd [rsp], xmm0\n");
                    destroy_var(b, f, lvv);           /* 旧值：~dtor → drop → __free，并置 alive = 0 */
                    braw(b, "    movsd xmm0, [rsp]\n    add rsp, 16\n");
                    bfmt(b, "    mov rax, [rbp%+d]\n", sv);
                }
            }
            if (a->l->kind == MCN_IDENT) {
                struct mc_ident *id = (struct mc_ident *)a->l;
                struct cg_var *v = find_var(f, id->name);
                if (v) {
                    if (v->type_name && (strcmp(v->type_name, "f32") == 0 || strcmp(v->type_name, "f64") == 0))
                        store_var_float(b, v);
                    else
                        store_var(b, v);
                    if (rel_local) v->alive = 1;      /* 重新初始化 → 重新标记存活 */
                    /* Rust 式 move：赋值把右侧所有权的源槽位置 0；接管堆数组/无析构类所有权 */
                    if (a->r->kind == MCN_IDENT && !self_assign) {
                        struct cg_var *src = find_var(f, ((struct mc_ident *)a->r)->name);
                        if (src) {
                            if (v->needs_dtor && src->needs_dtor)
                                null_var(b, src);                 /* 类（带析构）所有权转移 */
                            else if (v->type && v->type->tkind == MT_ARRAY && src->is_arr_owned) {
                                v->is_arr_owned = 1;              /* 本变量接管堆数组 */
                                null_var(b, src);
                            }
                            else if (v->type && v->type->tkind == MT_ARRAY && src->arr_stack_owned) {
                                v->arr_stack_owned = 1;           /* 接管定长栈数组的元素释放 */
                                v->count = src->count;
                                null_var(b, src);
                            }
                            else if (type_is_owned_cls(v->type) && src->is_owned_cls) {
                                v->is_owned_cls = 1;              /* 本变量接管无析构类对象块 */
                                null_var(b, src);
                            }
                        }
                    } else if (v && v->type && v->type->tkind == MT_ARRAY && a->r->kind == MCN_CALL &&
                               call_returns_heap_array((struct mc_call *)a->r)) {
                        v->is_arr_owned = 1;                /* 调用返回堆运行时数组 → 本变量接管块 */
                    } else if (v && expr_yields_ownership(f, a->r) && type_is_owned_cls(v->type) &&
                               a->r->kind != MCN_IDENT) {
                        /* 调用结果 / place 移出 / 三元 / 转换 → 本变量接管对象块（无析构类需标拥有） */
                        v->is_owned_cls = 1;
                    } else if (v && a->r->kind == MCN_NEW) {
                        struct mc_type *nt = (struct mc_type *)((struct mc_new *)a->r)->type;
                        /* `new T[]{…}` 数组字面量：长度由元素个数推出、**总是堆数组**，
                         * 但没有 `size` ⇒ 下面按 `size` 分流的逻辑整段不命中 → `is_arr_owned` 未置位
                         * ⇒ 局部变量退出作用域时**不释放**该块（`--check-leaks` 泄漏 1 块） */
                        if (nt && nt->tkind == MT_ARRAY && ((struct mc_new *)a->r)->lit) {
                            v->is_arr_owned = 1;
                            v->arr_stack_owned = 0;
                        }
                        else if (nt && nt->tkind == MT_ARRAY && nt->size) {
                            if (nt->size->kind == MCN_INT_LIT) {
                                /* new T[字面量]：定长栈数组（元素为拥有类时才需逐元素释放，不释放数组本身） */
                                if (((struct mc_int_lit *)nt->size)->value > 0 && type_element_needs_release(nt)) {
                                    v->arr_stack_owned = 1;
                                    v->is_arr_owned = 0;
                                }
                            } else {
                                v->is_arr_owned = 1;              /* new T[expr] 运行时堆数组 */
                                v->arr_stack_owned = 0;
                            }
                        }
                        else if (nt && type_is_owned_cls(v->type) && nt->tkind == MT_PRIMARY)
                            v->is_owned_cls = 1;                   /* new Foo(...) 无析构类对象块 */
                    }
                } else if (lglobal) {
                    store_global_value(b, lglobal);
                }
            } else if (a->l->kind == MCN_NS_MEMBER) {
                if (lglobal) store_global_value(b, lglobal);
            } else if (a->l->kind == MCN_MEMBER) {
                struct mc_memberx *m = (struct mc_memberx *)a->l;
                const char *cls = expr_class(f, m->obj);
                struct cg_class *c = cls ? find_class(cls) : NULL;
                struct cg_field *fd = c ? find_field(c, m->name) : NULL;
                if (fd) {
                    int isf = (fd->type_name && (strcmp(fd->type_name, "f32") == 0 || strcmp(fd->type_name, "f64") == 0));
                    /* 保存待写入值 → 求对象指针（支持嵌套 / 下标 / 调用结果）→ rcx */
                    if (isf) braw(b, "    sub rsp, 8\n    movsd [rsp], xmm0\n");
                    else braw(b, "    push rax\n");
                    gen_expr(b, f, m->obj);
                    /* 枚举字段是模块级静态单例：非拥有资源，也不被释放 */
                    /* self_assign 已在上面统一算过（同一 place 的自赋值不算移动/覆盖） */
                    int relf = !self_assign &&
                               (fd->is_array ||
                                (fd->type_name && find_class(fd->type_name) && !class_is_enum(fd->type_name)));
                    if (relf) {
                        int objo = alloc_anon(f, 8);
                        bfmt(b, "    mov [rbp%+d], rax\n", objo);
                        emit_release_field_value(b, f, c, fd, objo);
                        bfmt(b, "    mov rcx, [rbp%+d]\n", objo);
                    } else {
                        braw(b, "    mov rcx, rax\n");
                    }
                    if (isf) {
                        braw(b, "    movsd xmm0, [rsp]\n    add rsp, 8\n");
                        if (fd->size == 4) bfmt(b, "    movss [rcx%+d], xmm0\n", fd->offset);
                        else bfmt(b, "    movsd [rcx%+d], xmm0\n", fd->offset);
                    } else {
                        braw(b, "    pop rax\n");
                        switch (fd->size) {
                            case 1: bfmt(b, "    mov [rcx%+d], al\n", fd->offset); break;
                            case 2: bfmt(b, "    mov [rcx%+d], ax\n", fd->offset); break;
                            case 4: bfmt(b, "    mov [rcx%+d], eax\n", fd->offset); break;
                            default: bfmt(b, "    mov [rcx%+d], rax\n", fd->offset); break;
                        }
                        /* 字段拥有掩码：写入「拥有类」字段的值一律视为所有权移交（`new` / 调用结果 / place 移出 /
                         * 从被拥有变量 move）→ 置位；其它（标量/借用式写入）→ 清位
                         * move 进字段时把源槽置 0，避免其作用域退出时重复释放（所有权移交字段） */
                        if (c->has_mask && !self_assign) {   /* 自赋值：掩码位保持原样 */
                            int bit = 1 << fd->idx;
                            const char *ftn = fd->type_name;
                            int is_obj_field = (fd->is_array) ||
                                               (ftn && find_class(ftn) && !class_is_copy(ftn) && !class_is_enum(ftn));
                            struct cg_var *src = NULL;
                            if (is_obj_field && a->r->kind == MCN_IDENT)
                                src = find_var(f, ((struct mc_ident *)a->r)->name);
                            int is_move = (src && var_owns(src));
                            /* 拥有类字段 + 拥有类来源（new / 调用结果 / place 移出）→ 移交所有权 */
                            int is_new_own;
                            if (fd->is_array) {
                                /* **数组字段**只有「新产生的堆数组」才移交所有权：`new T[非常量]` 或
                                 * 返回堆数组的调用；成员/下标/三元/转换都是**视图**，置位会让字段与来源
                                 * 同时拥有同一块 → 别名/双重释放（来源不会被置 0） */
                                is_new_own = 0;
                                if (a->r->kind == MCN_NEW) {
                                    const struct mc_new *nx2 = (const struct mc_new *)a->r;
                                    const struct mc_type *nt2 = (const struct mc_type *)nx2->type;
                                    /* 数组字面量（堆数组，可能含拥有类元素）同样移交所有权 */
                                    is_new_own = nt2 && nt2->tkind == MT_ARRAY &&
                                                 (nx2->lit || (nt2->size && nt2->size->kind != MCN_INT_LIT));
                                } else if (a->r->kind == MCN_CALL) {
                                    is_new_own = call_returns_heap_array((struct mc_call *)a->r);
                                }
                            } else {
                                is_new_own = is_obj_field &&
                                             (a->r->kind == MCN_NEW || a->r->kind == MCN_CALL ||
                                              a->r->kind == MCN_MEMBER || a->r->kind == MCN_INDEX ||
                                              a->r->kind == MCN_TERNARY || a->r->kind == MCN_CAST);
                                /* 隐式用户转换（transform/from）产生的是新对象，
                                 * 与 new / 调用结果同等移交所有权（漏标掩码位 ⇒ 字段退出时泄漏） */
                                if (!is_new_own && rhs_conv) is_new_own = is_obj_field;
                            }
                            if (is_new_own || is_move) {
                                bfmt(b, "    or qword ptr [rcx%+d], %d\n", c->mask_offset, bit);
                            } else {
                                bfmt(b, "    and qword ptr [rcx%+d], %d\n", c->mask_offset, ~bit);
                            }
                            if (is_move) null_var(b, src);
                        }
                    }
                }
            } else if (a->l->kind == MCN_INDEX) {
                struct mc_index *x = (struct mc_index *)a->l;
                /* 元素宽度同读取路径：按集合表达式的静态类型求（`obj.arr[i]` 等固定 4 字节会读错） */
                int esz = 4, isf = 0;
                const struct mc_type *sat = expr_type(f, x->obj);
                if (sat && (sat->tkind == MT_ARRAY || sat->tkind == MT_PTR) && sat->elem) {
                    esz = type_size(sat->elem);
                    isf = type_is_float(sat->elem);
                }
                int siw = expr_int_width(f, x->idx);
                /* 计算 &a[i] 到 rcx（此时 eax/xmm0 已含要写入的值） */
                if (isf) braw(b, "    sub rsp, 8\n    movsd [rsp], xmm0\n");
                else braw(b, "    push rax\n");          /* 保存值 */
                gen_expr(b, f, x->obj);            /* 基址 → rax */
                braw(b, "    push rax\n");          /* 保存基址 */
                gen_int_expr(b, f, x->idx, siw);   /* 下标 */
                braw(b, "    pop rcx\n");          /* rcx = 基址 */
                if (sat && sat->tkind == MT_ARRAY)
                    emit_bounds_check_ex(b, !expr_unsigned(f, x->idx), (int)x->base.loc.line,
                                         static_array_len(sat));
                if (siw == 8) bfmt(b, "    imul rax, rax, %d\n", esz);
                else bfmt(b, "    imul eax, eax, %d\n", esz);
                bfmt(b, "    add rcx, rax\n");     /* rcx = &a[i] */
                /* 覆盖元素：先释放旧元素（拥有类：~dtor → drop 胶水 → __free；复制类：__free）
                 * 没有这一步时每次覆盖泄漏一个元素块；自赋值/同值（`as[0] = as[0]`）跳过，
                 * 会把即将写入的值释放掉 */
                {
                    const struct mc_type *et = (sat && sat->tkind == MT_ARRAY && sat->elem) ? sat->elem : NULL;
                    const char *etk = et ? class_type_name(et) : NULL;
                    int rel_el = et && !isf &&
                                 (type_has_dtor(et) || type_is_owned_cls(et) ||
                                  (etk && find_class(etk) && class_is_copy(etk)));
                    if (rel_el) {
                        int sk = g_seq++;
                        int sa = alloc_anon(f, 8);
                        struct cg_var *ov = add_var(f, "__oldel", 8, NULL, NULL);
                        bfmt(b, "    mov [rbp%+d], rcx\n", sa);
                        braw(b, "    mov rax, [rcx]\n");
                        braw(b, "    test rax, rax\n");
                        bfmt(b, "    jz .Lo%d\n", sk);
                        braw(b, "    cmp rax, [rsp]\n");        /* 与待写入的值相同 → 不释放 */
                        bfmt(b, "    je .Lo%d\n", sk);
                        bfmt(b, "    mov [rbp%+d], rax\n", ov->offset);
                        struct cg_var etmp = {0};
                        etmp.offset = ov->offset;
                        etmp.type = et;
                        etmp.type_name = etk;
                        etmp.needs_dtor = type_has_dtor(et);
                        g_drop_depth++;
                        emit_destroy_var(b, f, &etmp);
                        g_drop_depth--;
                        bfmt(b, ".Lo%d:\n", sk);
                        bfmt(b, "    mov rcx, [rbp%+d]\n", sa);
                    }
                }
                if (isf) {
                    braw(b, "    movsd xmm0, [rsp]\n    add rsp, 8\n");
                    if (esz == 4) bfmt(b, "    movss [rcx], xmm0\n");
                    else bfmt(b, "    movsd [rcx], xmm0\n");
                } else {
                    braw(b, "    pop rax\n");          /* 恢复要写入的值 */
                    switch (esz) {
                        case 1: bfmt(b, "    mov [rcx], al\n"); break;
                        case 2: bfmt(b, "    mov [rcx], ax\n"); break;
                        case 4: bfmt(b, "    mov [rcx], eax\n"); break;
                        default: bfmt(b, "    mov [rcx], rax\n"); break;
                    }
                }
                /* 数组元素赋值的 RHS 是拥有类**变量**：所有权移入元素，源变量槽置 0
                 * 只在 LHS 是变量时 null_var(RHS) 时，`ps[1] = t;` 会让 t 与元素各释放一次
                 * （重复 __free） */
                {
                    const struct mc_type *et2 = (sat && sat->tkind == MT_ARRAY && sat->elem) ? sat->elem : NULL;
                    if (et2 && !isf && a->r->kind == MCN_IDENT &&
                        (type_has_dtor(et2) || type_is_owned_cls(et2))) {
                        struct cg_var *src = find_var(f, ((struct mc_ident *)a->r)->name);
                        if (src && var_owns(src)) null_var(b, src);
                    }
                }
            }
            break;
        }
        case MCN_BINARY: {
            struct mc_binary *x = (struct mc_binary *)n;
            /* 逻辑短路：&& / || 单独处理 */
            if (x->op == OP_AND) {
                int lfalse = new_label();
                int lend = new_label();
                gen_expr(b, f, x->l);
                gen_test_zero(b, f, x->l);
                bfmt(b, "    jz .L%d\n", lfalse);
                gen_expr(b, f, x->r);
                gen_test_zero(b, f, x->r);
                bfmt(b, "    jz .L%d\n", lfalse);
                bfmt(b, "    mov eax, 1\n    jmp .L%d\n", lend);
                bfmt(b, ".L%d:\n    mov eax, 0\n", lfalse);
                bfmt(b, ".L%d:\n", lend);
                break;
            }
            if (x->op == OP_OR) {
                int ltrue = new_label();
                int lend = new_label();
                gen_expr(b, f, x->l);
                gen_test_zero(b, f, x->l);
                bfmt(b, "    jnz .L%d\n", ltrue);
                gen_expr(b, f, x->r);
                gen_test_zero(b, f, x->r);
                bfmt(b, "    jnz .L%d\n", ltrue);
                bfmt(b, "    mov eax, 0\n    jmp .L%d\n", lend);
                bfmt(b, ".L%d:\n    mov eax, 1\n", ltrue);
                bfmt(b, ".L%d:\n", lend);
                break;
            }
            /* 浮点运算：任一操作数为浮点（宽度取较宽者，另一侧隐式转换；整数操作数也隐式转浮点） */
            if (expr_float(f, x->l) || expr_float(f, x->r)) {
                int w = (expr_float_width(f, x->l) == 8 || expr_float_width(f, x->r) == 8) ? 8 : 4;
                const char *s = (w == 4) ? "ss" : "sd";
                gen_float_expr(b, f, x->l, w);   /* xmm0 = l（规范化到宽度 w） */
                /* 左操作数**存栈**，未留在 xmm1：右操作数自身若是浮点运算
                 * （如 `a + b * c`），其码生会用到 xmm1 而当掉左操作数 */
                braw(b, "    sub rsp, 8\n");
                bfmt(b, "    mov%s [rsp], xmm0\n", s);
                gen_float_expr(b, f, x->r, w);   /* xmm0 = r（规范化到宽度 w） */
                bfmt(b, "    mov%s xmm1, [rsp]\n", s);
                braw(b, "    add rsp, 8\n");
                switch (x->op) {
                    case OP_PLUS:  bfmt(b, "    add%s xmm0, xmm1\n", s); break;
                    case OP_MINUS: bfmt(b, "    sub%s xmm1, xmm0\n    mov%s xmm0, xmm1\n", s, s); break;
                    case OP_STAR:  bfmt(b, "    mul%s xmm0, xmm1\n", s); break;
                    case OP_SLASH: bfmt(b, "    div%s xmm1, xmm0\n    mov%s xmm0, xmm1\n", s, s); break;
                    /* IEEE：unordered（NaN）时 UCOMI 置 ZF=CF=PF=1，`setb/setbe/sete` 会假真、
                     * `setne` 会假假；故 `!=` 要或上 PF，其余三个要与非 PF；`seta/setae` 对
                     * unordered 天然为假（CF=1/CF=1,ZF=1）无需掩码 */
                    case OP_LT:  bfmt(b, "    ucomi%s xmm1, xmm0\n    setb al\n    setnp cl\n    and al, cl\n    movzx eax, al\n", s); break;
                    case OP_LE:  bfmt(b, "    ucomi%s xmm1, xmm0\n    setbe al\n    setnp cl\n    and al, cl\n    movzx eax, al\n", s); break;
                    case OP_GT:  bfmt(b, "    ucomi%s xmm1, xmm0\n    seta al\n    movzx eax, al\n", s); break;
                    case OP_GE:  bfmt(b, "    ucomi%s xmm1, xmm0\n    setae al\n    movzx eax, al\n", s); break;
                    case OP_EQ:  bfmt(b, "    ucomi%s xmm1, xmm0\n    sete al\n    setnp cl\n    and al, cl\n    movzx eax, al\n", s); break;
                    case OP_NEQ: bfmt(b, "    ucomi%s xmm1, xmm0\n    setne al\n    setp cl\n    or al, cl\n    movzx eax, al\n", s); break;
                    default: break;
                }
                break;
            }
            /* 整数运算：宽度按操作数静态类型取较宽者（任一为 8 字节 → 64 位形式）
             * 无符号操作数 → 除法/右移/比较用无符号指令 */
            {
                int wl = expr_int_width(f, x->l), wr = expr_int_width(f, x->r);
                int w = expr_binop_width(f, x);
                int ul = expr_unsigned(f, x->l), ur = expr_unsigned(f, x->r);
                /* 裸指针算术（规范 3.3 C 语义）：整数操作数按**元素字节宽度**缩放
                 * `p - q` 结果为元素个数差 */
                const struct mc_type *plt = expr_type(f, x->l), *prt = expr_type(f, x->r);
                int lptr = plt && (plt->tkind == MT_PTR || plt->tkind == MT_ARRAY);
                int rptr = prt && (prt->tkind == MT_PTR || prt->tkind == MT_ARRAY);
                int pscale = lptr ? agg_elem_size(plt) : (rptr ? agg_elem_size(prt) : 0);
                if (pscale <= 0) pscale = 1;
                int both_ptr = lptr && rptr;
                int uns;
                if (x->op == OP_SHL || x->op == OP_SHR)
                    uns = ul;                                  /* 移位：由被移位值的符号性决定 */
                else if (wl > wr) uns = ul;                    /* C 风格：较宽操作数的符号性胜出 */
                else if (wr > wl) uns = ur;
                else uns = ul || ur;                           /* 同宽：任一无符号即无符号运算 */
                /* 枚举 ↔ 整数的比较按**整数**进行（规范 04:367 / 05:949）
                 * 枚举常量的表示是单例指针，直接比会成「指针 vs 整数」；而单例里
                 * **不存**值（载荷槽为 0），故只对**裸的 `Enum.Const`** 发 sema 解析出的
                 * ival 立即数；其余形状（枚举变量 / `*p` / 枚举↔枚举）**一律不动**，
                 * 以免影响 `enum_addr` 依赖的路径 */
                /* 两侧都要**准确**识别枚举（只转换常量一侧会不对称，
                 * 例如 `*p != Tok.C` 会变成「指针 vs 整数」→ 回归 enum_addr） */
                int l_enum = is_enum_expr(f, x->l);
                int r_enum = is_enum_expr(f, x->r);
                int is_cmp = (x->op == OP_EQ || x->op == OP_NEQ || x->op == OP_LT ||
                              x->op == OP_LE || x->op == OP_GT || x->op == OP_GE);
                const char *A = (w == 8) ? "rax" : "eax";
                /* 只在**非枚举侧是整数字面量**时才转换：`Color.Red != 1` ✓
                 * 而 `*p != Tok.C`（对侧是枚举变量的存储读，`expr_type` 会报成
                 * s32）**保持不变**；单边转换会成「指针 vs 整数」→ 回归 enum_addr
                 * 通用的「枚举变量 vs 整数」仍按指针语义（已知局限，见 known-issues） */
                int lit_l = x->l && (x->l->kind == MCN_INT_LIT || x->l->kind == MCN_CHAR_LIT ||
                                     x->l->kind == MCN_BOOL_LIT);
                int lit_r = x->r && (x->r->kind == MCN_INT_LIT || x->r->kind == MCN_CHAR_LIT ||
                                     x->r->kind == MCN_BOOL_LIT);
                int lok = 0, rok = 0;
                long long lv = (is_cmp && l_enum && !r_enum && lit_r) ? enum_const_ival(x->l, &lok) : 0;
                long long rv = (is_cmp && r_enum && !l_enum && lit_l) ? enum_const_ival(x->r, &rok) : 0;
                /* 枚举变量 / `*p`：值即单例指针 → 读单例的 [8]（单例携带 ival）取整数值 */
                int lload = is_cmp && l_enum && !r_enum && lit_r && !lok;
                int rload = is_cmp && r_enum && !l_enum && lit_l && !rok;
                const char *ecls = l_enum ? expr_class(f, x->l) : (r_enum ? expr_class(f, x->r) : NULL);
                int evoff = enum_value_offset(ecls);
                if (lok) bfmt(b, "    mov %s, %lld\n", A, lv);
                else { gen_int_expr(b, f, x->l, w);
                       if (lload) bfmt(b, "    mov rax, [rax+%d]\n", evoff); }
                braw(b, "    push rax\n");                       /* 左操作数 */
                if (rok) bfmt(b, "    mov %s, %lld\n", A, rv);
                else { gen_int_expr(b, f, x->r, w);
                       if (rload) bfmt(b, "    mov rax, [rax+%d]\n", evoff); }
                if (w == 8) braw(b, "    mov rcx, rax\n");
                else braw(b, "    mov ecx, eax\n");              /* 右操作数 → rcx */
                braw(b, "    pop rax\n");                        /* 左操作数 → rax */
                if (lptr && !rptr && (x->op == OP_PLUS || x->op == OP_MINUS) && pscale != 1)
                    bfmt(b, "    imul rcx, rcx, %d\n", pscale);  /* 指针在左：缩放右操作数 */
                else if (rptr && !lptr && x->op == OP_PLUS && pscale != 1)
                    bfmt(b, "    imul rax, rax, %d\n", pscale);  /* n + p：缩放左操作数 */
                emit_int_binop(b, x->op, w, uns);
                if (both_ptr && x->op == OP_MINUS && pscale != 1) {
                    /* 指针相减 → 元素个数差 */
                    braw(b, "    cqo\n");
                    bfmt(b, "    mov rcx, %d\n", pscale);
                    braw(b, "    idiv rcx\n");
                }
            }
            break;
        }
        case MCN_CAST: {
            struct mc_cast *c = (struct mc_cast *)n;
            /* 显式转换写法 `(T)x` 与隐式转换同义：优先尝试 transform / from */
            if (emit_user_conv(b, f, c->operand, c->type)) break;
            const char *dst = class_type_name(c->type);
            int srcf = expr_float(f, c->operand);
            if (dst && (strcmp(dst, "f32") == 0 || strcmp(dst, "f64") == 0)) {
                /* 目标为浮点 */
                if (srcf) {
                    int sw = expr_float_width(f, c->operand);
                    gen_expr(b, f, c->operand);
                    if (sw == 4 && strcmp(dst, "f64") == 0) braw(b, "    cvtss2sd xmm0, xmm0\n");
                    else if (sw == 8 && strcmp(dst, "f32") == 0) braw(b, "    cvtsd2ss xmm0, xmm0\n");
                } else {
                    int sw = expr_int_width(f, c->operand);
                    int iuns = expr_unsigned(f, c->operand);
                    gen_int_expr(b, f, c->operand, sw);   /* 规范化到源宽度（64 位来源用 rax） */
                    emit_int_to_float_reg(b, sw, iuns, strcmp(dst, "f64") == 0 ? 8 : 4);
                }
            } else if (dst && srcf) {
                /* 浮点 → 整数（宽度/符号性决定转换序列，见 emit_float_to_int_reg） */
                int sw = expr_float_width(f, c->operand);
                int dw = int_type_width(c->type);
                int duns = int_type_unsigned(c->type);
                gen_expr(b, f, c->operand);
                emit_float_to_int_reg(b, sw, dw, duns);
            } else if (dst) {
                /* 整数 → 整数：按目标宽度规范化（宽→窄取低位；窄→宽按源符号性扩展） */
                int dw = int_type_width(c->type);
                gen_int_expr(b, f, c->operand, dw >= 8 ? 8 : 4);
            } else {
                const struct mc_type *st = expr_type(f, c->operand);
                int src_int = st && st->tkind == MT_PRIMARY && st->name &&
                              strcmp(st->name, "null") != 0 && int_type_width(st) > 0 &&
                              !expr_float(f, c->operand);
                if (c->type && c->type->tkind == MT_PTR && src_int)
                    gen_int_expr(b, f, c->operand, 8);   /* 整数 → 指针：按源符号性扩展到 64 位 */
                else
                    gen_expr(b, f, c->operand);
            }
            /* 运行期向下转换检查：目标为类引用 `(B&)` / 接口引用 `(I&)` 时，
             * 对象虚表是 is-a 目标（`__exc_matches`，与 catch 同一判定）；失败 exit 71
             * 目标静态类型与源相同、或源非类值（null/裸指针/数组）时跳过 */
            {
                const struct mc_type *cel = c->type;
                if (cel && (cel->tkind == MT_REF)) cel = cel->elem;
                else if (cel && cel->tkind != MT_PRIMARY) cel = NULL;
                int dst_cls_like = cel && cel->tkind == MT_PRIMARY && cel->resolved &&
                                   cel->resolved->ckind != MCK_ENUM;
                const char *src_cls = expr_class(f, c->operand);
                if (dst_cls_like && src_cls && src_cls[0]) {
                    const char *tkey = class_type_name(cel);
                    if (!tkey) tkey = cel->name;
                    if (tkey && strcmp(tkey, src_cls) != 0 && find_class(tkey)) {
                        int lok = new_label();
                        int toff = alloc_anon(f, 8);
                        bfmt(b, "    mov [rbp%+d], rax\n", toff);
                        braw(b, "    test rax, rax\n");
                        bfmt(b, "    jz .L%d\n", lok);
                        braw(b, "    mov rdi, rax\n");
                        bfmt(b, "    lea rsi, [%s]\n", vt_sym(tkey));
                        braw(b, "    call __exc_matches\n");
                        braw(b, "    test eax, eax\n");
                        bfmt(b, "    jnz .L%d\n", lok);
                        bfmt(b, "    mov r8d, %d\n", (int)c->base.loc.line);
                        braw(b, "    call __cast_fail\n");   /* 不返回 */
                        bfmt(b, ".L%d:\n", lok);
                        bfmt(b, "    mov rax, [rbp%+d]\n", toff);
                    }
                }
            }
            break;
        }
        case MCN_CALL: {
            struct mc_call *c = (struct mc_call *)n;
            /* 编译器内建 asm()/asmVoid()：合成局部裸汇编函数并按普通调用发射 */
            if (c->resolved_decl && c->resolved_decl->kind == MCN_METHOD &&
                ((const struct mc_member *)c->resolved_decl)->is_builtin_asm) {
                emit_asm_builtin_call(b, f, c);
                break;
            }
            /* `sys::write` / `sys::read` 内建：Linux host 调试 I/O（write(2)/read(2) 系统调用）
             * 「Linux 简单标准库」底层原语；Tenon 目标将由平台库替代 */
            if (c->resolved_decl && c->resolved_decl->kind == MCN_METHOD) {
                const struct mc_member *bm = (const struct mc_member *)c->resolved_decl;
                if (bm->symname && target_tenon() &&
                    (strcmp(bm->symname, "__sys_write") == 0 || strcmp(bm->symname, "__sys_read") == 0)) {
                    /* ---- Tenon 目标：把 sys::write/read 映射到 Tenon 系统调用 ----
                     *
                     * Tenon **没有 fd**，输出接口是 SYS_MORTISE_WRITE(11)：参数只有**一个**
                     * NUL 结尾字符串指针（内核把它同时写到 framebuffer 终端与串口）
                     * 输入是 SYS_MORTISE_READ(10)：(buf, max) → 字节数
                     *
                     * 调用点传的是带**长度头**的 char[]（stdlib 的 print/println 都这样用），
                     * 而系统调用要 NUL 结尾 ⇒ 先看长度头指向的末字节是否为 '\0'：
                     * 是就直接传（字符串字面量、以及按 NUL 填充过的缓冲都命中，零拷贝）
                     * 非就拷到运行时栈缓冲里补 '\0'（有上限，超出截断）
                     *
                     * 返回值约定与宿主一致：写入返回字节数（Tenon 的 mortise_write 无返回值 ⇒
                     * 返回请求长度）、读取返回内核给的字节数 */
                    int is_read = strcmp(bm->symname, "__sys_read") == 0;
                    struct mc_node *a1 = c->args;
                    struct mc_node *a2 = a1 ? a1->next : NULL;
                    struct mc_node *a3 = a2 ? a2->next : NULL;
                    int boff = alloc_anon(f, 8);
                    gen_expr(b, f, a2);                           /* data 基址 → rax */
                    bfmt(b, "    mov [rbp%+d], rax\n", boff);
                    if (is_read) {
                        /* SYS_MORTISE_READ(buf, max)：读取到 a2 缓冲，返回字节数 */
                        if (a3) gen_int_expr(b, f, a3, 8);
                        else { bfmt(b, "    mov rsi, [rbp%+d]\n", boff); braw(b, "    mov eax, [rsi-8]\n"); }
                        braw(b, "    mov rsi, rax\n");
                        bfmt(b, "    mov rdi, [rbp%+d]\n", boff);
                        braw(b, "    mov eax, 10\n");            /* SYS_MORTISE_READ */
                        braw(b, "    syscall\n");
                        break;
                    }
                    /* 写入：需要 NUL 结尾的字符串；rax = 长度 */
                    if (a3) gen_int_expr(b, f, a3, 8);
                    else { bfmt(b, "    mov rsi, [rbp%+d]\n", boff); braw(b, "    mov eax, [rsi-8]\n"); }
                    int twlab = new_label();
                    bfmt(b, "    mov rcx, [rbp%+d]\n", boff);       /* rcx = 基址 */
                    braw(b, "    mov r8, rax\n");                 /* r8  = 请求长度（返回给调用方） */
                    /* 常见情况：长度头指向的末字节已是 NUL ⇒ 原地传，零拷贝 */
                    braw(b, "    lea rdx, [rcx + rax]\n");
                    braw(b, "    cmp byte ptr [rdx], 0\n");
                    bfmt(b, "    je .Ltw_direct_%d\n", twlab);
/* 非绝对路径拷到栈上 512 字节缓冲补 NUL（超出截断到 511） */
                    braw(b, "    cmp rax, 511\n");
                    bfmt(b, "    jbe .Ltw_len_ok_%d\n", twlab);
                    braw(b, "    mov eax, 511\n");
                    braw(b, "    mov r8, rax\n");
                    bfmt(b, ".Ltw_len_ok_%d:\n", twlab);
                    braw(b, "    sub rsp, 512\n");
                    braw(b, "    xor edx, edx\n");
                    bfmt(b, ".Ltw_copy_%d:\n", twlab);
                    braw(b, "    cmp rdx, rax\n");
                    bfmt(b, "    jae .Ltw_copied_%d\n", twlab);
                    braw(b, "    mov r9b, [rcx + rdx]\n");
                    braw(b, "    mov [rsp + rdx], r9b\n");
                    braw(b, "    add rdx, 1\n");
                    bfmt(b, "    jmp .Ltw_copy_%d\n", twlab);
                    bfmt(b, ".Ltw_copied_%d:\n", twlab);
                    braw(b, "    mov byte ptr [rsp + rax], 0\n");
                    braw(b, "    mov rdi, rsp\n");
                    braw(b, "    mov eax, 11\n");               /* SYS_MORTISE_WRITE */
                    braw(b, "    syscall\n");
                    braw(b, "    add rsp, 512\n");
                    braw(b, "    mov rax, r8\n");
                    bfmt(b, "    jmp .Ltw_done_%d\n", twlab);
                    bfmt(b, ".Ltw_direct_%d:\n", twlab);
                    braw(b, "    mov rdi, rcx\n");
                    braw(b, "    mov eax, 11\n");               /* SYS_MORTISE_WRITE */
                    braw(b, "    syscall\n");
                    braw(b, "    mov rax, r8\n");
                    bfmt(b, ".Ltw_done_%d:\n", twlab);
                    break;
                }
                if (bm->symname && (strcmp(bm->symname, "__sys_write") == 0 ||
                                    strcmp(bm->symname, "__sys_read") == 0)) {
                    int is_read = strcmp(bm->symname, "__sys_read") == 0;
                    struct mc_node *a1 = c->args;
                    struct mc_node *a2 = a1 ? a1->next : NULL;
                    struct mc_node *a3 = a2 ? a2->next : NULL;
                    int fdoff = alloc_anon(f, 8), boff = alloc_anon(f, 8);
                    gen_int_expr(b, f, a1, 4);                    /* fd → eax */
                    bfmt(b, "    mov [rbp%+d], rax\n", fdoff);
                    gen_expr(b, f, a2);                           /* data 基址 → rax */
                    bfmt(b, "    mov [rbp%+d], rax\n", boff);
                    if (a3) {                                     /* 显式长度 */
                        gen_int_expr(b, f, a3, 8);
                        braw(b, "    mov edx, eax\n");
                        bfmt(b, "    mov rsi, [rbp%+d]\n", boff);
                    } else {                                      /* 缺省长度 = 数组头 [base-8] */
                        bfmt(b, "    mov rsi, [rbp%+d]\n", boff);
                        braw(b, "    mov edx, [rsi-8]\n");
                    }
                    bfmt(b, "    mov edi, [rbp%+d]\n", fdoff);
                    if (is_read) braw(b, "    xor eax, eax\n");
                    else braw(b, "    mov eax, 1\n");
                    braw(b, "    syscall\n");
                    break;
                }
                /* 缓冲输出：sys::out(data[, n]) 写进运行时 64 KiB 缓冲（满则先 flush） */
                if (bm->symname && strcmp(bm->symname, "__sys_out") == 0) {
                    struct mc_node *a1 = c->args;
                    struct mc_node *a2 = a1 ? a1->next : NULL;
                    int boff = alloc_anon(f, 8);
                    gen_expr(b, f, a1);                           /* data 基址 → rax */
                    bfmt(b, "    mov [rbp%+d], rax\n", boff);
                    if (a2) {
                        gen_int_expr(b, f, a2, 8);
                        braw(b, "    mov rsi, rax\n");
                    } else {
                        braw(b, "    mov rsi, [rax-8]\n");        /* 数组头里的长度 */
                    }
                    bfmt(b, "    mov rdi, [rbp%+d]\n", boff);
                    braw(b, "    call __sys_out\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_flush") == 0) {
                    braw(b, "    call __sys_flush\n");
                    braw(b, "    xor eax, eax\n");
                    break;
                }
                /* `memory::ptr(addr)`：整数地址 → 裸指针，**零成本**（值原样用）
                 * 见 sema.c 的同名分支：规范 §3.8 只允许指针→整数，而 Tenon 的 SYS_SHM_MAP
                 * 返回的是地址，没有这条原语就无法构造可写的字节/字视图 */
                if (bm->symname && strcmp(bm->symname, "__mem_ptr") == 0) {
                    gen_expr(b, f, c->args);   /* 地址表达式的结果就在 rax */
                    break;
                }

                /* `sys::invoke(nr, a1..a6)`：裸系统调用，Tenon 平台库的唯一通道
                 *
                 * SysV x86_64 syscall ABI（Linux 与 Tenon 相同）：nr=rax、a1..a6=rdi/rsi/rdx/r10/r8/r9、
                 * 返回 rax、破坏 rcx/r11；7 个实参先全部算到栈槽，再按寄存器装载 ——
                 * 后算的实参会把先算结果占用的寄存器冲掉（实参里可能有函数调用） */
                if (bm->symname && strcmp(bm->symname, "__sys_invoke") == 0) {
                    struct mc_node *a[7] = {NULL, NULL, NULL, NULL, NULL, NULL, NULL};
                    int an = 0;
                    for (struct mc_node *x = c->args; x && an < 7; x = x->next) a[an++] = x;
                    int off[7];
                    for (int k = 0; k < 7; k++) {
                        off[k] = alloc_anon(f, 8);
                        if (a[k]) gen_expr(b, f, a[k]);
                        else braw(b, "    xor eax, eax\n");
                        bfmt(b, "    mov [rbp%+d], rax\n", off[k]);
                    }
                    if (target_windows() && a[0] && a[0]->kind == MCN_INT_LIT &&
                        ((const struct mc_int_lit *)a[0])->value == 228) {
                        /* Windows：clock_gettime(228) 直发的号没有等价物；按 clockid 走 Win32 时刻源
                         * （rdi = clockid、rsi = [秒, 纳秒]），返回值语义同 Linux：成功 0 */
                        bfmt(b, "    mov rdi, [rbp%+d]\n", off[1]);
                        bfmt(b, "    mov rsi, [rbp%+d]\n", off[2]);
                        braw(b, "    call __win_clock_gettime\n");
                        braw(b, "    xor eax, eax\n");
                        break;
                    }
                    bfmt(b, "    mov rax, [rbp%+d]\n", off[0]);   /* nr */
                    bfmt(b, "    mov rdi, [rbp%+d]\n", off[1]);
                    bfmt(b, "    mov rsi, [rbp%+d]\n", off[2]);
                    bfmt(b, "    mov rdx, [rbp%+d]\n", off[3]);
                    bfmt(b, "    mov r10, [rbp%+d]\n", off[4]);
                    bfmt(b, "    mov r8,  [rbp%+d]\n", off[5]);
                    bfmt(b, "    mov r9,  [rbp%+d]\n", off[6]);
                    braw(b, "    syscall\n");
                    break;
                }

                /* 文件原语：open(2) / close(3) */
                if (bm->symname && strcmp(bm->symname, "__sys_open") == 0) {
                    struct mc_node *a1 = c->args;
                    struct mc_node *a2 = a1 ? a1->next : NULL;
                    int poff = alloc_anon(f, 8);
                    gen_expr(b, f, a1);                          /* path 基址 → rax */
                    bfmt(b, "    mov [rbp%+d], rax\n", poff);
                    gen_int_expr(b, f, a2, 4);                   /* flags → eax */
                    braw(b, "    mov esi, eax\n");
                    bfmt(b, "    mov rdi, [rbp%+d]\n", poff);
                    braw(b, "    mov edx, 420\n");                 /* mode 0644：O_CREAT 时生效（0 会建出 000 文件） */
                    braw(b, "    mov eax, 2\n");
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_unlink") == 0) {
                    struct mc_node *a1 = c->args;
                    gen_expr(b, f, a1);                          /* path 基址 → rax */
                    braw(b, "    mov rdi, rax\n");
                    braw(b, "    mov eax, 87\n");               /* unlink(2) */
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_rename") == 0) {
                    struct mc_node *a1 = c->args;
                    struct mc_node *a2 = a1 ? a1->next : NULL;
                    int boff = alloc_anon(f, 8);
                    gen_expr(b, f, a1);
                    bfmt(b, "    mov [rbp%+d], rax\n", boff);
                    gen_expr(b, f, a2);
                    braw(b, "    mov rsi, rax\n");
                    bfmt(b, "    mov rdi, [rbp%+d]\n", boff);
                    braw(b, "    mov eax, 82\n");               /* rename(2) */
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_mkdir") == 0) {
                    struct mc_node *a1 = c->args;
                    struct mc_node *a2 = a1 ? a1->next : NULL;
                    int poff = alloc_anon(f, 8);
                    gen_expr(b, f, a1);
                    bfmt(b, "    mov [rbp%+d], rax\n", poff);
                    gen_int_expr(b, f, a2, 4);                   /* mode */
                    braw(b, "    mov esi, eax\n");
                    bfmt(b, "    mov rdi, [rbp%+d]\n", poff);
                    braw(b, "    mov eax, 83\n");                /* mkdir(2) */
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_rmdir") == 0) {
                    struct mc_node *a1 = c->args;
                    gen_expr(b, f, a1);
                    braw(b, "    mov rdi, rax\n");
                    braw(b, "    mov eax, 84\n");                /* rmdir(2) */
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_getdents") == 0) {
                    struct mc_node *a1 = c->args;
                    struct mc_node *a2 = a1 ? a1->next : NULL;
                    int fdoff = alloc_anon(f, 8), boff = alloc_anon(f, 8);
                    gen_int_expr(b, f, a1, 4);
                    bfmt(b, "    mov [rbp%+d], rax\n", fdoff);
                    gen_expr(b, f, a2);
                    bfmt(b, "    mov [rbp%+d], rax\n", boff);
                    braw(b, "    mov rsi, rax\n");
                    braw(b, "    mov edx, [rsi-8]\n");           /* 缓冲区长度 = 数组头 */
                    bfmt(b, "    mov edi, [rbp%+d]\n", fdoff);
                    braw(b, "    mov eax, 217\n");               /* getdents64(2) */
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_lseek") == 0) {
                    struct mc_node *a1 = c->args;
                    struct mc_node *a2 = a1 ? a1->next : NULL;
                    struct mc_node *a3 = a2 ? a2->next : NULL;
                    int fdoff = alloc_anon(f, 8);
                    gen_int_expr(b, f, a1, 4);
                    bfmt(b, "    mov [rbp%+d], rax\n", fdoff);
                    gen_int_expr(b, f, a2, 8);
                    braw(b, "    mov rsi, rax\n");
                    gen_int_expr(b, f, a3, 4);
                    braw(b, "    mov edx, eax\n");
                    bfmt(b, "    mov edi, [rbp%+d]\n", fdoff);
                    braw(b, "    mov eax, 8\n");                /* lseek(2) */
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_close") == 0) {
                    struct mc_node *a1 = c->args;
                    gen_int_expr(b, f, a1, 4);
                    braw(b, "    mov edi, eax\n");
                    braw(b, "    mov eax, 3\n");
                    braw(b, "    syscall\n");
                    break;
                }
                /* Linux 宿主调试原语：getpid(39) / clock_gettime(228) / nanosleep(35) */
                if (bm->symname && strcmp(bm->symname, "__sys_getenv") == 0) {
                    struct mc_node *a1 = c->args;
                    gen_expr(b, f, a1);                          /* name 基址 → rax */
                    braw(b, "    mov rdi, rax\n");
                    braw(b, "    mov rsi, [rax - 8]\n");         /* 名字长度（数组头） */
                    braw(b, "    call __getenv\n");
                    break;
                }
                /* 原子操作：单条 `lock` 前缀指令，无需库/运行时支持
                 * 约定：rdi = 目标地址（整数指针），rsi/rdx = 操作数；返回旧值或成功标志
                 * 用 `lock xadd` 拿旧值、`lock cmpxchg` 做 CAS、`mfence` 做全屏障
                 * 4 字节与 8 字节按**指针元素类型**分流（`s32*` → 32 位操作） */
                /* 线程原语：`spawnThread(f)` 的 `f` 是函数名实参，
                 * 直接编成 `lea rdi, [rip + <f 符号>]` */
                if (bm->symname && strcmp(bm->symname, "__sys_spawn_thread") == 0) {
                    struct mc_node *fa = c->args;
                    const char *fsym = NULL;
                    if (fa && fa->kind == MCN_IDENT) {
                        const char *fname = ((struct mc_ident *)fa)->name;
                        for (const struct mc_node *tn = g_root; tn; tn = tn->next) {
                            if (tn->kind == MCN_METHOD) {
                                const struct mc_member *mm = (const struct mc_member *)tn;
                                if (mm->name && strcmp(mm->name, fname) == 0 && mm->body) {
                                    fsym = mm->symname ? mm->symname : mm->name;
                                    break;
                                }
                            }
                        }
                        if (!fsym) fsym = fname;
                    }
                    if (fsym) bfmt(b, "    lea rdi, [rip + %s]\n", fsym);
                    else braw(b, "    xor edi, edi\n");
                    braw(b, "    call __thread_spawn\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_join_thread") == 0) {
                    struct mc_node *ta = c->args;
                    if (ta) gen_expr(b, f, ta);
                    braw(b, "    mov rdi, rax\n");
                    braw(b, "    call __thread_join\n");
                    break;
                }
                /* 动态线程原语：
                 *   sys::spawnThreadArg(entry, arg) -> usize
                 *   sys::joinThreadArg(handle) -> s32
                 * sema 已把入口约束为唯一的 1 形参顶层函数（c->resolved_decl 为合成成员，
                 * symname = __sys_spawn_thread_arg / __sys_join_thread_arg） */
                if (bm->symname && strcmp(bm->symname, "__sys_spawn_thread_arg") == 0) {
                    struct mc_node *fa = c->args;
                    struct mc_node *aa = fa ? fa->next : NULL;
                    const char *fsym = NULL;
                    if (fa && fa->kind == MCN_IDENT) {
                        const char *fname = ((struct mc_ident *)fa)->name;
                        /* 顶层函数声明按名找（sema 保证唯一且有 body）；符号走 symname（重载也正确） */
                        for (const struct mc_node *tn = g_root; tn; tn = tn->next) {
                            if (tn->kind != MCN_METHOD) continue;
                            const struct mc_member *mm = (const struct mc_member *)tn;
                            if (mm->name && strcmp(mm->name, fname) == 0 && mm->body) {
                                fsym = mm->symname ? mm->symname : mm->name;
                                break;
                            }
                        }
                        if (!fsym) fsym = fname;
                    }
                    /* 依次求值 arg（对象指针）与可选 stackSize（0=OS 默认），
                     * 全部落到临时槽后再装寄存器：rdi=entry, rsi=arg, rdx=stackSize */
                    struct mc_node *sa = aa ? aa->next : NULL;
                    int sl_arg = alloc_anon(f, 8);
                    int sl_size = alloc_anon(f, 8);
                    if (aa) gen_expr(b, f, aa);
                    else braw(b, "    xor eax, eax\n");
                    bfmt(b, "    mov [rbp%+d], rax\n", sl_arg);
                    if (sa) gen_expr(b, f, sa);
                    else braw(b, "    xor eax, eax\n");
                    bfmt(b, "    mov [rbp%+d], rax\n", sl_size);
                    bfmt(b, "    mov rsi, [rbp%+d]\n", sl_arg);
                    bfmt(b, "    mov rdx, [rbp%+d]\n", sl_size);
                    if (fsym) bfmt(b, "    lea rdi, [rip + %s]\n", fsym);
                    else braw(b, "    xor edi, edi\n");
                    braw(b, "    call __thread_spawn_arg\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__co_create") == 0) {
                    struct mc_node *fa = c->args;
                    struct mc_node *aa = fa ? fa->next : NULL;
                    const char *fsym = NULL;
                    if (fa && fa->kind == MCN_IDENT) {
                        const char *fname = ((struct mc_ident *)fa)->name;
                        for (const struct mc_node *tn = g_root; tn; tn = tn->next) {
                            if (tn->kind != MCN_METHOD) continue;
                            const struct mc_member *mm = (const struct mc_member *)tn;
                            if (mm->name && strcmp(mm->name, fname) == 0 && mm->body) {
                                fsym = mm->symname ? mm->symname : mm->name;
                                break;
                            }
                        }
                        if (!fsym) fsym = fname;
                    }
                    struct mc_node *sa = aa ? aa->next : NULL;
                    int sl_arg = alloc_anon(f, 8);
                    int sl_size = alloc_anon(f, 8);
                    if (aa) gen_expr(b, f, aa);
                    else braw(b, "    xor eax, eax\n");
                    bfmt(b, "    mov [rbp%+d], rax\n", sl_arg);
                    if (sa) gen_expr(b, f, sa);
                    else braw(b, "    xor eax, eax\n");
                    bfmt(b, "    mov [rbp%+d], rax\n", sl_size);
                    bfmt(b, "    mov rsi, [rbp%+d]\n", sl_arg);
                    bfmt(b, "    mov rdx, [rbp%+d]\n", sl_size);
                    if (fsym) bfmt(b, "    lea rdi, [rip + %s]\n", fsym);
                    else braw(b, "    xor edi, edi\n");
                    braw(b, "    call __co_create\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__co_resume") == 0) {
                    struct mc_node *ha = c->args;
                    if (ha) gen_expr(b, f, ha);
                    else braw(b, "    xor eax, eax\n");
                    braw(b, "    mov rdi, rax\n");
                    braw(b, "    call __co_resume\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__co_yield") == 0) {
                    braw(b, "    call __co_yield\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__co_free") == 0) {
                    struct mc_node *ha = c->args;
                    if (ha) gen_expr(b, f, ha);
                    else braw(b, "    xor eax, eax\n");
                    braw(b, "    mov rdi, rax\n");
                    braw(b, "    call __co_free\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_join_thread_arg") == 0) {
                    struct mc_node *ha = c->args;
                    if (ha) gen_expr(b, f, ha);
                    braw(b, "    mov rdi, rax\n");
                    braw(b, "    call __thread_join_arg\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_thread_yield") == 0) {
                    braw(b, "    call __thread_yield\n");
                    break;
                }
                /* futex：标准库 Condvar 用；rdi=地址, rsi=op(0 wait/1 wake)
                 * rdx=值, r10=timeout(NULL)；返回值放 eax */
                /* futex 带超时：rdi=地址, rsi=0(FUTEX_WAIT), rdx=期望值,
                 * r10=timespec 指针（ms <= 0 传 NULL = 永久等待）；返回 0 或被唤醒/-ETIMEDOUT */
                if (bm->symname && strcmp(bm->symname, "__sys_futex_wait_timeout") == 0) {
                    struct mc_node *fa = c->args, *va = fa ? fa->next : NULL;
                    struct mc_node *ma = va ? va->next : NULL;
                    int s_addr = alloc_anon(f, 8);
                    int s_val = alloc_anon(f, 8);
                    int s_ms = alloc_anon(f, 8);
                    if (fa) gen_expr(b, f, fa);
                    bfmt(b, "    mov [rbp%+d], rax\n", s_addr);
                    if (va) gen_expr(b, f, va);
                    bfmt(b, "    mov [rbp%+d], rax\n", s_val);
                    if (ma) gen_expr(b, f, ma);
                    bfmt(b, "    mov [rbp%+d], rax\n", s_ms);
                    int lnull = new_label(), lready = new_label();
                    braw(b, "    sub rsp, 16\n");
                    bfmt(b, "    mov eax, dword ptr [rbp%+d]\n", s_ms);
                    braw(b, "    test eax, eax\n");
                    bfmt(b, "    jle .L%d\n", lnull);
                    braw(b, "    mov ecx, 1000\n");
                    braw(b, "    xor edx, edx\n");
                    braw(b, "    div ecx\n");
                    braw(b, "    mov [rsp], rax\n");
                    braw(b, "    imul edx, edx, 1000000\n");
                    braw(b, "    mov [rsp + 8], rdx\n");
                    braw(b, "    mov r10, rsp\n");
                    bfmt(b, "    jmp .L%d\n", lready);
                    bfmt(b, ".L%d:\n", lnull);
                    braw(b, "    xor r10d, r10d\n");
                    bfmt(b, ".L%d:\n", lready);
                    bfmt(b, "    mov rdi, [rbp%+d]\n", s_addr);
                    bfmt(b, "    mov edx, dword ptr [rbp%+d]\n", s_val);
                    braw(b, "    xor esi, esi\n");
                    braw(b, "    mov eax, 202\n");
                    braw(b, "    syscall\n");
                    braw(b, "    add rsp, 16\n");
                    break;
                }
                if (bm->symname && (strcmp(bm->symname, "__sys_futex_wait") == 0 ||
                                    strcmp(bm->symname, "__sys_futex_wake") == 0)) {
                    int is_wait = strcmp(bm->symname, "__sys_futex_wait") == 0;
                    struct mc_node *fa = c->args, *va = fa ? fa->next : NULL;
                    int s_addr = alloc_anon(f, 8);
                    int s_val = alloc_anon(f, 8);
                    if (fa) gen_expr(b, f, fa);
                    bfmt(b, "    mov [rbp%+d], rax\n", s_addr);
                    if (va) gen_expr(b, f, va);
                    bfmt(b, "    mov [rbp%+d], rax\n", s_val);
                    bfmt(b, "    mov rdi, [rbp%+d]\n", s_addr);
                    bfmt(b, "    mov edx, dword ptr [rbp%+d]\n", s_val);
                    bfmt(b, "    mov esi, %d\n", is_wait ? 0 : 1);
                    braw(b, "    xor r10d, r10d\n");
                    braw(b, "    mov eax, 202\n");
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strncmp(bm->symname, "__sys_atomic_", 13) == 0) {
                    const char *op = bm->symname + 13;
                    struct mc_node *aa[4];
                    int nan = 0;
                    for (struct mc_node *a = c->args; a && nan < 4; a = a->next) aa[nan++] = a;
                    int wide = 1;
                    if (nan >= 1) {
                        const struct mc_type *pt = expr_type(f, aa[0]);
                        if (pt && pt->elem) {
                            int w = int_type_width(pt->elem);
                            wide = (w >= 8) ? 1 : 0;
                        } else {
                            wide = (int_type_width(pt) >= 8) ? 1 : 0;
                        }
                    }
                    const char *ax = wide ? "rax" : "eax";
                    const char *dx = wide ? "rdx" : "edx";
                    const char *sz = wide ? "qword ptr" : "dword ptr";
                    /* 先把目标地址与操作数求值到临时槽（表达式可含调用，rdi/rsi 会被破坏） */
                    int s_base = alloc_anon(f, 8);
                    int s_val = alloc_anon(f, 8);
                    int s_val2 = alloc_anon(f, 8);
                    if (nan >= 1) {
                        gen_expr(b, f, aa[0]);
                        bfmt(b, "    mov [rbp%+d], rax\n", s_base);
                    }
                    if (nan >= 2) {
                        gen_expr(b, f, aa[1]);
                        bfmt(b, "    mov [rbp%+d], rax\n", s_val);
                    }
                    if (nan >= 3) {
                        gen_expr(b, f, aa[2]);
                        bfmt(b, "    mov [rbp%+d], rax\n", s_val2);
                    }
                    bfmt(b, "    mov rdi, [rbp%+d]\n", s_base);
                    if (strcmp(op, "fence") == 0) {
                        braw(b, "    mfence\n");
                        braw(b, "    xor eax, eax\n");
                        break;
                    }
                    if (strcmp(op, "load") == 0) {
                        bfmt(b, "    mov %s, %s [rdi]\n", ax, sz);
                        break;
                    }
                    if (strcmp(op, "store") == 0) {
                        bfmt(b, "    mov %s, [rbp%+d]\n", dx, s_val);
                        bfmt(b, "    mov %s [rdi], %s\n", sz, dx);
                        braw(b, "    xor eax, eax\n");
                        break;
                    }
                    if (strcmp(op, "cas") == 0) {
                        /* cas(ptr, expected, desired)：相等则写入 desired，返回是否成功 */
                        bfmt(b, "    mov %s, [rbp%+d]\n", ax, s_val);      /* expected */
                        bfmt(b, "    mov %s, [rbp%+d]\n", dx, s_val2);     /* desired */
                        bfmt(b, "    lock cmpxchg %s [rdi], %s\n", sz, dx);
                        braw(b, "    sete al\n    movzx eax, al\n");
                        break;
                    }
                    bfmt(b, "    mov %s, [rbp%+d]\n", dx, s_val);
                    if (strcmp(op, "add") == 0)      bfmt(b, "    lock xadd %s [rdi], %s\n", sz, dx);
                    else if (strcmp(op, "sub") == 0) {
                        /* `lock xadd [mem], dx` 语义：mem += dx，且 **dx = 旧 mem**
                         * 所以「减」只需把 dx 预先取负；xadd 之后 dx 就是**旧值**，
                         * 直接返回即可 —— 再 neg 一次会得到 -old（返回 -15 而非 15） */
                        bfmt(b, "    neg %s\n", dx);
                        bfmt(b, "    lock xadd %s [rdi], %s\n", sz, dx);
                    }
                    else if (strcmp(op, "and") == 0) bfmt(b, "    lock and %s [rdi], %s\n", sz, dx);
                    else if (strcmp(op, "or") == 0)  bfmt(b, "    lock or %s [rdi], %s\n", sz, dx);
                    else if (strcmp(op, "xor") == 0) bfmt(b, "    lock xor %s [rdi], %s\n", sz, dx);
                    else if (strcmp(op, "xchg") == 0) bfmt(b, "    lock xchg %s [rdi], %s\n", sz, dx);
                    /* 返回：xadd/xchg 在 dx 里给出旧值；and/or/xor 没有旧值 —— 重新读一次
                     * （这三个操作不需要返回旧值，但接口统一返回 s64，给它一个确定的值） */
                    if (strcmp(op, "and") == 0 || strcmp(op, "or") == 0 || strcmp(op, "xor") == 0) {
                        bfmt(b, "    mov %s, %s [rdi]\n", ax, sz);
                    } else {
                        bfmt(b, "    mov %s, %s\n", ax, dx);
                    }
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_getpid") == 0) {
                    if (target_windows()) {
                        /* Windows：GetCurrentProcessId（PID 语义与 Linux 的 getpid 一致） */
                        braw(b, "    call __win_getpid\n");
                        break;
                    }
                    braw(b, "    mov eax, 39\n");
                    braw(b, "    syscall\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_time") == 0) {
                    braw(b, "    sub rsp, 16\n");
                    if (target_windows()) {
                        /* Windows：GetSystemTimePreciseAsFileTime → Unix 秒（口径与 CLOCK_REALTIME 一致） */
                        braw(b, "    xor edi, edi\n");
                        braw(b, "    mov rsi, rsp\n");
                        braw(b, "    call __win_clock_gettime\n");
                    } else {
                        braw(b, "    xor edi, edi\n");                /* CLOCK_REALTIME */
                        braw(b, "    mov rsi, rsp\n");
                        braw(b, "    mov eax, 228\n");
                        braw(b, "    syscall\n");
                    }
                    braw(b, "    mov rax, [rsp]\n");                  /* tv_sec */
                    braw(b, "    add rsp, 16\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_time_ms") == 0) {
                    braw(b, "    sub rsp, 16\n");
                    if (target_windows()) {
                        /* Windows：同一时刻源，秒 + 纳秒/1e6（口径与 Linux 目标一致） */
                        braw(b, "    xor edi, edi\n");
                        braw(b, "    mov rsi, rsp\n");
                        braw(b, "    call __win_clock_gettime\n");
                    } else {
                        braw(b, "    xor edi, edi\n");                /* CLOCK_REALTIME */
                        braw(b, "    mov rsi, rsp\n");
                        braw(b, "    mov eax, 228\n");
                        braw(b, "    syscall\n");
                    }
                    braw(b, "    mov rax, [rsp]\n");                  /* tv_sec */
                    braw(b, "    imul rax, rax, 1000\n");
                    braw(b, "    mov r9, rax\n");
                    braw(b, "    mov rax, [rsp + 8]\n");              /* tv_nsec */
                    braw(b, "    xor edx, edx\n");
                    braw(b, "    mov ecx, 1000000\n");
                    braw(b, "    div rcx\n");                        /* nsec/1e6 */
                    braw(b, "    add rax, r9\n");                    /* 毫秒时间戳 */
                    braw(b, "    add rsp, 16\n");
                    break;
                }
                if (bm->symname && strcmp(bm->symname, "__sys_sleep_ms") == 0) {
                    struct mc_node *a1 = c->args;
                    gen_int_expr(b, f, a1, 4);                     /* 毫秒 → eax */
                    if (target_windows()) {
                        /* Windows：Sleep(ms)；<= 0 的取值在 stdlib 侧已过滤，Sleep(0) 只是让出时间片 */
                        braw(b, "    mov edi, eax\n");
                        braw(b, "    call __win_sleep\n");
                        braw(b, "    xor eax, eax\n");
                        break;
                    }
                    braw(b, "    mov ecx, 1000\n");
                    braw(b, "    xor edx, edx\n");
                    braw(b, "    div ecx\n");                        /* eax=秒, edx=毫秒余数 */
                    braw(b, "    sub rsp, 16\n");
                    braw(b, "    mov [rsp], rax\n");
                    braw(b, "    imul edx, edx, 1000000\n");        /* tv_nsec */
                    braw(b, "    mov [rsp + 8], rdx\n");
                    braw(b, "    mov rdi, rsp\n");                   /* req */
                    braw(b, "    xor esi, esi\n");                   /* rem = NULL */
                    braw(b, "    mov eax, 35\n");
                    braw(b, "    syscall\n");
                    braw(b, "    add rsp, 16\n");
                    braw(b, "    xor eax, eax\n");                   /* 返回 0 */
                    break;
                }
            }
            /* `super(args)`：调用父类构造器（规范 7.10）；父类无构造器 → 无操作 */
            if (c->fn->kind == MCN_SUPER) {
                struct cg_var *tv = find_var(f, "this");
                const char *tcn = tv ? tv->type_name : NULL;
                struct mc_class *cc = tcn ? find_mc_class(tcn) : NULL;
                const char *par = mc_parent_key(cc);
                /* 目标父构造器由 sema 选中（父类可重载构造器） */
                const struct mc_node *sctor = call_resolved_ctor(c);
                int phasctor = 0;
                const struct mc_node *pparams = NULL;
                struct mc_class *pcls = par ? find_mc_class(par) : NULL;
                if (sctor && pcls) {
                    /* 泛型特化父类：声明构造器的形参含类型参数，改取实际类节点的构造器 */
                    const struct mc_node *act = class_ctor_by_sig(pcls, member_sig_text_of(sctor));
                    if (act) sctor = act;
                }
                if (sctor) {
                    phasctor = 1;
                    pparams = member_params_of(sctor);
                } else {
                    /* 构造器解析尚未盖章：取父链上第一个构造器，
                     * 符号带它的签名 —— 与 gen_func 发射的定义一致（undefined symbol） */
                    sctor = class_first_ctor_chain(par);
                    phasctor = (sctor != NULL);
                    pparams = sctor ? member_params_of(sctor) : NULL;
                }
                if (!par || !phasctor) break;             /* 父类没有构造器：无需调用 */
                int an = 0;
                struct mc_node *aargs[MC_MAX_ARGS];
                for (struct mc_node *a = c->args; a && an < MC_MAX_ARGS; a = a->next) aargs[an++] = a;
                int aw[MC_MAX_ARGS];
                /* 父构造器按值接收拥有类实参：实参若为变量，调用前需置 0（move），
                 * 派生构造器与父构造器各析构一次 */
                struct cg_var *smv[MC_MAX_ARGS];
                int nsmv = 0;
                for (int k = 0; k < an; k++) {
                    const struct mc_node *pp = pparams;
                    for (int j = 0; j < k && pp; j++) pp = pp->next;
                    aw[k] = pp ? float_type_width(((struct mc_param *)pp)->type) : 0;
                    if (!aw[k]) aw[k] = expr_float_width(f, aargs[k]);
                    if (pp && aargs[k]->kind == MCN_IDENT) {
                        const struct mc_type *pt = ((struct mc_param *)pp)->type;
                        if (pt && (type_has_dtor(pt) || type_is_owned_cls(pt))) {
                            struct cg_var *mv = find_var(f, ((struct mc_ident *)aargs[k])->name);
                            if (mv && var_owns(mv) && nsmv < MC_MAX_ARGS) smv[nsmv++] = mv;
                        }
                    }
                }
                for (int k = an - 1; k >= 0; k--) {
                    if (aw[k]) {
                        gen_float_expr(b, f, aargs[k], aw[k]);
                        braw(b, "    sub rsp, 8\n");
                        if (aw[k] == 4) braw(b, "    movss [rsp], xmm0\n");
                        else braw(b, "    movsd [rsp], xmm0\n");
                    } else {
                        gen_expr(b, f, aargs[k]);
                        braw(b, "    push rax\n");
                    }
                }
                int ireg = 1, xreg = 0;   /* rdi 留给 this */
                const char *iregs[6] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
                const char *xregs[8] = {"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7"};
                for (int k = 0; k < an; k++) {
                    if (aw[k]) {
                        if (xreg < 8) {
                            if (aw[k] == 4) bfmt(b, "    movss %s, [rsp]\n    add rsp, 8\n", xregs[xreg++]);
                            else bfmt(b, "    movsd %s, [rsp]\n    add rsp, 8\n", xregs[xreg++]);
                        }
                    } else if (ireg < 6) bfmt(b, "    pop %s\n", iregs[ireg++]);
                }
                for (int j = 0; j < nsmv; j++) null_var(b, smv[j]);
                if (tv) bfmt(b, "    mov rdi, [rbp%+d]\n", tv->offset);
                emit_ctor_call_sym(b, par ? csym(par) : NULL, sctor);
                break;
            }
            /* `ns.f(...)`（规范 13.2）解析出的顶层函数声明：按非方法调用发射 */
            /* `ns.f(...)`（规范 13.2）：接收者是**命名空间名**（非局部变量）→ 按顶层函数调用发射
             * 顶层函数在 AST 里同样是 MCN_METHOD 节点（靠 symname 区分），节点类型不足以判断 */
            /* 静态方法调用 `C.m()` / `ns::C.m()` / `C::m()`：普通直接调用（无隐藏 this，实参从 rdi 起）
             * sema 已盖 resolved_member（is_static）与 resolved_decl；符号在调用处按类符号 + 签名拼接 */
            int static_call = 0;
            if (c->resolved_member && c->resolved_member->kind == MCN_METHOD &&
                ((const struct mc_member *)c->resolved_member)->is_static &&
                (c->fn->kind == MCN_MEMBER || c->fn->kind == MCN_NS_MEMBER))
                static_call = 1;
            int ns_dot_fn = 0;
            if (c->fn->kind == MCN_MEMBER) {
                struct mc_memberx *cm = (struct mc_memberx *)c->fn;
                ns_dot_fn = !static_call && cm->obj && cm->obj->kind == MCN_IDENT &&
                            !find_var(f, ((struct mc_ident *)cm->obj)->name);
            }
            int is_method = (c->fn->kind == MCN_MEMBER) && !ns_dot_fn && !static_call;
            const char *direct = callee_fn_name(c->fn);   /* `f(...)` / `ns::f(...)`；构造调用见下 */
            /* `Type(args)` / `ns::Type(args)`：构造器调用（规范 8.x `throw <异常类型>(参数)`）→
             * 复用 new 的码生路径；**在这里分派**：在下面照样把实参求值压栈一遍，
             * 再交给 gen_expr(MCN_NEW) 求值第二遍（副作用翻倍、寄存器被无用值占用） */
            if (!is_method && direct && call_is_construction(f, c)) {
                struct mc_new nn = {0};
                nn.base.kind = MCN_NEW;
                nn.base.loc = c->base.loc;
                nn.type = (struct mc_node *)class_name_type(direct);
                nn.args = c->args;
                /* sema 选中的构造器；重载下决定发射符号与形参表 */
                nn.resolved_ctor = call_resolved_ctor(c);
                gen_expr(b, f, (struct mc_node *)&nn);
                break;
            }
            int nargs = 0;
            for (struct mc_node *a = c->args; a; a = a->next) nargs++;
            if (nargs > MC_MAX_ARGS) nargs = MC_MAX_ARGS;   /* 与实参数组容量保持一致（nargs 不截断会越界读） */
            struct mc_node *args[MC_MAX_ARGS];
            int i = 0;
            for (struct mc_node *a = c->args; a && i < MC_MAX_ARGS; a = a->next) args[i++] = a;
            /* 变参（规范 6.4）：尾部实参打包成 `T[]`，作为一个实参压栈 */
            int vix = callee_varargs_index(f, c);
            const struct mc_type *velem = (vix >= 0) ? callee_param_type(f, c, vix) : NULL;
            int npush = (vix >= 0) ? vix + 1 : nargs;
            /* 按值交出所有权（形参为带析构类 或 无析构拥有类）的实参变量：调用后置 0 其槽位 */
            struct cg_var *movev[MC_MAX_ARGS];
            int nmove = 0;
            int pmove[MC_MAX_ARGS];          /* 实参 k 是否为 place move（成员/下标：当场移出该位置） */
            int argw[MC_MAX_ARGS];           /* 实参 k 的浮点宽度（已按形参宽度规范化；0 = 非浮点） */
            int argi[MC_MAX_ARGS];           /* 实参 k 的整数宽度（8 字节形参需扩展为完整 64 位） */
            for (int k = 0; k < npush; k++) {
                if (vix >= 0 && k == vix) { pmove[k] = 0; argw[k] = 0; argi[k] = 8; continue; }
                const struct mc_type *pt = callee_param_type(f, c, k);
                pmove[k] = arg_is_move_out(f, args[k], pt);
                argw[k] = float_type_width(pt);
                if (!argw[k]) argw[k] = expr_float_width(f, args[k]);   /* 形参类型未知 → 按实参宽度 */
                argi[k] = (pt && int_type_width(pt) >= 8) ? 8 : 4;
                if (args[k]->kind == MCN_IDENT) {
                    if (pt && (type_has_dtor(pt) || type_is_owned_cls(pt))) {
                        struct cg_var *mv = find_var(f, ((struct mc_ident *)args[k])->name);
                        if (mv && var_owns(mv) && nmove < MC_MAX_ARGS) movev[nmove++] = mv;
                    }
                }
            }
            /* 接收者**先于实参**求值并压栈（求值顺序：接收者 → 实参）；实参里的 place move
             * 会当场清零接收者变量（`w.m(c ? w : x)`），后求值会读到已清零的槽位 */
            int recv_tmp = -1;   /* alloc_anon 返回**负**偏移，故哨兵用 -1、判断用 `!= -1` */
            int recv_save = is_method ? alloc_anon(f, 8) : -1;   /* 接收者存槽位（不再压栈，见 SysV 分配） */
            int recv_frame = -1;
            if (is_method) {
                struct mc_memberx *mr = (struct mc_memberx *)c->fn;
                /* 接收者是**按值返回的拥有对象**（`f().method()`）：正常路径调用后销毁
                 * 异常路径由专用清理帧销毁（只在正常路径释放时调用抛出即泄漏） */
                if ((mr->obj->kind == MCN_CALL || mr->obj->kind == MCN_NEW) && expr_is_owning_class(f, mr->obj)) {
                    recv_tmp = alloc_anon(f, 8);
                    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", recv_tmp);
                    recv_frame = g_seq++;
                    f->frame_pushes++;
                    braw(b, "    sub rsp, 32\n");
                    bfmt(b, "    mov rax, %s\n", frame_slot_ref(0));
                    braw(b, "    mov [rsp], rax\n");
                    braw(b, "    mov [rsp+8], rbp\n");
                    bfmt(b, "    lea rax, [rip + __recvf_%d]\n", recv_frame);
                    braw(b, "    mov [rsp+16], rax\n");
                    braw(b, "    mov rax, rsp\n");
                    bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                    {
                        struct cg_var rtmp = {0};
                        rtmp.offset = recv_tmp;
                        rtmp.type = expr_type(f, mr->obj);
                        rtmp.type_name = class_type_name(rtmp.type);
                        rtmp.needs_dtor = type_has_dtor(rtmp.type);
                        bfmt(&f->land, "__recvf_%d:\n", recv_frame);
                        braw(&f->land, "    mov rbp, [rdi+8]\n");
                        emit_destroy_var(&f->land, f, &rtmp);
                        braw(&f->land, "    jmp __throw_clean\n");
                    }
                }
                gen_expr(b, f, mr->obj);
                emit_nil_check(b, "rax", mr->obj->loc.line);
                if (recv_tmp != -1) bfmt(b, "    mov [rbp%+d], rax\n", recv_tmp);
                bfmt(b, "    mov [rbp%+d], rax\n", recv_save);
            }
            /* 复制类型临时量实参：先分配保存槽，供调用返回后释放（-1 表示不需要） */
            int ctmp[MC_MAX_ARGS];
            int atmp[MC_MAX_ARGS];   /* 临时堆数组实参的保存槽（-1 = 不适用） */
            for (int k = 0; k < npush; k++) {
                atmp[k] = -1;
                if (vix >= 0 && k == vix) { ctmp[k] = -1; continue; }   /* 变参位：尾部实参归数组所有 */
                ctmp[k] = (!pmove[k] && arg_is_fresh_copy(f, args[k])) ? alloc_anon(f, 8) : -1;
                /* 实参是「调用返回的堆数组」→ 调用后释放（数组形参是借用视图，被调方不拥有）
                 * 只在非 place move、非变参位时登记 */
                if (!pmove[k] && ctmp[k] == -1) {
                    const struct mc_type *at = expr_type(f, args[k]);
                    if (at && at->tkind == MT_ARRAY) {
                        int heapish = 0;
                        if (args[k]->kind == MCN_CALL)
                            heapish = call_returns_heap_array((struct mc_call *)args[k]);
                        else if (args[k]->kind == MCN_NEW) {
                            const struct mc_new *nx = (const struct mc_new *)args[k];
                            const struct mc_type *nt = (const struct mc_type *)nx->type;
                            /* 拥有类元素数组字面量也是堆数组（元素由调用方接管释放） */
                            heapish = nt && nt->tkind == MT_ARRAY &&
                                      (nx->lit || (nt->size && nt->size->kind != MCN_INT_LIT));
                        }
                        if (heapish) atmp[k] = alloc_anon(f, 8);
                    }
                }
            }
            /* 变参打包：在固定实参求值之前生成（尾部实参当场求值进堆数组）
             * **转发形态**（尾部唯一实参已经是 `T[]`）不再二次打包：直接把该数组当作已打包结果，
             * 且 `vframe` 保持 -1 ⇒ 调用后不释放（所有权在调用方，是借用视图） */
            int vbs = -1, vks = -1, vframe = -1;
            if (vix >= 0) {
                if (varargs_forwarding_arg(f, args, nargs, vix, velem)) {
                    vbs = alloc_anon(f, 8);
                    gen_expr(b, f, args[vix]);
                    bfmt(b, "    mov [rbp%+d], rax\n", vbs);
                } else {
                    emit_varargs_pack(b, f, args, nargs, vix, velem, &vbs, &vks, &vframe);
                }
            }
            /* 实参先求值到**各自的临时槽**（SysV 分配需要按实参顺序决定寄存器/栈
             * 「全部压栈再弹栈」无法表达「第 k 个在栈、第 k+1 个在寄存器」，
             * 且会让溢出实参被接收者的 pop 抢走） */
            int aslot[MC_MAX_ARGS];
            for (int k = 0; k < npush; k++) aslot[k] = alloc_anon(f, 8);
            for (int k = 0; k < npush; k++) {
                if (vix >= 0 && k == vix) {   /* 变参位：打包好的数组指针 */
                    bfmt(b, "    mov rax, [rbp%+d]\n", vbs);
                    bfmt(b, "    mov [rbp%+d], rax\n", aslot[k]);
                    continue;
                }
                if (argw[k]) {
                    gen_float_expr(b, f, args[k], argw[k]);   /* 隐式宽度/整数→浮点规范化 */
                    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", aslot[k]);   /* f32 用 movss，先清上 4 字节 */
                    if (argw[k] == 4) bfmt(b, "    movss [rbp%+d], xmm0\n", aslot[k]);
                    else bfmt(b, "    movsd [rbp%+d], xmm0\n", aslot[k]);
                } else {
                    const struct mc_type *ptc = callee_param_type(f, c, k);
                    if (pmove[k]) emit_move_out_expr(b, f, args[k]);
                    else if (!emit_user_conv(b, f, args[k], ptc)) gen_int_expr(b, f, args[k], argi[k]);
                    if (ctmp[k] != -1) bfmt(b, "    mov [rbp%+d], rax\n", ctmp[k]);
                    if (atmp[k] != -1) bfmt(b, "    mov [rbp%+d], rax\n", atmp[k]);
                    bfmt(b, "    mov [rbp%+d], rax\n", aslot[k]);
                }
            }
            /* 按 SysV 分配：按实参顺序，整数 → rdi/rsi/rdx/rcx/r8/r9（方法接收者占 rdi）、
             * 浮点 → xmm0..xmm7；**该类别寄存器用尽后**的实参按实参顺序压栈，
             * 前面补 8 字节使调用点保持 16 字节对齐（与 callee 序言的 [rbp+16+n*8] 约定一致） */
            int argstack_words = 0;
            {
                int ireg = is_method ? 1 : 0, xreg = 0, nstack = 0;
                const char *iregs[6] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
                const char *xregs[8] = {"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7"};
                int stacklist[MC_MAX_ARGS];
                for (int k = 0; k < npush; k++) {
                    if (argw[k]) {
                        if (xreg < 8) bfmt(b, "    movsd %s, [rbp%+d]\n", xregs[xreg], aslot[k]);
                        else stacklist[nstack++] = k;
                        xreg++;
                    } else {
                        if (ireg < 6) bfmt(b, "    mov %s, [rbp%+d]\n", iregs[ireg], aslot[k]);
                        else stacklist[nstack++] = k;
                        ireg++;
                    }
                }
                if (is_method) bfmt(b, "    mov rdi, [rbp%+d]\n", recv_save);
                int pad = nstack % 2;
                for (int ti = 0; ti < pad; ti++) braw(b, "    push 0\n");
                for (int ti = nstack - 1; ti >= 0; ti--) {
                    bfmt(b, "    mov rax, [rbp%+d]\n", aslot[stacklist[ti]]);
                    braw(b, "    push rax\n");
                }
                argstack_words = nstack + pad;
            }
            /* 按值移交的实参此刻已全部求值完、寄存器/栈布局完成：**调用前**清空源槽
             * 放到调用之后会让被调方抛出时源槽仍非 0 —— caller 作用域退出再析构/释放一次
             * （double free / 双重析构）；后求值实参抛出的情形走不到这里，
             * 源槽保持不动（所有权未移交，不会双释放） */
            for (int j = 0; j < nmove; j++) null_var(b, movev[j]);
            if (is_method) {
                struct mc_memberx *m = (struct mc_memberx *)c->fn;
                /* 虚表分派：this 在 rdi，经虚表取方法指针（对象可为任意表达式） */
                /* 接收者静态类型是泛型参数 T 时，成员可能来自任意一条 require
                 * 优先用 sema 盖章的 resolved_owner（选中的声明类）；按 bounds 找声明该成员的要求 */
                const struct mc_class *mol = map_member_owner(f, c->resolved_owner);
                const char *mcls = mol ? mc_key(mol) : NULL;
                struct cg_class *mcl = mcls ? find_class(mcls) : NULL;
                if (!mcl) {
                    mcls = resolve_type_param_bound_for(f, expr_class(f, m->obj), m->name);
                    mcl = mcls ? find_class(mcls) : NULL;
                }
                int slot = find_slot_for_call(mcl, c, m->name);   /* 槽键取 resolved_member */
                /* 方法调用上的 resolved_member 已由 sema 盖章；缺失时按接收者类沿父链取同名成员，
                 * 让符号/槽键带上它的签名（与 gen_func / build_vtable_for 的定义侧一致） */
                const struct mc_node *rm = c->resolved_member;
                const struct mc_class *rm_owner = map_member_owner(f, c->resolved_owner);
                if (!rm && m->obj->kind != MCN_SUPER && slot < 0) {
                    rm = call_fallback_member(mcl, m->name, &rm_owner);
                    slot = find_slot_for_member(mcl, rm, rm_owner, m->name);
                }
                if (m->obj->kind == MCN_SUPER) {
                    /* `super.method()`：静态调用父类实现（不走虚表；会分派到覆写版本）
                     * 目标由 sema 的 resolved_member 选出（重载可选中不同签名）
                     * 外部成员用元数据符号，本地成员用 resolved_owner 的类符号 + 签名
                     * 无解析结果时沿父链按名找声明它的类（祖父类的声明也要能找到），
                     * 符号同样带该成员的签名 */
                    if (rm && (rm->kind == MCN_METHOD || rm->kind == MCN_OVERRIDE ||
                               rm->kind == MCN_ITERATION)) {
                        emit_member_call_sym(b, rm, rm_owner ? csym(mc_key(rm_owner)) : NULL, m->name);
                    } else {
                        struct cg_var *tv = find_var(f, "this");
                        struct mc_class *tc = tv && tv->type_name ? find_mc_class(tv->type_name) : NULL;
                        const char *pc = mc_parent_key(tc);
                        struct mc_class *decl_cls = NULL;
                        const struct mc_node *decl_mem = NULL;
                        const char *decl_name = m->name;
                        for (struct mc_class *w = pc ? find_mc_class(pc) : NULL; w;) {
                            for (const struct mc_node *mm = w->members; mm; mm = mm->next) {
                                if (mm->kind == MCN_METHOD) {
                                    const struct mc_member *mf = (const struct mc_member *)mm;
                                    if (mf->is_static) continue;
                                    if (mf->name && strcmp(mf->name, m->name) == 0 && !mf->is_abstract) {
                                        decl_cls = w; decl_mem = mm; decl_name = mf->name; break;
                                    }
                                } else if (mm->kind == MCN_OVERRIDE) {
                                    const struct mc_override *ov = (const struct mc_override *)mm;
                                    if (ov->iface_method && strcmp(ov->iface_method, m->name) == 0 &&
                                        ov->name) {
                                        decl_cls = w; decl_mem = mm; decl_name = ov->name; break;
                                    }
                                }
                            }
                            if (decl_cls) break;
                            const char *wk = mc_parent_key(w);
                            struct mc_class *nxt = wk ? find_mc_class(wk) : NULL;
                            if (!nxt || nxt == w) break;
                            w = nxt;
                        }
                        if (decl_cls) {
                            const char *dk = decl_cls->symname ? decl_cls->symname : decl_cls->name;
                            emit_member_call_sym(b, decl_mem, csym(dk), decl_name);
                        } else if (pc) {
                            emit_member_call_sym(b, NULL, csym(pc), m->name);
                        } else {
                            bfmt(b, "    call %s\n", m->name);
                        }
                    }
                } else if (slot >= 0) {
                    braw(b, "    mov rax, [rdi]\n");
                    bfmt(b, "    mov rax, [rax + %d]\n", (slot + 2) * 8);   /* +2：头部是父类指针 + implements 列表指针 */
                    bfmt(b, "    call rax\n");
                } else if (mcls) {
                    /* 类已知但未进虚表（异常情形）：按成员取符号，回退 <类>_<方法> */
                    emit_member_call_sym(b, rm, rm_owner ? csym(mc_key(rm_owner)) : csym(mcls), m->name);
                } else if (rm) {
                    emit_member_call_sym(b, rm, rm_owner ? csym(mc_key(rm_owner)) : NULL, m->name);
                } else {
                    bfmt(b, "    call %s\n", m->name);
                }
                if (argstack_words) bfmt(b, "    add rsp, %d\n", argstack_words * 8);   /* 清理压栈实参 */
                if (recv_tmp != -1) {
                    /* 结果（rax/xmm0）先保住 → 销毁临时接收者 → 恢复结果 */
                    int ro = alloc_anon(f, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", ro);
                    braw(b, "    sub rsp, 16\n    movsd [rsp], xmm0\n");
                    struct cg_var rt = {0};
                    rt.offset = recv_tmp;
                    rt.type = expr_type(f, m->obj);
                    rt.type_name = class_type_name(rt.type);
                    rt.needs_dtor = type_has_dtor(rt.type);
                    emit_destroy_var(b, f, &rt);
                    braw(b, "    movsd xmm0, [rsp]\n    add rsp, 16\n");
                    bfmt(b, "    mov rax, [rbp%+d]\n", ro);
                }
                if (recv_frame >= 0) {   /* 临时接收者正常释放完：保存结果、弹出清理帧、恢复结果 */
                    int rs = alloc_anon(f, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", rs);
                    braw(b, "    mov rax, [rsp]\n");
                    bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                    braw(b, "    add rsp, 32\n");
                    bfmt(b, "    mov rax, [rbp%+d]\n", rs);
                }
            } else if (static_call) {
                /* 静态方法：<类符号>_<方法名><签名键>（外部类成员用元数据 smth 的符号） */
                const struct mc_class *sown = c->resolved_owner
                    ? map_member_owner(f, c->resolved_owner) : NULL;
                emit_member_call_sym(b, c->resolved_member,
                                     sown ? csym(mc_key(sown)) : NULL,
                                     member_name_of(c->resolved_member));
                if (argstack_words) bfmt(b, "    add rsp, %d\n", argstack_words * 8);   /* 清理压栈实参 */
            } else {
                const char *direct2 = callee_fn_name(c->fn);
                /* 顶层函数调用：sema 已按命名空间解析出声明，直接用它的**发射符号名**
                 * （同一末段名存在于多个命名空间时，按名查找会调错函数）
                 * `ns.f(...)`（规范 13.2）的 callee 是成员节点 → 符号只能来自 resolved_decl */
                const struct mc_member *rc = NULL;
                if (c->resolved_decl && c->resolved_decl->kind == MCN_METHOD)
                    rc = (const struct mc_member *)c->resolved_decl;
                const char *sym2 = (rc && rc->symname) ? rc->symname : direct2;
                if (sym2) bfmt(b, "    call %s\n", sym2);
                if (argstack_words) bfmt(b, "    add rsp, %d\n", argstack_words * 8);   /* 清理压栈实参 */
            }
            /* 释放变参打包出来的数组（元素 + 整块；调用后没人用）；随后把临时量标记为已释放，
             * 作用域退出/异常清理帧不再重复处理 */
            if (vix >= 0 && vbs != -1 && vframe >= 0) {   /* 仅真打包过的需释放；转发不释放 */
                emit_varargs_free(b, f, vbs, velem);
                bfmt(b, "    mov qword ptr [rbp%+d], 0\n", vbs);
                if (vframe >= 0) {   /* 打包块已释放：保存结果、弹出清理帧、恢复结果 */
                    int rs = alloc_anon(f, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", rs);
                    braw(b, "    mov rax, [rsp]\n");
                    bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                    braw(b, "    add rsp, 32\n");
                    bfmt(b, "    mov rax, [rbp%+d]\n", rs);
                }
            }
            /* 释放按值传入的**复制类型临时量**（调用后没人用）；结果（rax/xmm0）先保住 */
            {
                int any = 0;
                for (int k = 0; k < npush; k++) if (ctmp[k] != -1) any = 1;
                if (any) {
                    int ro = alloc_anon(f, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", ro);
                    braw(b, "    sub rsp, 16\n    movsd [rsp], xmm0\n");
                    for (int k = 0; k < npush; k++) {
                        if (ctmp[k] == -1) continue;
                        int sk = g_seq++;
                        bfmt(b, "    mov rdi, [rbp%+d]\n", ctmp[k]);
                        braw(b, "    test rdi, rdi\n");
                        bfmt(b, "    jz .Lcf%d\n", sk);
                        braw(b, "    call __free\n");
                        bfmt(b, ".Lcf%d:\n", sk);
                    }
                    braw(b, "    movsd xmm0, [rsp]\n    add rsp, 16\n");
                    bfmt(b, "    mov rax, [rbp%+d]\n", ro);
                }
            }
            /* 释放「调用返回的临时堆数组实参」（借用视图入参，调用后没人用）；结果（rax/xmm0）先保住 */
            {
                int any = 0;
                for (int k = 0; k < npush; k++) if (atmp[k] != -1) any = 1;
                if (any) {
                    int ro = alloc_anon(f, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", ro);
                    braw(b, "    sub rsp, 16\n    movsd [rsp], xmm0\n");
                    for (int k = 0; k < npush; k++) {
                        if (atmp[k] == -1) continue;
                        emit_free_temp_array(b, atmp[k], expr_type(f, args[k]));
                    }
                    braw(b, "    movsd xmm0, [rsp]\n    add rsp, 16\n");
                    bfmt(b, "    mov rax, [rbp%+d]\n", ro);
                }
            }
            break;
        }
        case MCN_NEW: {
            struct mc_new *x = (struct mc_new *)n;
            struct mc_type *t = (struct mc_type *)x->type;
            /* `new T[]{...}` 数组字面量：**堆**数组（长度由元素个数推出），
             * 块布局与 `new T[n]` 完全一致（[base-8] = 元素个数），于是 foreach / 越界检查 /
             * 数组形参与字段都能直接使用；先算元素个数（含 `,,` 升序填充段），再逐个存值 */
            if (t && t->tkind == MT_ARRAY && t->elem && x->lit) {
                int esz = type_size(t->elem);
                int owned_elem = type_has_dtor(t->elem) || type_is_owned_cls(t->elem);
                /* 元素个数 = 显式元素数 + 各填充段的跨度（代码生成期常量求值，sema 已保证合法） */
                long long cnt = 0;
                for (const struct mc_node *a = x->elems; a; a = a->next) {
                    if (a->kind == MCN_FILL) {
                        long long lo = 0, hi = 0;
                        const struct mc_node *prev = NULL, *nextn = NULL;
                        for (const struct mc_node *q = x->elems; q && q != a; q = q->next) if (q->kind != MCN_FILL) prev = q;
                        for (const struct mc_node *q = a->next; q; q = q->next) if (q->kind != MCN_FILL) { nextn = q; break; }
                        if (prev && nextn && cg_const_int(prev, &lo)
                            && cg_const_int(nextn, &hi) && hi > lo)
                            cnt += hi - lo - 1;     /* 中间补的元素个数（两侧端点已各算一次） */
                        continue;
                    }
                    cnt += 1;
                }
                if (cnt <= 0) {
                    braw(b, "    xor eax, eax\n");   /* 空字面量 = 空指针，与 new T[] 一致 */
                    break;
                }
                /* 分配 8 + esz*cnt，块首写元素个数 */
                bfmt(b, "    mov edi, %lld\n", (long long)(8 + (long long)esz * cnt));
                braw(b, "    call __alloc\n");
                int loom = g_seq++;
                braw(b, "    test rax, rax\n");
                bfmt(b, "    jz .Lo%d\n", loom);
                bfmt(b, "    mov qword ptr [rax], %lld\n", cnt);
                braw(b, "    add rax, 8\n");
                /* 结果（数组指针）存进临时槽：逐个元素求值时 eax 会被占用 */
                int base = alloc_anon(f, 8);
                bfmt(b, "    mov [rbp%+d], rax\n", base);
                if (owned_elem) {
                    /* 拥有类元素：元素槽先清零 → 建**部分构造清理帧** →
                     * 逐个构造（用户转换 / place 移出 / 临时值直接接管）；元素构造中途 throw 时
                     * 由 __litf_<id> 释放已构造的 [0, made) 个元素并 __free 数组块，再继续外抛 */
                    int z = g_seq++;
                    bfmt(b, "    mov rdi, [rbp%+d]\n", base);
                    bfmt(b, "    mov ecx, %lld\n", cnt);
                    bfmt(b, ".Lz%d:\n", z);
                    braw(b, "    mov qword ptr [rdi], 0\n");
                    braw(b, "    add rdi, 8\n");
                    braw(b, "    sub rcx, 1\n");
                    bfmt(b, "    jnz .Lz%d\n", z);
                    int made = alloc_anon(f, 8);
                    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", made);
                    int litf = g_seq++;
                    f->frame_pushes++;
                    braw(b, "    sub rsp, 32\n");
                    bfmt(b, "    mov rax, %s\n", frame_slot_ref(0));
                    braw(b, "    mov [rsp], rax\n");
                    braw(b, "    mov [rsp+8], rbp\n");
                    bfmt(b, "    lea rax, [rip + __litf_%d]\n", litf);
                    braw(b, "    mov [rsp+16], rax\n");
                    braw(b, "    mov rax, rsp\n");
                    bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                    emit_lit_partial_handler(&f->land, litf, base, made, t->elem);
                    long long oidx = 0;
                    for (const struct mc_node *a = x->elems; a; a = a->next) {
                        if (a->kind == MCN_FILL) continue;   /* 拥有类元素不支持填充段（sema 拦） */
                        if (!emit_user_conv(b, f, a, t->elem)) {
                            /* place 元素按 move 移出（源槽置 0）；new/调用/转换结果所有权归数组 */
                            if (a->kind == MCN_IDENT || a->kind == MCN_MEMBER ||
                                a->kind == MCN_INDEX)
                                emit_move_out_expr(b, f, a);
                            else
                                gen_expr(b, f, a);
                        }
                        bfmt(b, "    mov rdx, [rbp%+d]\n", base);
                        bfmt(b, "    mov [rdx%+lld], rax\n", oidx * 8);
                        bfmt(b, "    mov qword ptr [rbp%+d], %lld\n", made, oidx + 1);
                        oidx++;
                    }
                    braw(b, "    mov rax, [rsp]\n");          /* 元素全部构造完成：弹出清理帧 */
                    bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                    braw(b, "    add rsp, 32\n");
                    bfmt(b, "    mov rax, [rbp%+d]\n", base);
                    bfmt(b, "    jmp .Lod%d\n", loom);
                    bfmt(b, ".Lo%d:\n", loom);
                    bfmt(b, "    mov r8d, %d\n", (int)x->base.loc.line);
                    braw(b, "    call __oom\n");
                    bfmt(b, ".Lod%d:\n", loom);
                    break;
                }
                long long idx = 0;
                for (const struct mc_node *a = x->elems; a; a = a->next) {
                    if (a->kind == MCN_FILL) {
                        long long lo = 0, hi = 0;
                        const struct mc_node *prev = NULL, *nextn = NULL;
                        for (const struct mc_node *q = x->elems; q && q != a; q = q->next) if (q->kind != MCN_FILL) prev = q;
                        for (const struct mc_node *q = a->next; q; q = q->next) if (q->kind != MCN_FILL) { nextn = q; break; }
                        if (!prev || !nextn || !cg_const_int(prev, &lo)
                            || !cg_const_int(nextn, &hi) || hi <= lo) continue;
                        for (long long v = lo + 1; v < hi; v++, idx++) {
                            bfmt(b, "    mov rdx, [rbp%+d]\n", base);
                            store_scalar_imm(b, esz, v, idx);
                        }
                        continue;
                    }
                    gen_expr(b, f, a);
                    bfmt(b, "    mov rdx, [rbp%+d]\n", base);
                    if (type_is_float(t->elem)) {
                        long long off = idx * (long long)esz;
                        if (esz == 4) bfmt(b, "    movss dword ptr [rdx%+lld], xmm0\n", off);
                        else bfmt(b, "    movsd qword ptr [rdx%+lld], xmm0\n", off);
                    } else {
                        /* 8 字节元素：结果为 32 位宽（如一元负号 / 窄整数混合）时先符号扩展 */
                        int need_ext = (esz == 8) && (expr_int_width(f, a) < 8) && !expr_unsigned(f, a);
                        store_scalar_reg(b, esz, idx, need_ext);
                    }
                    idx += 1;
                }
                bfmt(b, "    mov rax, [rbp%+d]\n", base);
                bfmt(b, "    jmp .Lod%d\n", loom);
                bfmt(b, ".Lo%d:\n", loom);
                bfmt(b, "    mov r8d, %d\n", (int)x->base.loc.line);
                braw(b, "    call __oom\n");
                bfmt(b, ".Lod%d:\n", loom);
                break;
            }
            if (t && t->tkind == MT_ARRAY && t->elem) {
                /* new Type[size]：定长数组栈上分配；运行时（非常量）size 走堆 __alloc */
                int esz = type_size(t->elem);
                int cnt = (t->size && t->size->kind == MCN_INT_LIT)
                          ? (int)((struct mc_int_lit *)t->size)->value : -1;
                if (cnt > 0) {
                    /* 定长数组也带 8 字节「元素个数」头（与运行时数组/字符串常量一致），
                     * 这样 `foreach` 在只拿到数组视图（局部变量 / 字段 / 形参）时也能取到长度 */
                    int off = alloc_anon(f, 8 + esz * cnt);
                    bfmt(b, "    mov qword ptr [rbp%+d], %d\n", off, cnt);
                    bfmt(b, "    lea rax, [rbp%+d]\n", off + 8);
                    if (type_element_needs_release(t)) {
                        /* 拥有类元素：清零元素槽（8B 指针），保证未赋值槽为 0，出作用域逐元素释放时可安全跳过 */
                        int z = g_seq++;
                        bfmt(b, "    mov ecx, %d\n", cnt);
                        bfmt(b, "    lea rdi, [rbp%+d]\n", off + 8);
                        bfmt(b, ".Lz%d:\n", z);
                        braw(b, "    mov qword ptr [rdi], 0\n");
                        braw(b, "    add rdi, 8\n");
                        braw(b, "    sub rcx, 1\n");
                        bfmt(b, "    jnz .Lz%d\n", z);
                    }
                } else if (t->size && t->size->kind != MCN_INT_LIT) {
                    /* 运行时长度：求 e → rax，堆上分配 esz*e+8，块首存 e，返回 块首+8
                     * 长度非负、乘法按 64 位、分配失败显式失败（负长度/32 位溢出/`__alloc` 返回 0
                     * 都会让后续清零循环写出分配之外 → SIGSEGV） */
                    int loom = g_seq++;
                    gen_expr(b, f, t->size);
                    braw(b, "    test eax, eax\n");
                    bfmt(b, "    js .Lo%d\n", loom);
                    braw(b, "    push rax\n");                 /* 暂存 e */
                    bfmt(b, "    imul rax, rax, %d\n", esz);
                    braw(b, "    add rax, 8\n");
                    braw(b, "    mov rdi, rax\n");
                    braw(b, "    call __alloc\n");
                    braw(b, "    pop rdx\n");                  /* 取回 e */
                    braw(b, "    test rax, rax\n");
                    bfmt(b, "    jz .Lo%d\n", loom);
                    braw(b, "    mov [rax], rdx\n");            /* 块首存元素个数 */
                    braw(b, "    add rax, 8\n");                /* 数组指针 */
                    if (type_element_needs_release(t)) {
                        /* 拥有类元素：清零元素槽（8B 指针），保证未赋值槽为 0，销毁时可安全跳过 */
                        int z = g_seq++;
                        braw(b, "    mov rcx, rdx\n");
                        braw(b, "    lea rdi, [rax]\n");
                        bfmt(b, ".Lz%d:\n", z);
                        braw(b, "    test rcx, rcx\n");
                        bfmt(b, "    jz .Lzd%d\n", z);
                        braw(b, "    mov qword ptr [rdi], 0\n");
                        braw(b, "    add rdi, 8\n");
                        braw(b, "    sub rcx, 1\n");
                        bfmt(b, "    jnz .Lz%d\n", z);
                        bfmt(b, ".Lzd%d:\n", z);
                    }
                    bfmt(b, "    jmp .Lod%d\n", loom);
                    bfmt(b, ".Lo%d:\n", loom);
                    bfmt(b, "    mov r8d, %d\n", (int)x->base.loc.line);
                    braw(b, "    call __oom\n");
                    bfmt(b, ".Lod%d:\n", loom);
                } else {
                    braw(b, "    xor eax, eax\n");             /* new Type[] 空数组 */
                }
                break;
            }
            if (t && t->tkind == MT_PRIMARY) {
                const char *cn = class_type_name(t);
                struct cg_class *c = find_class(cn);
                if (c) {
                    /* 对象分配：
                     *  拥有类型（普通 class）→ 堆分配 __alloc，可跨函数按值返回/move，退出作用域 __free
                     *  复制类型（`copy class`）→ 栈上分配（值语义，不追踪/释放） */
                    /* 选中的构造器：sema 的 resolved_ctor 优先；无解析结果时
                     * 回退「类声明的第一个构造器」（合成/内建路径）
                     * 有构造器就调用（零参构造器也一样；`Type(args)` 构造调用走此路径） */
                    const struct mc_node *nctor = x->resolved_ctor;
                    if (nctor && nctor->kind != MCN_CONSTRUCTOR) nctor = NULL;
                    struct mc_class *cc = find_mc_class(cn);
                    if (nctor && cc) {
                        /* 泛型特化：resolved_ctor 指向声明成员（形参含类型参数 T），
                         * 宽度/所有权判定改用目标类克隆成员的形参（类型已替换） */
                        const struct mc_node *act = class_ctor_by_sig(cc, member_sig_text_of(nctor));
                        if (act) nctor = act;
                    }
                    if (!nctor && cc) nctor = class_first_ctor(cc);
                    int has_ctor = (nctor != NULL) || (x->args != NULL);
                    int thisoff = -1;
                    /* 复制类型也走堆分配：栈对象一旦所在栈帧结束即悬空，而复制类型的值
                     * 常被存进字段 / 跨函数传递（`this.in = new Inner(w)`、`return new H(i)`）
                     * 直接由 `new` 初始化的复制类型变量会接管该块并在作用域退出时释放（见 VAR_DECL） */
                    bfmt(b, "    mov edi, %d\n", c->alloc_size);   /* 注：用 32 位 mov；elf 汇编器 64 位 mov reg,imm 路径不完整 */
                    braw(b, "    call __alloc\n");
                    int lnoom = g_seq++;
                    braw(b, "    test rax, rax\n");
                    bfmt(b, "    jz .Lo%d\n", lnoom);
                    int ctorf = -1;
                    if (has_ctor) {
                        thisoff = alloc_anon(f, 8);
                        bfmt(b, "    mov [rbp%+d], rax\n", thisoff);
                        /* 构造器抛出的部分清理帧：异常回绕到本帧时释放「已构造」的拥有字段并 __free 对象块
                         * （用户析构不执行 —— 对象未构造完成） */
                        ctorf = g_seq++;
                        f->frame_pushes++;
                        braw(b, "    sub rsp, 32\n");
                        bfmt(b, "    mov rax, %s\n", frame_slot_ref(0));
                        braw(b, "    mov [rsp], rax\n");
                        braw(b, "    mov [rsp+8], rbp\n");
                        bfmt(b, "    lea rax, [rip + __ctorf_%d]\n", ctorf);
                        braw(b, "    mov [rsp+16], rax\n");
                        braw(b, "    mov rax, rsp\n");
                        bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                        {
                            const char *pl = ensure_partial(c);
                            int cfd = g_seq++;
                            bfmt(&f->land, "__ctorf_%d:\n", ctorf);
                            braw(&f->land, "    mov rbp, [rdi+8]\n");
                            bfmt(&f->land, "    mov rdi, [rbp%+d]\n", thisoff);
                            braw(&f->land, "    test rdi, rdi\n");
                            bfmt(&f->land, "    jz .Lcfd%d\n", cfd);
                            bfmt(&f->land, "    call %s\n", pl);
                            bfmt(&f->land, "    mov rdi, [rbp%+d]\n", thisoff);
                            braw(&f->land, "    call __free\n");
                            bfmt(&f->land, ".Lcfd%d:\n", cfd);
                            braw(&f->land, "    jmp __throw_clean\n");
                        }
                        bfmt(b, "    mov rax, [rbp%+d]\n", thisoff);   /* 恢复 rax = 对象指针（写虚表用） */
                    }
                    /* 设置虚表指针，并清零「拥有字段掩码」 */
                    bfmt(b, "    lea rcx, [%s]\n", vt_sym(cn));
                    bfmt(b, "    mov [rax], rcx\n");
                    {   /* 动态 drop 指针固定在 [8]（外部类用元数据符号；未知则 0 → 退路） */
                        const char *ds = drop_sym(cn);
                        if (ds) { bfmt(b, "    lea rcx, [%s]\n", ds); braw(b, "    mov [rax+8], rcx\n"); }
                        else braw(b, "    mov qword ptr [rax+8], 0\n");
                    }
                    emit_zero_payload(b, c->fields_size);
                    if (c->has_mask) bfmt(b, "    mov qword ptr [rax%+d], 0\n", c->mask_offset);
                    if (has_ctor) {
                        /* `this` 已存进 thisoff 槽位（调用前 `mov rdi, [slot]`），不再压栈 */
                        int nargs = 0;
                        struct mc_node *args[MC_MAX_ARGS];
                        int i = 0;
                        for (struct mc_node *a = x->args; a && i < MC_MAX_ARGS; a = a->next) args[i++] = a;
                        nargs = i;
                        /* 构造器实参按值交出所有权（形参为带析构类 或 无析构拥有类，含泛型特化类）→ 调用后置 0 */
                        struct cg_var *cmv[MC_MAX_ARGS];
                        int cpmove[MC_MAX_ARGS];     /* 实参 k 是否为 place move */
                        int cargw[MC_MAX_ARGS];      /* 实参 k 的浮点宽度（按形参宽度规范） */
                        int cargi[MC_MAX_ARGS];      /* 实参 k 的整数宽度 */
                        const struct mc_type *ctor_pt[MC_MAX_ARGS];   /* 实参 k 的形参类型（用户定义转换用） */
                        int ncmv = 0;
                        {
                            /* 形参表取自**选中的**构造器（覆盖泛型特化类：nctor 来自
                             * find_mc_class(cn) 的克隆成员，类型已按实参替换） */
                            const struct mc_node *cparams = nctor
                                ? ((const struct mc_member *)nctor)->params : NULL;
                            const struct mc_node *pp = cparams;
                            for (int k = 0; k < nargs; k++) {
                                const struct mc_type *pt2 = pp ? ((struct mc_param *)pp)->type : NULL;
                                cpmove[k] = arg_is_move_out(f, args[k], pt2);
                                cargw[k] = float_type_width(pt2);
                                if (!cargw[k]) cargw[k] = expr_float_width(f, args[k]);
                                cargi[k] = (pt2 && int_type_width(pt2) >= 8) ? 8 : 4;
                                ctor_pt[k] = pt2;
                                if (pt2 && args[k]->kind == MCN_IDENT &&
                                    (type_has_dtor(pt2) || type_is_owned_cls(pt2))) {
                                    struct cg_var *mv = find_var(f, ((struct mc_ident *)args[k])->name);
                                    if (mv && var_owns(mv) && ncmv < MC_MAX_ARGS) cmv[ncmv++] = mv;
                                }
                                if (pp) pp = pp->next;
                            }
                        }
                        /* 复制类型临时量实参（`new X(new C(i))`）：构造器返回后由调用方释放 */
                        int cctmp[MC_MAX_ARGS];
                        for (int k = 0; k < nargs; k++)
                            cctmp[k] = (!cpmove[k] && arg_is_fresh_copy(f, args[k])) ? alloc_anon(f, 8) : -1;
                        /* 临时数组实参（含数组字面量）：构造器返回后由调用方释放（数组形参是借用视图）
                         * 拥有类元素字面量也走这里（修 `new Box(new P[]{...})` 的块泄漏） */
                        int catmp[MC_MAX_ARGS];
                        const struct mc_type *catmp_t[MC_MAX_ARGS];
                        for (int k = 0; k < nargs; k++) {
                            catmp[k] = -1;
                            catmp_t[k] = NULL;
                            if (cpmove[k]) continue;
                            const struct mc_type *at2 = expr_type(f, args[k]);
                            if (!at2 || at2->tkind != MT_ARRAY) continue;
                            if (cg_temp_array_kind(args[k], 4) == 1) {
                                catmp[k] = alloc_anon(f, 8);
                                catmp_t[k] = at2;
                            }
                        }
                        /* 构造器实参同样按 SysV 走「先求值到临时槽 → 分配寄存器 → 溢出按实参顺序压栈」 */
                        int cslot[MC_MAX_ARGS];
                        for (int k = 0; k < nargs; k++) cslot[k] = alloc_anon(f, 8);
                        for (int k = 0; k < nargs; k++) {
                            if (cargw[k]) {
                                gen_float_expr(b, f, args[k], cargw[k]);
                                bfmt(b, "    mov qword ptr [rbp%+d], 0\n", cslot[k]);
                                if (cargw[k] == 4) bfmt(b, "    movss [rbp%+d], xmm0\n", cslot[k]);
                                else bfmt(b, "    movsd [rbp%+d], xmm0\n", cslot[k]);
                            } else {
                                if (cpmove[k]) emit_move_out_expr(b, f, args[k]);
                                else if (!emit_user_conv(b, f, args[k], ctor_pt[k])) gen_int_expr(b, f, args[k], cargi[k]);
                                if (cctmp[k] != -1) bfmt(b, "    mov [rbp%+d], rax\n", cctmp[k]);
                                if (catmp[k] != -1) bfmt(b, "    mov [rbp%+d], rax\n", catmp[k]);
                                bfmt(b, "    mov [rbp%+d], rax\n", cslot[k]);
                            }
                        }
                        int ireg = 1, xreg = 0, nstack = 0;   /* rdi 留给 this */
                        const char *iregs[6] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
                        const char *xregs[8] = {"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7"};
                        int cstack[MC_MAX_ARGS];
                        for (int k = 0; k < nargs; k++) {
                            if (cargw[k]) {
                                if (xreg < 8) bfmt(b, "    movsd %s, [rbp%+d]\n", xregs[xreg], cslot[k]);
                                else cstack[nstack++] = k;
                                xreg++;
                            } else {
                                if (ireg < 6) bfmt(b, "    mov %s, [rbp%+d]\n", iregs[ireg], cslot[k]);
                                else cstack[nstack++] = k;
                                ireg++;
                            }
                        }
                        int cpad = nstack % 2;
                        for (int ti = 0; ti < cpad; ti++) braw(b, "    push 0\n");
                        for (int ti = nstack - 1; ti >= 0; ti--) {
                            bfmt(b, "    mov rax, [rbp%+d]\n", cslot[cstack[ti]]);
                            braw(b, "    push rax\n");
                        }
                        bfmt(b, "    mov rdi, [rbp%+d]\n", thisoff);   /* this（对象指针在槽里，不压栈） */
                        /* 构造器实参按值移交：同样在 **call 之前**清空源槽（构造器抛出时
                         * 形参在 callee 的异常回绕里析构，源槽仍非 0 会双释放） */
                        for (int j = 0; j < ncmv; j++) null_var(b, cmv[j]);
                        emit_ctor_call_sym(b, csym(cn), nctor);
                        if (nstack + cpad) bfmt(b, "    add rsp, %d\n", (nstack + cpad) * 8);
                        /* 实验：暂时不释放（下面确认根本原因后再定） */
                        (void)catmp_t;
                        /* 释放按值传入的复制类型临时量（对象指针稍后重新取回，无需保护 rax） */
                        for (int k = 0; k < nargs; k++) {
                            if (cctmp[k] == -1) continue;
                            int sk = g_seq++;
                            bfmt(b, "    mov rdi, [rbp%+d]\n", cctmp[k]);
                            braw(b, "    test rdi, rdi\n");
                            bfmt(b, "    jz .Lcc%d\n", sk);
                            braw(b, "    call __free\n");
                            bfmt(b, ".Lcc%d:\n", sk);
                        }
                        if (ctorf >= 0) {   /* 构造器正常返回：弹出部分清理帧 */
                            braw(b, "    mov rax, [rsp]\n");
                            bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                            braw(b, "    add rsp, 32\n");
                        }
                        bfmt(b, "    mov rax, [rbp%+d]\n", thisoff);   /* 重新取对象指针（堆） */
                    }
                    bfmt(b, "    jmp .Lod%d\n", lnoom);
                    bfmt(b, ".Lo%d:\n", lnoom);
                    bfmt(b, "    mov r8d, %d\n", (int)x->base.loc.line);
                    braw(b, "    call __oom\n");
                    bfmt(b, ".Lod%d:\n", lnoom);
                    break;
                }
            }
            /* 走到这里 = `new` 的目标既非数组也非已解析的类（例如泛型实例化缺失）→ 硬报错，
             * 返回 0 会在运行期变成空指针崩溃 */
            fprintf(stderr, "codegen error: cannot resolve class in 'new %s' (missing generic instantiation?)\n",
                    (t && t->tkind == MT_PRIMARY && t->name) ? t->name : "<unknown>");
            g_cg_error = 1;
            braw(b, "    xor eax, eax\n");
            break;
        }
        case MCN_THIS: case MCN_SUPER: {   /* super 指向同一对象（父类字段是同一对象的前缀） */
            struct cg_var *v = find_var(f, "this");
            if (v) bfmt(b, "    mov rax, [rbp%+d]\n", v->offset);
            break;
        }
        case MCN_NS_MEMBER: {
            const struct mc_memberx *m = (const struct mc_memberx *)n;
            if (m->resolved_global && m->resolved_global->kind == MCN_GLOBAL) {
                load_global_value(b, (const struct mc_global *)m->resolved_global);
                break;
            }
            break;
        }
        case MCN_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            /* `Color.Red`（枚举常量）：对象是**类型名**而非值 → 取编译期发射的静态单例地址 */
            {
                const char *en = enum_prefix(m->obj);
                if (en) {
                    /* 常量实例在**声明它的枚举**里发射（继承来的常量用父枚举的单例）
                     * **库里的枚举**跨单元引用：`.LEN_*` 是本地标签（不进符号表）⇒ 链接
                     * 不到；库为导出枚举额外发全局符号 `<枚举>$<常量>`，这里按需切名 */
                    const char *owner = enum_const_owner(en, m->name);
                    struct mc_class *oc = find_mc_class(owner);
                    if (oc && oc->base.is_external)
                        bfmt(b, "    lea rax, [%s$%s]\n", csym(owner), m->name);
                    else
                        bfmt(b, "    lea rax, [.LEN_%s_%s]\n", csym(owner), m->name);
                    break;
                }
            }
            /* 字段访问：解析对象表达式的类 → 字段偏移；对象指针经 gen_expr 得到（支持嵌套 / 下标 / 调用结果） */
            const char *cls = expr_class(f, m->obj);
            struct cg_class *c = cls ? find_class(cls) : NULL;
            struct cg_field *fd = c ? find_field(c, m->name) : NULL;
            if (fd) {
                int ffloat = fd->type_name && (strcmp(fd->type_name, "f32") == 0 || strcmp(fd->type_name, "f64") == 0);
                /* 对象表达式是**按值返回的拥有对象**（`f().field` / `new A().field`）：读完字段后销毁该临时对象
                 * 拥有类字段不在此列（普通读取不移动字段所有权，销毁会与读者重复释放） */
                int fown_class = fd->type_name && find_class(fd->type_name) && !class_is_copy(fd->type_name);
                int want_tmp = !fown_class &&
                               ((m->obj->kind == MCN_CALL || m->obj->kind == MCN_NEW) &&
                                expr_is_owning_class(f, m->obj));
                /* 临时拥有对象的生命周期延长到**所在块作用域结束**：读完字段立即
                 * 销毁时 `make().arr[0]` 的数组字段视图指向已释放块（known-issue）；登记为隐式
                 * 局部变量后：正常路径随作用域析构、异常路径由块清理 handler 释放 */
                int tmpoff = -1;
                if (want_tmp) {
                    const struct mc_type *tt = expr_type(f, m->obj);
                    char nm[40];
                    snprintf(nm, sizeof nm, "__tmprecv%d", g_seq++);
                    struct cg_var *tv = add_var(f, nm, 8, class_type_name(tt), tt);
                    tv->needs_dtor = type_has_dtor(tt);
                    tv->is_owned_cls = type_is_owned_cls(tt);
                    tv->alive = 1;
                    tmpoff = tv->offset;
                }
                gen_expr(b, f, m->obj);          /* 对象指针 → rax */
                emit_nil_check(b, "rax", m->obj->loc.line);
                if (tmpoff != -1) bfmt(b, "    mov [rbp%+d], rax\n", tmpoff);
                if (ffloat) {
                    if (fd->size == 4) bfmt(b, "    movss xmm0, [rax%+d]\n", fd->offset);
                    else bfmt(b, "    movsd xmm0, [rax%+d]\n", fd->offset);
                } else if (fd->is_array && fd->arr_type && fd->arr_type->size) {
                    /* 定长数组字段（`self s32[3] a;`）：元素**内联**在对象里，非视图指针
                     * ⇒ 取字段**地址**，不像 `T[]` 字段那样「加载」
                     * 按普通字段加载时首个元素值被当地址 ⇒
                     * `this.a[i]` 的读与写**都**段错误（exit 139）；仅 `new` 正常 */
                    bfmt(b, "    lea rax, [rax%+d]\n", fd->offset);
                } else {
                    int fsgn = int_name_is_signed(fd->type_name);
                    switch (fd->size) {
                        case 1: bfmt(b, "    %s eax, byte ptr [rax%+d]\n", fsgn ? "movsx" : "movzx", fd->offset); break;
                        case 2: bfmt(b, "    %s eax, word ptr [rax%+d]\n", fsgn ? "movsx" : "movzx", fd->offset); break;
                        case 4: bfmt(b, "    mov eax, [rax%+d]\n", fd->offset); break;
                        default: bfmt(b, "    mov rax, [rax%+d]\n", fd->offset); break;
                    }
                }

            }
            break;
        }
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            /* 元素宽度用**集合表达式的静态类型**求（`expr_type`）：
             * 只在集合是裸标识符时才知道元素宽度，其余（`obj.arr[i]` / `this.arr[i]` /
             * `a[i][j]` / 数组形参……）一律按 4 字节 → `char[]` 字段下标会读错 4 字节 */
            int esz = 4, isf = 0;
            const struct mc_type *at = expr_type(f, x->obj);
            if (at && (at->tkind == MT_ARRAY || at->tkind == MT_PTR) && at->elem) {
                esz = type_size(at->elem);
                isf = type_is_float(at->elem);
            }
            int iw = expr_int_width(f, x->idx);
            gen_expr(b, f, x->obj);            /* 基址 → rax */
            braw(b, "    push rax\n");
            gen_int_expr(b, f, x->idx, iw);    /* 下标 */
            braw(b, "    pop rcx\n");
            if (at && at->tkind == MT_ARRAY)   /* 静态长度用常量比较；运行时长度用长度头 */
                emit_bounds_check_ex(b, !expr_unsigned(f, x->idx), (int)x->base.loc.line,
                                     static_array_len(at));
            if (iw == 8) bfmt(b, "    imul rax, rax, %d\n", esz);
            else bfmt(b, "    imul eax, eax, %d\n", esz);
            bfmt(b, "    add rax, rcx\n");     /* rax = &a[i] */
            if (isf) {
                if (esz == 4) braw(b, "    movss xmm0, [rax]\n");
                else braw(b, "    movsd xmm0, [rax]\n");
            } else {
                switch (esz) {
                    case 1: braw(b, "    movzx eax, byte ptr [rax]\n"); break;
                    case 2: braw(b, "    movzx eax, word ptr [rax]\n"); break;
                    case 4: braw(b, "    mov eax, [rax]\n"); break;
                    default: braw(b, "    mov rax, [rax]\n"); break;
                }
            }
            break;
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            if (u->op == OP_INC || u->op == OP_DEC) {
                /* 前缀自增/自减：结果为新值 */
                emit_incdec(b, f, u->operand, u->op == OP_INC ? 1 : -1, 0);
                break;
            }
            if (u->op == OP_NOT) {
                /* 逻辑非：按操作数宽度判定零值后取反 */
                gen_expr(b, f, u->operand);
                gen_test_zero(b, f, u->operand);
                braw(b, "    sete al\n    movzx eax, al\n");
                break;
            }
            if (u->op == OP_TILDE) {
                /* 按位取反 */
                int w = expr_int_width(f, u->operand);
                gen_int_expr(b, f, u->operand, w);
                bfmt(b, "    not %s\n", (w == 8) ? "rax" : "eax");
                break;
            }
            if (u->op == OP_STAR) {
                /* 解引用（规范 3.3 两套语义）：
                 *  - `T&`：引用即对象地址 ⇒ `*r` 是**恒等**（文档表格「解引用引用」）
                 *    一律按 C 语义 `mov rax,[r]` 读时，`(*r).v` / `A& x = *r` 都会读到
                 *    对象首字（虚表指针）——`(*p).v` 得到 0
                 *  - `T*` 且 T 为普通类：`&obj` 已是对象地址（与 `T&` 表示一致），同样恒等
                 *  - 其它（基础类型/枚举/数组/复制类）保持 C 语义按宽度取值 */
                const struct mc_type *pt = expr_type(f, u->operand);
                const struct mc_type *elt = (pt && (pt->tkind == MT_PTR || pt->tkind == MT_REF)) ? pt->elem : NULL;
                const char *etn = (elt && elt->tkind == MT_PRIMARY) ? class_type_name(elt) : NULL;
                int elt_managed = etn && find_class(etn) && !class_is_copy(etn) && !class_is_enum(etn);
                if (pt && (pt->tkind == MT_REF || (pt->tkind == MT_PTR && elt_managed))) {
                    gen_expr(b, f, u->operand);             /* 引用/类指针：地址本身就是值 */
                    break;
                }
                int sz = elt ? type_size(elt) : 8;
                gen_expr(b, f, u->operand);                 /* 指针 → rax */
                if (elt && type_is_float(elt)) {
                    if (sz == 4) braw(b, "    movss xmm0, [rax]\n");
                    else braw(b, "    movsd xmm0, [rax]\n");
                } else if (!int_type_unsigned(elt)) {
                    if (sz == 1) braw(b, "    movsx eax, byte ptr [rax]\n");
                    else if (sz == 2) braw(b, "    movsx eax, word ptr [rax]\n");
                    else if (sz == 4) braw(b, "    mov eax, [rax]\n");
                    else braw(b, "    mov rax, [rax]\n");
                } else {
                    if (sz == 1) braw(b, "    movzx eax, byte ptr [rax]\n");
                    else if (sz == 2) braw(b, "    movzx eax, word ptr [rax]\n");
                    else if (sz == 4) braw(b, "    mov eax, [rax]\n");
                    else braw(b, "    mov rax, [rax]\n");
                }
                break;
            }
            if (u->op == OP_AMP) {
                /* 取引用：类对象（堆指针）直接取其指针；其它取变量地址（栈槽） */
                if (u->operand->kind == MCN_IDENT) {
                    struct cg_var *ov = find_var(f, ((struct mc_ident *)u->operand)->name);
                    if (ov) {
                        const char *tn = class_type_name(ov->type);
                        /* 类实例：`&p` = 对象指针（借用该对象）
                         * 枚举**不算**：枚举值只是编译期单例的指针，借用它没有意义，
                         * 而 `&e` 取「变量自身地址」才能当出参用（`Tok* out` + `*out = X`） */
                        int is_obj = tn && find_class(tn) && !class_is_copy(tn) && !class_is_enum(tn);
                        if (is_obj) load_var(b, ov);
                        else bfmt(b, "    lea rax, [rbp%+d]\n", ov->offset);
                    } else {
                        const struct mc_global *gg = global_of_ident((const struct mc_ident *)u->operand);
                        if (gg) emit_global_addr(b, gg);
                        else braw(b, "    xor eax, eax\n");
                    }
                } else if (u->operand->kind == MCN_MEMBER || u->operand->kind == MCN_NS_MEMBER ||
                           u->operand->kind == MCN_INDEX ||
                           (u->operand->kind == MCN_UNARY && ((struct mc_unary *)u->operand)->op == OP_STAR)) {
                    /* 规范 3.3 的两套语义：**普通类型**（类实例）的 `&place` 是借用（=对象指针，
                     * 与变量情形一致）；**基础类型/指针/数组**的 `&place` 是 C 取地址
                     * 一律落到 gen_expr 时基础类型字段取到的是**值**当地址（`&this.n` 段错误） */
                    const struct mc_type *ot = expr_type(f, u->operand);
                    const char *ok = (ot && ot->tkind == MT_PRIMARY) ? class_type_name(ot) : NULL;
                    int is_obj = ok && find_class(ok) && !class_is_copy(ok) && !class_is_enum(ok);
                    if (is_obj) gen_expr(b, f, u->operand);
                    else emit_lvalue_addr(b, f, u->operand);
                } else {
                    gen_expr(b, f, u->operand);
                }
            } else if (u->op == OP_MINUS) {
                if (expr_float(f, u->operand)) {
                    int w = expr_float_width(f, u->operand);
                    gen_expr(b, f, u->operand);
                    if (w == 4) braw(b, "    xorps xmm1, xmm1\n    subss xmm1, xmm0\n    movss xmm0, xmm1\n");
                    else braw(b, "    xorpd xmm1, xmm1\n    subsd xmm1, xmm0\n    movsd xmm0, xmm1\n");
                } else {
                    int w = expr_int_width(f, u->operand);
                    gen_int_expr(b, f, u->operand, w);
                    bfmt(b, "    neg %s\n", (w == 8) ? "rax" : "eax");
                }
            } else {
                gen_expr(b, f, u->operand);
            }
            break;
        }
        case MCN_POSTFIX: {
            /* 后缀自增/自减：结果为旧值 */
            struct mc_unary *u = (struct mc_unary *)n;
            emit_incdec(b, f, u->operand, u->op == OP_INC ? 1 : -1, 1);
            break;
        }
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            int w = (expr_float_width(f, t->a) == 8 || expr_float_width(f, t->b) == 8) ? 8 : 4;
            if (!expr_float(f, t->a) && !expr_float(f, t->b)) w = 0;
            gen_expr(b, f, t->cond);
            gen_test_zero(b, f, t->cond);
            int lfalse = new_label(), lend = new_label();
            bfmt(b, "    jz .L%d\n", lfalse);
            if (w) gen_float_expr(b, f, t->a, w);
            else {
                int iw = (expr_int_width(f, t->a) == 8 || expr_int_width(f, t->b) == 8) ? 8 : 4;
                gen_int_expr(b, f, t->a, iw);
            }
            bfmt(b, "    jmp .L%d\n", lend);
            bfmt(b, ".L%d:\n", lfalse);
            if (w) gen_float_expr(b, f, t->b, w);
            else {
                int iw = (expr_int_width(f, t->a) == 8 || expr_int_width(f, t->b) == 8) ? 8 : 4;
                gen_int_expr(b, f, t->b, iw);
            }
            bfmt(b, ".L%d:\n", lend);
            break;
        }
        default:
            break;
    }
}

/* 循环/switch 入口记账：break/continue 先写恢复标记，loop_finish 按循环内已发射帧与恢复点决定是否回填
 * 快照保存 rsp 与 __cleanup_top，跳越带运行时框的块/异常作用域时用它恢复栈与清理链 */
static void loop_save(struct buf *b, struct cg_func *f, struct cg_loop *l)
{
    l->fin_depth = f->fin_depth;   /* 进入循环时的 finally 栈深度（break/continue 过滤用） */
    l->vars_at_entry = f->vars;    /* 进入循环时的变量表头：break/continue 只析构**更内层**作用域的变量 */
    l->id = g_seq++;
    l->frame_base = f->frame_pushes;
    struct cg_loop_meta *m = (struct cg_loop_meta *)calloc(1, sizeof *m);
    m->id = l->id;
    m->next = f->loop_metas;
    f->loop_metas = m;
    l->meta = m;
    bfmt(b, "    __LOOP_SNAPSHOT_%d__\n", l->id);
}
static void loop_restore(struct buf *b, struct cg_loop *l)
{
    l->meta->restores++;
    bfmt(b, "    __LOOP_RESTORE_%d__\n", l->id);
}
/* 循环结束：有恢复点且循环内发射过清理/异常帧时分配两个隐藏槽并标记回填 */
static void loop_finish(struct cg_loop *l, struct cg_func *f)
{
    struct cg_loop_meta *m = l->meta;
    if (!m || m->restores == 0 || f->frame_pushes == l->frame_base) return;
    struct cg_var *rs = add_var(f, "__lrsp", 8, NULL, NULL);
    struct cg_var *cs = add_var(f, "__lcln", 8, NULL, NULL);
    m->rsp_off = rs->offset;
    m->cln_off = cs->offset;
    m->needs_restore = 1;
}
/* 循环快照标记回填：占位标记替换为快照/恢复指令或删除 */
static void patch_loop_markers(struct buf *b, struct cg_func *f)
{
    if (!b || !b->s) return;
    for (struct cg_loop_meta *m = f->loop_metas; m; m = m->next) {
        char mark[64], repl[256];
        snprintf(mark, sizeof mark, "    __LOOP_SNAPSHOT_%d__\n", m->id);
        if (m->needs_restore)
            snprintf(repl, sizeof repl,
                     "    mov [rbp%+d], rsp\n"
                     "    mov rax, %s\n"
                     "    mov [rbp%+d], rax\n",
                     m->rsp_off, frame_slot_ref(0), m->cln_off);
        else repl[0] = 0;
        buf_replace_all(b, mark, repl);
        snprintf(mark, sizeof mark, "    __LOOP_RESTORE_%d__\n", m->id);
        if (m->needs_restore)
            snprintf(repl, sizeof repl,
                     "    mov rsp, [rbp%+d]\n"
                     "    mov rax, [rbp%+d]\n"
                     "    mov %s, rax\n",
                     m->rsp_off, m->cln_off, frame_slot_ref(0));
        else repl[0] = 0;
        buf_replace_all(b, mark, repl);
    }
}

/* 生成语句 */
static void gen_stmt(struct buf *b, struct cg_func *f, const struct mc_node *n)
{
    if (!n) return;
    if (f->depth >= MC_CG_MAX_DEPTH) {
        fprintf(stderr, "codegen error: statement nesting too deep (limit %d)\n", MC_CG_MAX_DEPTH);
        g_cg_error = 1;
        return;
    }
    f->depth++;
    emit_dbg_loc(b, n);
    gen_stmt_inner(b, f, n);
    f->depth--;
}

static void gen_stmt_inner(struct buf *b, struct cg_func *f, const struct mc_node *n)
{
    if (!n) return;
    switch (n->kind) {
        case MCN_BLOCK: {
            struct mc_block *x = (struct mc_block *)n;
            /* 块清理帧按本作用域直接拥有的变量决定是否回填 */
            scope_push(b, f);
            for (struct mc_node *s = x->body; s; s = s->next) gen_stmt(b, f, s);
            scope_pop(b, f);
            break;
        }
        case MCN_IF: {
            struct mc_if *x = (struct mc_if *)n;
            gen_expr(b, f, x->cond);
            gen_test_zero(b, f, x->cond);
            int l = new_label();
            bfmt(b, "    jz .L%d\n", l);
            gen_stmt(b, f, x->then_body);
            if (x->else_body) {
                int lend = new_label();
                bfmt(b, "    jmp .L%d\n", lend);
                bfmt(b, ".L%d:\n", l);
                gen_stmt(b, f, x->else_body);
                bfmt(b, ".L%d:\n", lend);
            } else {
                bfmt(b, ".L%d:\n", l);
            }
            break;
        }
        case MCN_WHILE: {
            struct mc_while *x = (struct mc_while *)n;
            int lstart = new_label();
            int lend = new_label();
            struct cg_loop loop = { lend, lstart, 0, NULL, f->loops, 0, NULL, 0, 0, NULL };
            f->loops = &loop;
            loop_save(b, f, &loop);
            bfmt(b, ".L%d:\n", lstart);
            gen_expr(b, f, x->cond);
            gen_test_zero(b, f, x->cond);
            bfmt(b, "    jz .L%d\n", lend);
            gen_stmt(b, f, x->body);
            loop_finish(&loop, f);
            bfmt(b, "    jmp .L%d\n", lstart);
            bfmt(b, ".L%d:\n", lend);
            f->loops = loop.next;
            break;
        }
        case MCN_FOR: {
            struct mc_for *x = (struct mc_for *)n;
            /* init 里声明的变量作用域限于该 for（与 sema 一致）：嵌套 for 复用同名变量时
             * 不解析到外层槽（没有独立作用域时内层 i 覆盖外层 i 的值） */
            scope_push(b, f);
            if (x->init) gen_stmt(b, f, x->init);
            int lstart = new_label();
            int lstep = new_label();
            int lend = new_label();
            struct cg_loop loop = { lend, lstep, 0, NULL, f->loops, 0, NULL, 0, 0, NULL };
            f->loops = &loop;
            loop_save(b, f, &loop);
            bfmt(b, ".L%d:\n", lstart);
            if (x->cond) {
                gen_expr(b, f, x->cond);
                gen_test_zero(b, f, x->cond);
                bfmt(b, "    jz .L%d\n", lend);
            }
            gen_stmt(b, f, x->body);
            loop_finish(&loop, f);
            bfmt(b, ".L%d:\n", lstep);
            if (x->step) gen_expr(b, f, x->step);
            bfmt(b, "    jmp .L%d\n", lstart);
            bfmt(b, ".L%d:\n", lend);
            f->loops = loop.next;
            scope_pop(b, f);
            break;
        }
        case MCN_FOREACH: {
            struct mc_foreach *x = (struct mc_foreach *)n;
            /* 元素变量作用域限于该 loop（与 sema 一致）；外层同名变量会被内层元素槽遮蔽，
             * 循环后读取外层变量得到的是最后一个元素值 */
            scope_push(b, f);
            struct mc_vardecl *v = (struct mc_vardecl *)x->var;
            /* 确定集合的数组类型（变量声明或 new Type[size]） */
            const struct mc_type *at = NULL;
            int varcount = 0;
            if (x->col->kind == MCN_IDENT) {
                struct mc_ident *cid = (struct mc_ident *)x->col;
                struct cg_var *cv = find_var(f, cid->name);
                if (cv) { at = cv->type; varcount = cv->count; }
                else if (cid->resolved_global && cid->resolved_global->kind == MCN_GLOBAL) {
                    const struct mc_global *gg = (const struct mc_global *)cid->resolved_global;
                    at = gg->type;
                    varcount = (at && at->tkind == MT_ARRAY) ? (gg->array_len > 0 ? gg->array_len : -1) : 0;
                }
                else if (cid->bare_field) {
                    /* 规范 7.11：裸字段名 → `this.<字段>`（数组字段的 foreach 会整段跳过循环体） */
                    const struct cg_field *bf = bare_field_of(f, cid);
                    if (bf && bf->is_array) at = bf->arr_type;
                }
            } else if (x->col->kind == MCN_NEW) {
                at = (struct mc_type *)((struct mc_new *)x->col)->type;
            } else {
                /* 其它集合表达式（成员 `this.text`、字符串常量、下标、参数……）：用静态类型定元素宽度，
                 * 长度一律从数组头 [base-8] 读（字符串常量与 `new T[...]` 都带长度头） */
                at = expr_type(f, x->col);
                /* `foreach (T v in iterable)` 经 sema 归一成 `coll.__iteration()`
                 * 接口/泛型静态类型下 callee_ret_type 可能给不出元素类型 ⇒ 按受体的
                 * iteration 声明补一次（沿类与 implements 链找） */
                if (!at && x->col->kind == MCN_CALL) {
                    const struct mc_call *cc = (const struct mc_call *)x->col;
                    if (cc->fn && cc->fn->kind == MCN_MEMBER &&
                        strcmp(((const struct mc_memberx *)cc->fn)->name, "__iteration") == 0) {
                        const char *rcn = expr_class(f, ((const struct mc_memberx *)cc->fn)->obj);
                        struct mc_class *rcl = rcn ? find_mc_class(rcn) : NULL;
                        if (!rcl) {
                            /* 集合表达式的静态类型（`Iterable<s32>`）→ 取类身份 */
                            const struct mc_type *rct = expr_type(f, ((const struct mc_memberx *)cc->fn)->obj);
                            if (rct) {
                                const struct mc_type *rt = rct;
                                while (rt && (rt->tkind == MT_REF || rt->tkind == MT_PTR) && rt->elem) rt = rt->elem;
                                if (rt && rt->resolved) rcl = (struct mc_class *)rt->resolved;
                                else if (rt && rt->name) rcl = find_mc_class(rt->name);
                            }
                        }
                        if (!rcl && rcn) {
                            /* 泛型特化实例名形如 `Iterable$s32`：退回泛型骨架（元素类型是类型参数，
                             * 由实现类的 override 保证一致——sema 已校验） */
                            char base[256];
                            const char *dollar = strchr(rcn, '$');
                            if (dollar) {
                                size_t bl = (size_t)(dollar - rcn);
                                if (bl < sizeof base) {
                                    memcpy(base, rcn, bl);
                                    base[bl] = 0;
                                    rcl = find_mc_class(base);
                                }
                            }
                        }
                        for (struct mc_class *cl = rcl; cl && !at;) {
                            for (const struct mc_node *mm = cl->members; mm && !at; mm = mm->next)
                                if (mm->kind == MCN_ITERATION) {
                                    struct mc_type *arr = (struct mc_type *)calloc(1, sizeof *arr);
                                    arr->base.kind = MCN_TYPE;
                                    arr->tkind = MT_ARRAY;
                                    arr->elem = ((const struct mc_member *)mm)->type;
                                    at = arr;
                                }
                            for (const struct mc_node *im = cl->implements; im && !at; im = im->next) {
                                const char *ik = iface_key(im);
                                struct mc_class *ic = ik ? find_mc_class(ik) : NULL;
                                for (const struct mc_node *mm = ic ? ic->members : NULL; mm; mm = mm->next)
                                    if (mm->kind == MCN_ITERATION) {
                                        struct mc_type *arr = (struct mc_type *)calloc(1, sizeof *arr);
                                        arr->base.kind = MCN_TYPE;
                                        arr->tkind = MT_ARRAY;
                                        arr->elem = ((const struct mc_member *)mm)->type;
                                        at = arr;
                                        break;
                                    }
                            }
                            cl = mc_parent(cl);
                        }
                    }
                }
                if (!at && x->col->kind == MCN_STRING_LIT) {
                    /* 字符串字面量：char[]（用固定的静态类型对象，生命周期长于本次生成） */
                    static struct mc_type str_elem, str_arr;
                    str_elem.tkind = MT_PRIMARY;
                    str_elem.name = (char *)"char";
                    str_arr.tkind = MT_ARRAY;
                    str_arr.elem = &str_elem;
                    at = &str_arr;
                }
            }
            if (at && at->tkind == MT_ARRAY && at->elem && x->col->kind == MCN_CALL) varcount = -1;
            /* sema 归一 `foreach (T x in iterable)` 为 `coll.__iteration()` 时盖章了元素类型：
             * 直接用它组数组类型（接口/泛型特化下按名字反查类不可靠） */
            if (x->col->kind == MCN_CALL && ((const struct mc_call *)x->col)->iter_elem) {
                struct mc_type *arr = (struct mc_type *)calloc(1, sizeof *arr);
                arr->base.kind = MCN_TYPE;
                arr->tkind = MT_ARRAY;
                arr->elem = (struct mc_type *)((const struct mc_call *)x->col)->iter_elem;
                at = arr;
                varcount = -1;
            }
            /* 是否经 `__iteration()` 遍历：是的话 `rdx` 带回「有效长度」，
             * ≥0 就用它，-1 则回退到数组头 */
            int is_iter_call = (x->col->kind == MCN_CALL && ((const struct mc_call *)x->col)->iter_elem) ? 1 : 0;
            int esz = 0, cnt = 0;
            int is_runtime = 0;   /* 运行时长度数组（长度在堆块头 [base-8]） */
            if (at && at->tkind == MT_ARRAY && at->elem) {
                esz = type_size(at->elem);
                if (varcount < 0) { is_runtime = 1; }
                else if (varcount > 0) { cnt = varcount; }
                else if (at->size && at->size->kind == MCN_INT_LIT)
                    cnt = (int)((struct mc_int_lit *)at->size)->value;
                else is_runtime = 1;   /* 长度未知（数组形参 / 字段 / 字符串视图）→ 读 [base-8] 头 */
            }
            if (esz > 0 && (cnt > 0 || is_runtime)) {
                /* 按值遍历（DESIGN §3）：集合值被消费 = `in move <place>`，或集合表达式本身是
                 * **临时数组**（字面量 / new T[非常量] / new T[定长] / 返回 fresh 堆数组的普通调用）
                 * `__iteration()` 归一的调用保持借用视图（stdlib 契约：返回值不拥有、不释放，元素不 move 出） */
                int temp_kind = is_iter_call ? 0 : cg_temp_array_kind(x->col, 4);
                int consume = (x->iter_move || temp_kind != 0) ? 1 : 0;
                int move_elems = consume && (type_has_dtor(at->elem) || type_is_owned_cls(at->elem));
                /* 借用/视图集合的临时块释放（旧逻辑，保持不变）：仅运行时堆数组与返回堆数组的调用 */
                int free_col = 0;
                if (!consume) {
                    if (x->col->kind == MCN_NEW) {
                        const struct mc_type *ct = (const struct mc_type *)((struct mc_new *)x->col)->type;
                        free_col = ct && ct->tkind == MT_ARRAY && ct->size && ct->size->kind != MCN_INT_LIT;
                    } else if (x->col->kind == MCN_CALL) {
                        free_col = call_returns_heap_array((struct mc_call *)x->col);
                    }
                }
                struct cg_var *bv = add_var(f, "__base", 8, NULL, NULL);
                struct cg_var *iv = add_var(f, "__i", 8, NULL, NULL);
                int colframe = -1;
                if (consume) {
                    /* 被消费的数组登记为**循环作用域的拥有数组变量**（DESIGN §3 推荐实现）：
                     * 元素移出后槽为 0，正常退出 / break / continue / return / throw 都沿既有
                     * 作用域清理路径释放剩余元素与块；槽先清零：集合求值期间抛出时按 0 跳过
                     * 定长栈数组的存储在本帧、无可释放块 —— 只有元素需要释放时才登记清理 */
                    int need_cleanup = 1;
                    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", bv->offset);
                    bv->type = (struct mc_type *)at;
                    if (x->iter_move) {
                        int src_stack = 0;
                        int src_count = -1;
                        if (x->col->kind == MCN_IDENT) {
                            struct cg_var *src = find_var(f, ((struct mc_ident *)x->col)->name);
                            /* 定长栈数组变量：arr_stack_owned 只在元素需释放时置位，标量元素的
                             * 定长数组两个标志都为 0 → 用 count > 0 识别（存储在本帧，不 __free） */
                            if (src && !src->is_arr_owned && src->count > 0) {
                                src_stack = 1;
                                src_count = src->count;
                            }
                        }
                        if (src_stack) {
                            if (type_element_needs_release(at)) { bv->arr_stack_owned = 1; bv->count = src_count; }
                            else need_cleanup = 0;   /* 栈数组 + 无需释放的元素：无清理动作 */
                        } else {
                            bv->is_arr_owned = 1;   /* 堆数组（变量 / 字段 / 下标 place） */
                        }
                    } else if (temp_kind == 1) {
                        bv->is_arr_owned = 1;                 /* 堆临时数组（含字面量） */
                    } else if (temp_kind == 2) {
                        if (type_element_needs_release(at)) { bv->arr_stack_owned = 1; bv->count = cnt; }
                        else need_cleanup = 0;                /* 栈数组 + 无需释放的元素 */
                    } else {
                        need_cleanup = 0;                     /* 混合形态：无法安全决定是否 __free */
                    }
                    if (need_cleanup) bv->alive = 1;
                }
                if (free_col) {
                    /* 临时集合（`new T[runtime]` / 返回堆数组的调用）在本语句内拥有块：
                     * 求值/循环体抛出时由专用清理帧释放元素+块 */
                    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", bv->offset);
                    colframe = g_seq++;
                    f->frame_pushes++;
                    braw(b, "    sub rsp, 32\n");
                    bfmt(b, "    mov rax, %s\n", frame_slot_ref(0));
                    braw(b, "    mov [rsp], rax\n");
                    braw(b, "    mov [rsp+8], rbp\n");
                    bfmt(b, "    lea rax, [rip + __colf_%d]\n", colframe);
                    braw(b, "    mov [rsp+16], rax\n");
                    braw(b, "    mov rax, rsp\n");
                    bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                    {
                        struct cg_var tmp = {0};
                        tmp.offset = bv->offset;
                        tmp.type = (struct mc_type *)at;
                        tmp.is_arr_owned = 1;
                        bfmt(&f->land, "__colf_%d:\n", colframe);
                        braw(&f->land, "    mov rbp, [rdi+8]\n");
                        emit_destroy_var(&f->land, f, &tmp);
                        braw(&f->land, "    jmp __throw_clean\n");
                    }
                }
                if (consume && x->iter_move &&
                    (x->col->kind == MCN_IDENT || x->col->kind == MCN_MEMBER ||
                     x->col->kind == MCN_INDEX))
                    emit_move_out_expr(b, f, x->col);   /* move 出被消费的数组 place（源槽置 0） */
                else
                    gen_expr(b, f, x->col);             /* 集合基址 → rax */
                struct cg_var *irv = NULL;
                if (is_iter_call) {
                    /* rdx = 有效长度（-1 表示按数组头）；**紧接着**调用保存，
                     * 后续任何操作都可能破坏 rdx */
                    irv = add_var(f, "__itern", 8, NULL, NULL);
                    bfmt(b, "    mov [rbp%+d], rdx\n", irv->offset);
                }
                store_var(b, bv);

                bfmt(b, "    mov qword ptr [rbp%+d], 0\n", iv->offset);
                /* foreach 的 `continue` 跳到**自增处**（跳回循环头会跳过 `inc` 死循环
                 * 跳回 body 开头会原地重复执行 body）
                 * 结构：.Lstart <边界检查+取元素> <body> .Linc <inc> jmp .Lstart .Lend */
                int lstart = new_label(), linc = new_label(), lend = new_label();
                struct cg_loop loop = { lend, linc, 0, NULL, f->loops, 0, NULL, 0, 0, NULL };
                f->loops = &loop;
                loop_save(b, f, &loop);
                /* 空数组（`new T[]` 得到空指针）→ 直接跳过循环（读 [0-8] 会崩） */
                bfmt(b, "    mov rax, [rbp%+d]\n", bv->offset);
                braw(b, "    test rax, rax\n");
                bfmt(b, "    jz .L%d\n", lend);
                struct cg_var *nv = NULL;
                if (is_runtime) {
                    /* 长度来源：
                     *   `__iteration()` 遍历 → rdx 带回有效长度；≥0 用它，-1 回退数组头
                     *   普通数组           → 用数组头 [base-8]
                     * **在判空之后**：null 数组读 [rax-8] 会 SIGSEGV */
                    nv = add_var(f, "__n", 8, NULL, NULL);
                    if (is_iter_call) {
                        /* 长度 = `__iteration` 的第二返回值（sema **强制**
                         * 提供有效个数，故不再回退到数组头） */
                        bfmt(b, "    mov rcx, [rbp%+d]\n", irv->offset);
                        bfmt(b, "    mov [rbp%+d], rcx\n", nv->offset);
                    } else {
                        bfmt(b, "    mov rax, [rbp%+d]\n", bv->offset);
                        braw(b, "    mov eax, [rax-8]\n");
                        bfmt(b, "    mov [rbp%+d], rax\n", nv->offset);
                    }
                }
                bfmt(b, ".L%d:\n", lstart);
                bfmt(b, "    mov rax, [rbp%+d]\n", iv->offset);
                if (!is_runtime)
                    bfmt(b, "    cmp rax, %d\n", cnt);
                else
                    bfmt(b, "    mov rcx, [rbp%+d]\n    cmp rax, rcx\n", nv->offset);
                bfmt(b, "    jge .L%d\n", lend);
                /* 元素地址 = base + i*esz */
                bfmt(b, "    mov rax, [rbp%+d]\n", bv->offset);
                bfmt(b, "    mov rcx, [rbp%+d]\n", iv->offset);
                bfmt(b, "    imul rcx, rcx, %d\n", esz);
                bfmt(b, "    add rax, rcx\n");
                if (move_elems) {
                    /* 按值遍历的拥有类元素：读指针 → 元素槽置 0（移出）→ 存入**本次的拥有型循环变量**
                     * 循环变量放在每轮独立作用域里：轮末 / continue / break / return / throw 都按普通
                     * 局部变量规则析构未转交的元素；轮末析构后槽为 0，数组清理只释放未遍历的剩余元素 */
                    braw(b, "    mov rcx, rax\n");
                    braw(b, "    mov rax, [rcx]\n");
                    braw(b, "    test rax, rax\n");
                    bfmt(b, "    jz .L%d\n", linc);
                    braw(b, "    mov qword ptr [rcx], 0\n");
                    /* 元素指针先落到匿名槽 */
                    int ev = alloc_anon(f, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", ev);
                    scope_push(b, f);
                    {
                        const char *etnm = class_type_name(at->elem);
                        struct cg_var *lvm = add_var(f, v->name, esz, etnm, at->elem);
                        lvm->needs_dtor = type_has_dtor(at->elem);
                        lvm->is_owned_cls = type_is_owned_cls(at->elem);
                        lvm->alive = 1;
                        bfmt(b, "    mov rax, [rbp%+d]\n", ev);
                        bfmt(b, "    mov [rbp%+d], rax\n", lvm->offset);
                    }
                    gen_stmt(b, f, x->body);
                    scope_pop(b, f);            /* 每轮结束：析构未转交的循环变量 */
                } else {
                    /* 载入元素值到 eax/rax 或 xmm0 */
                    if (type_is_float(at->elem)) {
                        if (esz == 4) braw(b, "    movss xmm0, [rax]\n");
                        else braw(b, "    movsd xmm0, [rax]\n");
                    } else {
                        switch (esz) {
                            case 1: braw(b, "    movzx eax, byte ptr [rax]\n"); break;
                            case 2: braw(b, "    movzx eax, word ptr [rax]\n"); break;
                            case 4: braw(b, "    mov eax, [rax]\n"); break;
                            default: braw(b, "    mov rax, [rax]\n"); break;
                        }
                    }
                    /* 元素是**拥有/复制类**（8 字节指针槽）时跳过未赋值的槽（值为 0）；`foreach`
                     * 会按空指针读字段 → 段错误；标量元素的 0 是有意义的值，不跳过 */
                    const char *etn0 = class_type_name(at->elem);
                    int skip_null = etn0 && find_class(etn0) &&
                                    (class_is_copy(etn0) || type_is_owned_cls(at->elem) || class_has_dtor(etn0));
                    if (skip_null) {
                        braw(b, "    test rax, rax\n");   /* rax 已是元素值（8 字节指针槽） */
                        bfmt(b, "    jz .L%d\n", linc);
                    }
                    const char *etn = class_type_name(at->elem);
                    struct cg_var *lv = add_var(f, v->name, esz, etn, at->elem);
                    if (type_is_float(at->elem)) store_var_float(b, lv);
                    else store_var(b, lv);
                    gen_stmt(b, f, x->body);
                }
                loop_finish(&loop, f);
                bfmt(b, ".L%d:\n", linc);            /* `continue` 的落地：直接自增并进入下一轮 */
                bfmt(b, "    inc qword ptr [rbp%+d]\n", iv->offset);
                bfmt(b, "    jmp .L%d\n", lstart);
                bfmt(b, ".L%d:\n", lend);
                f->loops = loop.next;
                if (free_col) {
                    int fl = g_seq++;
                    bfmt(b, "    mov rdi, [rbp%+d]\n", bv->offset);
                    braw(b, "    test rdi, rdi\n");
                    bfmt(b, "    jz .LF%d\n", fl);
                    /* 拥有/复制类元素：先逐元素释放（只 free 数组块会漏掉元素） */
                    if (type_element_needs_release(at))
                        emit_release_elem_loop(b, g_seq++, bv->offset, at->elem, -1);
                    bfmt(b, "    mov rdi, [rbp%+d]\n", bv->offset);
                    emit_free_array(b, "rdi");
                    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", bv->offset);
                    bfmt(b, ".LF%d:\n", fl);
                    if (colframe >= 0) {   /* 临时集合已释放：弹出清理帧 */
                        braw(b, "    mov rax, [rsp]\n");
                        bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                        braw(b, "    add rsp, 32\n");
                    }
                }
            }
            scope_pop(b, f);
            break;
        }
        case MCN_BREAK:
            if (f->in_finally) emit_drop_pending_exc(b, f);
            if (f->fins) emit_pending_fins(b, f, 1);   /* 跳出目标循环：执行其内层 try/finally 的 finally */
            if (f->loops) {
                /* 跳转绕过被跳过块的 scope_pop → 由这里析构这些块里的拥有变量（只到循环入口为止）
                 * switch 的 break 目标处（lend）会执行 switch 作用域自己的 scope_pop，故这里只析构
                 * 嵌套块里的变量，避免双重释放 */
                if (f->loops->is_switch)
                    destroy_above_scope(b, f, f->loops->scope_mark);
                else
                    destroy_until(b, f, f->loops->vars_at_entry);
                loop_restore(b, f->loops); bfmt(b, "    jmp .L%d\n", f->loops->break_label);
            }
            break;
        case MCN_CONTINUE:
            if (f->in_finally) emit_drop_pending_exc(b, f);
            if (f->fins) emit_pending_fins(b, f, 1);
            /* continue 属于**外层真实循环**：`switch` 在码生里也占一个 loop 上下文，但它的
             * continue_label 是 switch 末尾（`while { switch { case: continue; } }`
             * 会当成 break，循环体剩余语句照常执行）；这里跳过 switch 上下文找最近的普通循环 */
            {
                struct cg_loop *tgt = f->loops;
                while (tgt && tgt->is_switch) tgt = tgt->next;
                if (tgt) {
                    /* 目标循环之外的**所有**作用域（含 switch 自身作用域）都要在此析构：
                     * 跳转直接到目标循环的 continue 标签，中途的 scope_pop 全被跳过 */
                    destroy_until(b, f, tgt->vars_at_entry);
                    loop_restore(b, tgt); bfmt(b, "    jmp .L%d\n", tgt->continue_label);
                }
            }
            break;
        case MCN_SWITCH: {
            struct mc_switch *x = (struct mc_switch *)n;
            /* 比较宽度按 switch 表达式：64 位被切换值只比低 32 位会让 `case` 误命中
             * （如 s64 值 8589934592 与 case 0 的低 32 位都是 0） */
            int sw_w = (expr_int_width(f, x->expr) == 8) ? 8 : 4;
            gen_int_expr(b, f, x->expr, sw_w);
            struct cg_var *sv = add_var(f, "__sw", 8, NULL, NULL);   /* 被切换值（贯穿语义下反复比较） */
            store_var(b, sv);
            int lend = new_label();
            struct cg_loop loop = { lend, lend, 0, NULL, f->loops, 0, NULL, 0, 0, NULL };
            f->loops = &loop;
            /* switch 作为**作用域**：case 体里无花括号声明的变量归它所有
             * 分派与语句先各自生成到临时缓冲，清理帧由 scope_pop 按直接拥有变量回填 */
            struct buf mid = {0}, body = {0};
            scope_push(b, f);
            struct cg_scope *sc = f->scopes;
            loop_save(&mid, f, &loop);
            loop.is_switch = 1;
            loop.scope_mark = sc;
            /* 贯穿语义（C/Java；规范 11 章示例每个 case 都显式 `break` 即依赖贯穿）：
             * 命中某 case 后继续执行**后续 case 的语句**，直到 `break` 或 switch 末尾
             * 实现：① 先把所有 case 值比较一轮，命中即跳到该 case 的**语句标签**
             *       ② 各 case 的语句按源码顺序连续排布（彼此贯穿）；③ 全部未命中跳 default/末尾
             * 被切换值存在栈槽里（比较阶段反复读取） */
            int ncases = 0;
            for (const struct mc_node *c = x->cases; c; c = c->next) ncases++;
            int lbody[64];
            if (ncases > 64) ncases = 64;
            int ldefault = lend;
            {
                int i = 0;
                for (const struct mc_node *c = x->cases; c && i < 64; c = c->next, i++) {
                    lbody[i] = new_label();
                    if (((struct mc_case *)c)->value == NULL) ldefault = lbody[i];
                }
                /* 分派阶段 */
                i = 0;
                for (const struct mc_node *c = x->cases; c && i < 64; c = c->next, i++) {
                    struct mc_case *ca = (struct mc_case *)c;
                    if (!ca->value) continue;
                    gen_int_expr(&mid, f, ca->value, sw_w);     /* rax = case 值 */
                    if (sw_w == 8) braw(&mid, "    mov rcx, rax\n");
                    else braw(&mid, "    mov ecx, eax\n");
                    load_var(&mid, sv);                         /* rax = 被切换值 */
                    if (sw_w == 8) braw(&mid, "    cmp rax, rcx\n");
                    else braw(&mid, "    cmp eax, ecx\n");
                    bfmt(&mid, "    je .L%d\n", lbody[i]);
                }
                bfmt(&mid, "    jmp .L%d\n", ldefault);
                /* 语句阶段（顺序排布，彼此贯穿） */
                i = 0;
                for (const struct mc_node *c = x->cases; c && i < 64; c = c->next, i++) {
                    bfmt(&body, ".L%d:\n", lbody[i]);
                    gen_stmt_list(&body, f, ((struct mc_case *)c)->body);
                }
            }
            if (mid.s) braw(b, mid.s);
            if (body.s) braw(b, body.s);
            bfmt(b, ".L%d:\n", lend);
            loop_finish(&loop, f);
            scope_pop(b, f);          /* 正常落地 / break 都经此析构 switch 作用域的变量 */
            f->loops = loop.next;
            free(mid.s); free(body.s);
            break;
        }
        case MCN_RETURN: {
            struct mc_return *r = (struct mc_return *)n;
            if (f->in_finally) emit_drop_pending_exc(b, f);
            /* 执行顺序：**先把返回值求值并存进临时槽**，再跑待执行的 finally
             * 先跑 finally 时，`x = 3; try { return x + 2; } finally { x = 99; }`
             * 会返回 101（finally 的副作用污染了「本应已求值」的返回值） */
            int iter_cnt_off = -1;   /* iteration 第二返回值的临时槽 */
            if (r->value) {
                /* 返回 place（成员/下标）且返回类型为拥有类 → 当场把该位置移出（清掩码位/清槽），
                 * 所有权交回调用方；普通求值 */
                int rw = float_type_width(f->ret);            /* 浮点返回：规范到函数返回宽度 */
                int ret_owning = expr_is_owning_class(f, r->value);
                if (emit_user_conv(b, f, r->value, f->ret)) { /* transform/from → 调用结果即返回值 */ }
                else if (rw) gen_float_expr(b, f, r->value, rw);
                else if (ret_owning && expr_needs_move_out(f, r->value)) emit_move_out_expr(b, f, r->value);
                else gen_int_expr(b, f, r->value, type_size(f->ret) >= 8 ? 8 : 4);   /* 64 位返回类型需完整 rax */
                int off = alloc_anon(f, 8);   /* 暂存返回值，避免被析构破坏 */
                if (rw) store_xmm(b, rw, off);
                else if (expr_float(f, r->value)) bfmt(b, "    movsd [rbp%+d], xmm0\n", off);
                else bfmt(b, "    mov [rbp%+d], rax\n", off);
                /* iteration 的第二返回值先求值存槽（留在最后求值时
                 * 那时 rax 已是恢复好的返回值，再求值会覆盖它） */
                if (g_gen_iteration && r->value2) {
                    iter_cnt_off = alloc_anon(f, 8);
                    gen_int_expr(b, f, r->value2, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", iter_cnt_off);
                }
                /* move：返回拥有资源的变量 → 所有权交回调用方，置 0 其槽位，避免 destroy_live 误析构返回对象 */
                if (r->value->kind == MCN_IDENT) {
                    struct cg_var *rv = find_var(f, ((struct mc_ident *)r->value)->name);
                    if (rv && var_owns(rv)) null_var(b, rv);
                }
                /* 返回值已存妥，现在按内→外执行所有待执行 finally（规范：无论如何都执行）
                 * 随后的 return 路径会把清理链恢复到函数入口值，从而丢弃这些 finally 的运行时清理帧 */
                if (f->fins) emit_pending_fins(b, f, 0);
                destroy_live_on_return(b, f);
                if (rw == 4) bfmt(b, "    movss xmm0, [rbp%+d]\n", off);
                else if (rw == 8) bfmt(b, "    movsd xmm0, [rbp%+d]\n", off);
                else if (expr_float(f, r->value)) bfmt(b, "    movsd xmm0, [rbp%+d]\n", off);
                else bfmt(b, "    mov rax, [rbp%+d]\n", off);
            } else {
                if (f->fins) emit_pending_fins(b, f, 0);
                destroy_live_on_return(b, f);
            }
            /* iteration 的第二返回值在**前面**求值并存槽，这里只装进 rdx
             * （此时 rax 已是恢复好的返回值，再求值会覆盖 rax） */
            if (g_gen_iteration) {
                if (iter_cnt_off != -1) bfmt(b, "    mov rdx, [rbp%+d]\n", iter_cnt_off);  /* 栈槽偏移是负值，`>= 0` 判断不成立 */
                else braw(b, "    mov rdx, -1\n");
            }
            /* return：恢复清理链到函数入口值（弹出可能被 return 跳过的块帧）；用 rcx 以免破坏返回值 */
            bfmt(b, "    mov rcx, [rbp%+d]\n", -32);
            bfmt(b, "    mov %s, rcx\n", frame_slot_ref(0));
            braw(b, "    leave\n    ret\n");
            break;
        }
        case MCN_CONSTRUCT: {
            /* `construct v1, v2;`（仅出现在 `from` 体内）= `return new <本类>(v1, v2, ...);`
             * 实参按普通表达式求值（可见 from 源变量）；少于构造器形参数时补 0 */
            struct mc_construct *x = (struct mc_construct *)n;
            if (!g_conv_from_cls) break;
            int given = 0;
            for (struct mc_node *a2 = x->args; a2; a2 = a2->next) given++;
            /* sema 选中的本类构造器；无解析结果时回退第一个构造器 */
            const struct mc_node *cctor = x->resolved_ctor;
            if (cctor && cctor->kind != MCN_CONSTRUCTOR) cctor = NULL;
            struct mc_class *fcls = find_mc_class(g_conv_from_cls);
            if (cctor && fcls) {   /* 泛型特化同 MCN_NEW：用克隆构造器的形参 */
                const struct mc_node *act = class_ctor_by_sig(fcls, member_sig_text_of(cctor));
                if (act) cctor = act;
            }
            if (!cctor) cctor = class_first_ctor(fcls);
            int want = 0;
            if (cctor)
                for (const struct mc_node *q = ((const struct mc_member *)cctor)->params; q; q = q->next) want++;
            struct mc_new nn = {0};
            nn.base.kind = MCN_NEW;
            nn.base.loc = n->loc;
            nn.type = (struct mc_node *)class_name_type(g_conv_from_cls);
            nn.args = x->args;
            nn.resolved_ctor = cctor;
            struct mc_node *tail = x->args;
            while (tail && tail->next) tail = tail->next;
            for (int k = given; k < want; k++) {           /* 缺省实参补 0 */
                struct mc_int_lit *z = (struct mc_int_lit *)calloc(1, sizeof *z);
                z->base.kind = MCN_INT_LIT;
                z->base.loc = n->loc;
                z->value = 0;
                if (tail) tail->next = (struct mc_node *)z; else nn.args = (struct mc_node *)z;
                tail = (struct mc_node *)z;
            }
            struct mc_return rn = {0};
            rn.base.kind = MCN_RETURN;
            rn.base.loc = n->loc;
            rn.value = (struct mc_node *)&nn;
            gen_stmt(b, f, (struct mc_node *)&rn);
            break;
        }
        case MCN_EXPR_STMT: {
            struct mc_stmtexpr *x = (struct mc_stmtexpr *)n;
            /* 丢弃的**堆数组**（`mk(...);` / `new T[runtime];`）：块归调用方 → 当场释放元素+块 */
            {
                const struct mc_type *et = expr_type(f, x->expr);
                int disc_arr = 0;
                if (et && et->tkind == MT_ARRAY && et->elem) {
                    if (x->expr->kind == MCN_NEW) {
                        const struct mc_new *nx = (const struct mc_new *)x->expr;
                        const struct mc_type *nt = (const struct mc_type *)nx->type;
                        /* 数组字面量也是堆数组（含拥有类元素，需逐元素释放） */
                        if (nt && nt->tkind == MT_ARRAY &&
                            (nx->lit || (et->size && et->size->kind != MCN_INT_LIT))) disc_arr = 1;
                    } else if (x->expr->kind == MCN_CALL &&
                             call_returns_heap_array((struct mc_call *)x->expr)) disc_arr = 1;
                }
                if (disc_arr) {
                    gen_expr(b, f, x->expr);
                    int off = alloc_anon(f, 8);
                    bfmt(b, "    mov [rbp%+d], rax\n", off);
                    int sk = g_seq++;
                    braw(b, "    test rax, rax\n");
                    bfmt(b, "    jz .Lda%d\n", sk);
                    if (type_element_needs_release(et))
                        emit_release_elem_loop(b, g_seq++, off, et->elem, -1);
                    bfmt(b, "    mov rdi, [rbp%+d]\n", off);
                    emit_free_array(b, "rdi");
                    bfmt(b, ".Lda%d:\n", sk);
                    break;
                }
            }
            /* 丢弃的拥有值（调用结果 / `new` 出来的类对象）：无人接管 → 当场析构/释放，避免泄漏 */
            if ((x->expr->kind == MCN_CALL || x->expr->kind == MCN_NEW) && expr_is_owning_class(f, x->expr)) {
                gen_expr(b, f, x->expr);
                int off = alloc_anon(f, 8);
                bfmt(b, "    mov [rbp%+d], rax\n", off);
                struct cg_var tmp = {0};
                tmp.offset = off;
                tmp.type = expr_type(f, x->expr);
                tmp.type_name = class_type_name(tmp.type);
                tmp.needs_dtor = type_has_dtor(tmp.type);
                emit_destroy_var(b, f, &tmp);   /* 复用类对象销毁路径：~dtor → drop 胶水 → __free */
            } else {
                gen_expr(b, f, x->expr);
            }
            break;
        }
        case MCN_VAR_DECL: {
            struct mc_vardecl *v = (struct mc_vardecl *)n;
            const char *tn = class_type_name(v->type);
            struct cg_var *cv = add_var(f, v->name, type_size(v->type), tn, v->type);
            cv->needs_dtor = type_has_dtor(v->type);
            /* 数组所有权：仅 `new T[expr]`（运行时堆数组）成为拥有资源
             * 定长数组 / 字符串字面量 / `new T[]` 空数组 均不拥有，不释放 */
            if (v->init && v->init->kind == MCN_NEW) {
                struct mc_type *nt = (struct mc_type *)((struct mc_new *)v->init)->type;
                /* `new T[]{…}` 数组字面量：**堆数组**（长度由元素个数推出），
                 * 但没有 `size` ⇒ 下面按 `size` 分流的逻辑不命中 → `is_arr_owned` 未置位
                 * → 局部变量退出作用域不释放该块（`--check-leaks` 泄漏 1 块） */
                if (nt && nt->tkind == MT_ARRAY && ((struct mc_new *)v->init)->lit) {
                    cv->count = -1;          /* 长度从 [base-8] 读（与运行时长度数组一致） */
                    cv->is_arr_owned = 1;
                }
                else if (nt && nt->tkind == MT_ARRAY && nt->size) {
                    if (nt->size->kind == MCN_INT_LIT) {
                        cv->count = (int)((struct mc_int_lit *)nt->size)->value;
                        /* 定长数组（栈内联）且元素为拥有类 → 退出作用域逐元素释放元素，数组本身不 __free */
                        if (cv->count > 0 && type_element_needs_release(nt))
                            cv->arr_stack_owned = 1;
                    } else {
                        cv->count = -1;
                        cv->is_arr_owned = 1;
                    }
                }
            } else if (v->init && v->init->kind == MCN_IDENT) {
                /* 从另一拥有数组 move 初始化 → 接管块所有权（堆运行时数组 / 定长栈数组的元素释放） */
                struct cg_var *src = find_var(f, ((struct mc_ident *)v->init)->name);
                if (v->type && v->type->tkind == MT_ARRAY && src) {
                    if (src->is_arr_owned) cv->is_arr_owned = 1;
                    else if (src->arr_stack_owned) { cv->arr_stack_owned = 1; cv->count = src->count; }
                }
            } else if (v->init && v->init->kind == MCN_CALL) {
                /* 调用返回堆运行时数组（被调方所有 return 都返回 new T[非常量长度]）→ 调用方接管块所有权 */
                if (v->type && v->type->tkind == MT_ARRAY && call_returns_heap_array((struct mc_call *)v->init))
                    cv->is_arr_owned = 1;
                /* 复制类型的调用返回值不在这里接管：局部持有的是**本帧对象**（见下面的逐位拷贝分支），
                 * 被调方返回的临时块在拷贝完成后释放（每轮泄漏一块） */
            } else if (v->type && v->type->tkind == MT_ARRAY && v->init) {
                /* 字符串字面量等「带长度头的视图」：count = -1 表示长度需从 [base-8] 读（foreach 用） */
                cv->count = -1;
            }
            /* 无析构普通类：`new` / 调用结果 / place 移出 / 从被拥有变量 move → 拥有对象块（与运行时可释放数组同模型） */
            if (type_is_owned_cls(v->type)) {
                if (v->init && v->init->kind == MCN_IDENT) {
                    struct cg_var *src = find_var(f, ((struct mc_ident *)v->init)->name);
                    if (src && src->is_owned_cls) cv->is_owned_cls = 1;
                } else if (v->init && expr_yields_ownership(f, v->init) &&
                           v->init->kind != MCN_CALL) {
                    /* new / place 移出 / 三元 / 转换 → 本变量拥有对象块 */
                    cv->is_owned_cls = 1;
                } else if (v->init && v->init->kind == MCN_CALL) {
                    cv->is_owned_cls = 1;   /* 被调方按值返回 → 调用方接管拥有 */
                }
            }
            /* 拥有资源/数组槽位先清 0：未赋值（如条件分支漏执行）时退出作用域靠 0 跳过析构/释放 */
            if (cv->needs_dtor || v->type->tkind == MT_ARRAY || type_is_owned_cls(v->type))
                bfmt(b, "    mov qword ptr [rbp%+d], 0\n", cv->offset);
            /* 复制类型（`copy class`）：变量持有**自己的对象**（值语义，规范 10.4）
             * 声明时先分配并清零对象，于是 `T b; b.x = 1;` 安全；初始化再从源对象逐位拷贝 */
            int is_copy_cls = cv->type && cv->type->tkind == MT_PRIMARY && v->type->name &&
                              class_is_copy(v->type->name);
            int copy_from_new = is_copy_cls && v->init && v->init->kind == MCN_NEW;
            if (is_copy_cls)
                bfmt(b, "    mov qword ptr [rbp%+d], 0\n", cv->offset);   /* 槽位先清 0（未初始化也安全） */
            if (is_copy_cls && !copy_from_new) {
                /* 非 `new` 初始化（另一个复制类型值）：分配**本帧自己的对象**并逐位拷贝 */
                int csz = copy_obj_size(v->type->name);
                int ooff = alloc_anon(f, csz);
                bfmt(b, "    mov qword ptr [rbp%+d], 0\n", ooff);
                bfmt(b, "    lea rax, [rbp%+d]\n", ooff);
                bfmt(b, "    lea rcx, [%s]\n", vt_sym(v->type->name));
                braw(b, "    mov [rax], rcx\n");
                {
                    const char *ds = drop_sym(v->type->name);
                    if (ds) { bfmt(b, "    lea rcx, [%s]\n", ds); braw(b, "    mov [rax+8], rcx\n"); }
                    else braw(b, "    mov qword ptr [rax+8], 0\n");
                }
                bfmt(b, "    mov [rbp%+d], rax\n", cv->offset);
            }
            /* 复制类型初始化：`new T(...)` 直接用其结果（已是独立对象）
             * 其它来源（另一个复制类型值）→ 逐位拷贝到本变量的对象里 */
            if (copy_from_new) cv->is_owned_cls = 1;   /* 复制类型对象来自 new（堆）→ 退出作用域 __free */
            if (is_copy_cls && v->init && v->init->kind != MCN_NEW) {
                int csz = copy_obj_size(v->type->name);
                gen_expr(b, f, v->init);                 /* rax = 源对象地址 */
                braw(b, "    mov rsi, rax\n");
                bfmt(b, "    mov rdi, [rbp%+d]\n", cv->offset);
                emit_byte_copy(b, csz);
                /* 源是**刚分配的复制类型临时块**（`C x = mk(i)`，被调方所有 return 都是 `new C(...)`）
                 * → 逐位拷贝完就释放它（`rsi` 在 emit_byte_copy 后仍是源指针） */
                if (v->init->kind == MCN_CALL && call_returns_fresh_copy((struct mc_call *)v->init))
                    braw(b, "    mov rdi, rsi\n    call __free\n");
                break;                                   /* 已完成初始化 */
            }
            if (v->init) {
                /* 浮点变量：按目标宽度规范化（f32↔f64 隐式转换、整数→浮点隐式转换） */
                int vfw = float_type_width(v->type);
                /* place/三元/转换初始化拥有类变量 → 当场移出所有权（清掩码位/清槽/置 0 源） */
                int init_move = !vfw && expr_needs_move_out(f, v->init) &&
                                (cv->needs_dtor || cv->is_owned_cls);
                int used_conv = emit_user_conv(b, f, v->init, v->type);
                if (used_conv) {
                    /* transform/from 的结果：目标为普通类时由本变量接管对象块 */
                    if (!vfw && type_is_owned_cls(v->type)) cv->is_owned_cls = 1;
                } else if (vfw) gen_float_expr(b, f, v->init, vfw);
                else if (init_move) emit_move_out_expr(b, f, v->init);
                else gen_int_expr(b, f, v->init, (cv->size >= 8) ? 8 : 4);   /* 8 字节目标：窄值按符号性扩展 */
                if (vfw) store_var_float(b, cv);
                else store_var(b, cv);
                /* Rust 式 move：初始化把右侧所有权的源槽位置 0（类 或 拥有堆数组/无析构类） */
                if (v->init->kind == MCN_IDENT) {
                    struct cg_var *src = find_var(f, ((struct mc_ident *)v->init)->name);
                    if (src) {
                        if (cv->needs_dtor && src->needs_dtor) null_var(b, src);
                        else if ((cv->is_arr_owned && src->is_arr_owned) ||
                                 (cv->arr_stack_owned && src->arr_stack_owned)) null_var(b, src);
                        else if (cv->is_owned_cls && src->is_owned_cls) null_var(b, src);
                    }
                }
            }
            break;
        }
        case MCN_THROW: {
            struct mc_throw *x = (struct mc_throw *)n;
            if (f->in_finally) emit_drop_pending_exc(b, f);
            /* 规范：异常是类实例、**按值移动** → 抛出方把所有权交给异常
             * `throw Ex;`（裸类型名）= 默认构造该异常类型
             * 抛出值分三类：类实例（对象指针 + is_obj=1）、浮点（f64 位模式存 __exc_value）、标量（is_obj=0）
             * 另记 `__exc_kind` 类型标签（非对象异常按声明类型逐个 catch 匹配，见 exc_kind_of_type） */
            const struct mc_type *vt = expr_type(f, x->value);
            const char *vtn = class_type_name(vt);
            int is_obj = vtn && find_mc_class(vtn) != NULL;
            int vfw = expr_float_width(f, x->value);   /* 浮点表达式（含字面量/变量/运算）→ f64 位模式 */
            if (!vt && x->value && x->value->kind == MCN_IDENT) {
                struct mc_ident *id = (struct mc_ident *)x->value;
                if (!find_var(f, id->name) && find_mc_class(id->name)) {   /* `throw Ex;` */
                    struct mc_new nn = {0};
                    nn.base.kind = MCN_NEW;
                    nn.base.loc = x->value->loc;
                    nn.type = (struct mc_node *)class_name_type(id->name);
                    nn.resolved_ctor = x->resolved_ctor;   /* sema 选中的无参构造器 */
                    gen_expr(b, f, (struct mc_node *)&nn);
                    braw(b, "    mov edi, 1\n");
                    braw(b, "    mov [rip + __exc_is_obj], rdi\n");
                    bfmt(b, "    mov edi, %d\n", EK_OBJ);
                    braw(b, "    mov [rip + __exc_kind], rdi\n");
                    bfmt(b, "    mov r8d, %d\n", (int)x->base.loc.line);
                    braw(b, "    call __throw\n");
                    break;
                }
            }
            if (vfw) {
                /* 浮点：规范到 f64 位模式存入异常槽（catch 侧按自身宽度转回）
                 * 标签按**源**宽度区分 f32/f64（宽窄混用会把 f64 位模式当 f32 读） */
                gen_float_expr(b, f, x->value, 8);
                braw(b, "    movsd [rip + __exc_value], xmm0\n");
                braw(b, "    xor edi, edi\n");
                braw(b, "    mov [rip + __exc_is_obj], rdi\n");
                bfmt(b, "    mov edi, %d\n", vfw == 4 ? EK_F32 : EK_F64);
                braw(b, "    mov [rip + __exc_kind], rdi\n");
                bfmt(b, "    mov r8d, %d\n", (int)x->base.loc.line);
                braw(b, "    call __throw_f\n");
                break;
            }
            if (is_obj || expr_is_owning_class(f, x->value)) {
                if (expr_is_owning_class(f, x->value)) emit_move_out_expr(b, f, x->value);
                else gen_expr(b, f, x->value);
                braw(b, "    mov edi, 1\n");
                braw(b, "    mov [rip + __exc_is_obj], rdi\n");
                bfmt(b, "    mov edi, %d\n", EK_OBJ);
                braw(b, "    mov [rip + __exc_kind], rdi\n");
                bfmt(b, "    mov r8d, %d\n", (int)x->base.loc.line);
                braw(b, "    call __throw\n");
                break;
            }
            gen_expr(b, f, x->value);
            braw(b, "    xor edi, edi\n");
            braw(b, "    mov [rip + __exc_is_obj], rdi\n");
            /* 标量/指针：标签按表达式的静态类型；类型未知时按表达式的无符号性兜底 */
            {
                int k = exc_kind_of_type(vt);
                if (k == EK_NONE) k = expr_unsigned(f, x->value) ? EK_UINT : EK_SINT;
                bfmt(b, "    mov edi, %d\n", k);
            }
            braw(b, "    mov [rip + __exc_kind], rdi\n");
            bfmt(b, "    mov r8d, %d\n", (int)x->base.loc.line);
            braw(b, "    call __throw\n");
            break;
        }
        case MCN_TRY: {
            struct mc_try *x = (struct mc_try *)n;
            char tlsym[48]; snprintf(tlsym, sizeof tlsym, "__tryland_%d", g_seq++);
            /* 分配异常帧（48 字节，布局见 __throw）并保存上下文 */
            /* finally 支持：先压一个「finally 清理帧」（在 try 帧**之外**，即本构造的清理边界之外）——
             * try 体内抛出的异常在边界处落地（catch 分派），而 catch 体内再抛出 / 收尾路径抛出时，
             * 该帧作为普通清理帧被 __throw 走到的 handler 执行 finally，然后继续向外传播 */
            int fin_mode_off = -1;
            struct cg_fin *fin_ctx = NULL;
            if (x->finally_body) {
                fin_mode_off = alloc_anon(f, 8);          /* 0=正常完成/命中 catch；1=未命中需重抛 */
                bfmt(b, "    mov qword ptr [rbp%+d], 0\n", fin_mode_off);
                int finlab = g_seq++;
                f->frame_pushes++;
                braw(b, "    sub rsp, 32\n");
                bfmt(b, "    mov rax, %s\n", frame_slot_ref(0));
                braw(b, "    mov [rsp], rax\n");
                braw(b, "    mov [rsp+8], rbp\n");
                bfmt(b, "    lea rax, [rip + __finf_%d]\n", finlab);
                braw(b, "    mov [rsp+16], rax\n");
                braw(b, "    mov rax, rsp\n");
                bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                /* guard handler：执行 finally 体后继续向外传播（此帧已被 __throw 弹出，不会重复执行） */
                bfmt(&f->land, "__finf_%d:\n", finlab);
                braw(&f->land, "    mov rbp, [rdi+8]\n");
                {
                    struct cg_fin *keep = f->fins;
                    f->fins = NULL;                       /* 生成 finally 体时摘掉全部上下文，避免自递归 */
                    gen_stmt(&f->land, f, x->finally_body);
                    f->fins = keep;
                }
                braw(&f->land, "    jmp __throw_clean\n");
                fin_ctx = fin_push(f, x->finally_body);   /* 后续生成的 try 体/catch 体都带上该上下文 */
            }
            f->frame_pushes++;
            braw(b, "    sub rsp, 48\n");
            bfmt(b, "    mov rax, %s\n", frame_slot_ref(1));
            braw(b, "    mov [rsp+24], rax\n");          /* prev __exc_top */
            bfmt(b, "    mov rax, %s\n", frame_slot_ref(0));
            braw(b, "    mov [rsp+32], rax\n");          /* 清理边界 */
            bfmt(b, "    lea rax, [rip + %s]\n", tlsym); /* 落地 handler */
            braw(b, "    mov [rsp+40], rax\n");
            bfmt(b, "    mov %s, rsp\n", frame_slot_ref(1));
            braw(b, "    mov rdi, rsp\n");
            braw(b, "    call __setjmp_save\n");
            braw(b, "    test eax, eax\n");
            int lcatch = new_label(), lend = new_label(), lfin = new_label(), lnone = new_label();
            /* 每个 catch 的变量提前建槽并清零：catch 未执行时槽为 0（拥有类变量退出作用域时靠 0 跳过释放） */
            struct cg_var *cvs[64];
            struct cg_var *hown[64];   /* `catch (...)` 的隐藏拥有变量 */
            int ncatches = 0;
            for (struct mc_node *cn = x->catches; cn && ncatches < 64; cn = cn->next) {
                struct mc_catch *ca = (struct mc_catch *)cn;
                cvs[ncatches] = NULL; hown[ncatches] = NULL;
                /* `catch (...)` 没有变量 → 拥有类异常**没人释放**（每轮泄漏一块，10 万轮耗尽堆）
                 * 给它建一个隐藏的拥有变量：命中且 `__exc_is_obj` 非 0 时接管对象；退出作用域/异常回绕时
                 * 走**动态 drop**（`[obj+8]`，无需静态类型）+ `__free`；非对象异常保持 0 → 跳过（标量值不释放） */
                if (!ca->var) {
                    char hn[40];
                    snprintf(hn, sizeof hn, "__exc_own_%d", g_seq++);
                    struct cg_var *hv = add_var(f, hn, 8, NULL, NULL);
                    hv->is_owned_cls = 1;
                    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", hv->offset);
                    hown[ncatches] = hv;
                }
                if (ca->var && ca->type) {
                    struct cg_var *cv = add_var(f, ca->var, type_size(ca->type),
                                                class_type_name(ca->type), ca->type);
                    cv->needs_dtor = type_has_dtor(ca->type);
                    if (type_is_owned_cls(ca->type)) cv->is_owned_cls = 1;   /* 按值接收异常 → 拥有 */
                    bfmt(b, "    mov qword ptr [rbp%+d], 0\n", cv->offset);
                    cvs[ncatches] = cv;
                }
                ncatches++;
            }
            bfmt(b, "    jne .L%d\n", lcatch);
            gen_stmt(b, f, x->body);
            /* 正常完成：弹出异常帧 → 跑 finally → 结束 */
            braw(b, "    mov rax, [rsp+24]\n");
            bfmt(b, "    mov %s, rax\n", frame_slot_ref(1));
            braw(b, "    add rsp, 48\n");
            bfmt(b, "    jmp .L%d\n", lfin);
            bfmt(b, ".L%d:\n", lcatch);
            braw(b, "    add rsp, 48\n");
            /* 逐 catch 自上而下做类型匹配（规范第 12 章）：
             *  - 类类型：`__exc_matches(obj, <类>$VT)` 做 is-a 判定（含基类链与 implements 接口）
             *  - 基本类型（含浮点）：仅匹配非对象异常（is_obj == 0）
             *  - `catch (...)`：无条件命中 */
            for (int ci = 0; ci < ncatches; ci++) {
                struct mc_catch *ca = (struct mc_catch *)x->catches;
                for (int k = 0; k < ci; k++) ca = (struct mc_catch *)ca->base.next;
                int lnext = new_label();
                const char *ctn = ca->type ? class_type_name(ca->type) : NULL;
                int is_obj_catch = ctn && find_mc_class(ctn) != NULL;
                if (ca->type) {
                    braw(b, "    mov rax, [rip + __exc_is_obj]\n");
                    braw(b, "    test rax, rax\n");
                    if (is_obj_catch) {
                        bfmt(b, "    jz .L%d\n", lnext);
                        braw(b, "    mov rdi, [rip + __exc_value]\n");
                        bfmt(b, "    lea rsi, [%s]\n", vt_sym(ctn));
                        braw(b, "    call __exc_matches\n");
                        braw(b, "    test eax, eax\n");
                        bfmt(b, "    jz .L%d\n", lnext);
                    } else {
                        bfmt(b, "    jnz .L%d\n", lnext);   /* 基本类型 catch 不匹配对象异常 */
                        /* 非对象异常：按 `__exc_kind` 的类型标签逐个 catch 精确匹配
                         * （整型类别 / f32 / f64 / 指针·数组；见 exc_kind_of_type） */
                        braw(b, "    mov rax, [rip + __exc_kind]\n");
                        bfmt(b, "    mov ecx, %d\n", exc_kind_of_type(ca->type));
                        braw(b, "    cmp rax, rcx\n");
                        bfmt(b, "    jne .L%d\n", lnext);
                    }
                }
                /* `catch (...)`：命中即接管对象异常（标量异常不接管） */
                if (hown[ci]) {
                    int lno = new_label();
                    braw(b, "    mov rax, [rip + __exc_is_obj]\n");
                    braw(b, "    test rax, rax\n");
                    bfmt(b, "    jz .L%d\n", lno);
                    braw(b, "    mov rax, [rip + __exc_value]\n");
                    bfmt(b, "    mov [rbp%+d], rax\n", hown[ci]->offset);
                    bfmt(b, ".L%d:\n", lno);
                }
                /* 绑定 catch 变量 */
                if (cvs[ci]) {
                    if (float_type_width(ca->type)) {
                        int cw = float_type_width(ca->type);
                        braw(b, "    movsd xmm0, [rip + __exc_value]\n");   /* 抛出时已规范为 f64 */
                        if (cw == 4) braw(b, "    cvtsd2ss xmm0, xmm0\n");
                        store_var_float(b, cvs[ci]);
                    } else {
                        braw(b, "    mov rax, [rip + __exc_value]\n");
                        if (cvs[ci]->size == 8) bfmt(b, "    mov [rbp%+d], rax\n", cvs[ci]->offset);
                        else bfmt(b, "    mov [rbp%+d], eax\n", cvs[ci]->offset);
                    }
                }
                /* 各 catch 子句的变量是**提前**统一建槽的（为了未命中时的零初始化），
                 * 于是同名变量（`catch (E1 e)` / `catch (E2 e)`）在生成子句体时会被 find_var 解析到
                 * **另一个子句**的槽 → 读到未初始化/别的异常对象 → 段错误
                 * 生成某个子句体前，把其它子句的变量临时改名为唯一的内部名，生成完再还原 */
                /* 异常已被本子句接管：清空异常槽，避免 finally 里的控制转移重复释放
                 * （对象所有权在 catch 变量/隐藏变量上，随作用域退出销毁） */
                braw(b, "    mov qword ptr [rip + __exc_value], 0\n");
                braw(b, "    mov qword ptr [rip + __exc_is_obj], 0\n");
                char save_tmp[64][32];          /* 子句上限 64（与上面的 cvs[64] 一致；留 8 时越界） */
                const char *save_nm[64];
                for (int cj = 0; cj < ncatches; cj++) {
                    save_nm[cj] = NULL;
                    if (!cvs[cj] || cj == ci) continue;
                    save_nm[cj] = cvs[cj]->name;
                    snprintf(save_tmp[cj], sizeof save_tmp[cj], "__catch_%d_%d", ci, cj);
                    cvs[cj]->name = save_tmp[cj];
                }
                gen_stmt(b, f, ca->body);
                for (int cj = 0; cj < ncatches; cj++)
                    if (save_nm[cj]) cvs[cj]->name = (char *)save_nm[cj];
                bfmt(b, "    jmp .L%d\n", lfin);
                bfmt(b, ".L%d:\n", lnext);   /* 下一个 catch 的落点 */
            }
            /* 所有 catch 都不匹配：有 finally → mode=1 走共享收尾（执行 finally 后重抛）
             * 无 finally → 直接重抛 */
            if (x->finally_body) {
                bfmt(b, "    mov qword ptr [rbp%+d], 1\n", fin_mode_off);
                bfmt(b, "    jmp .L%d\n", lfin);
            } else {
                bfmt(b, "    jmp .L%d\n", lnone);
            }
            /* 共享收尾：弹出 finally 清理帧（**先弹**，保证 finally 体自身抛出时不会再执行一次）→
             * 执行 finally 体 → 按 mode 决定「继续」（lend）还是「重抛」（lnone）
             * finally 体共生成两份：此处 + guard handler（异常穿越收尾路径时用）；非三份 */
            bfmt(b, ".L%d:\n", lfin);
            if (x->finally_body) {
                braw(b, "    mov rax, [rsp]\n");             /* 弹出 finally 清理帧（此刻 rsp 正指向它） */
                bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
                braw(b, "    add rsp, 32\n");
                {
                    struct cg_fin *keep = f->fins;
                    int keep_if = f->in_finally;
                    f->fins = fin_ctx ? fin_ctx->next : NULL;   /* 生成 finally 体时摘掉其自身 */
                    f->in_finally = 1;
                    gen_stmt(b, f, x->finally_body);
                    f->in_finally = keep_if;
                    f->fins = keep;
                }
                bfmt(b, "    cmp qword ptr [rbp%+d], 0\n", fin_mode_off);
                bfmt(b, "    jne .L%d\n", lnone);
            }
            bfmt(b, "    jmp .L%d\n", lend);
            bfmt(b, ".L%d:\n", lnone);
            braw(b, "    call __rethrow\n");                  /* 未命中：原值继续向外传播 */
            bfmt(b, ".L%d:\n", lend);
            /* 异常落地 handler（函数尾发射，仅供 __throw 跳转）：rsi = try 帧
             * try 体通常为块作用域，其拥有变量已由块清理帧在回绕中析构；此处仅恢复 setjmp 落 catch */
            bfmt(&f->land, "%s:\n", tlsym);
            /* 落地标志：只要求 eax != 0（异常值在 __exc_value，由 catch 分派读取）
             * 用「异常值本身」当落地标志时，值为 0 的标量、或低 32 位为 0 的浮点位模式
             * （如 3.5 = 0x400C000000000000）会被误判为「正常完成」而跳过 catch */
            braw(&f->land, "    mov eax, 1\n");
            braw(&f->land, "    mov rdx, [rsi+24]\n");
            bfmt(&f->land, "    mov %s, rdx\n", frame_slot_ref(1));
            braw(&f->land, "    mov rsp, [rsi]\n");
            braw(&f->land, "    mov rbp, [rsi+8]\n");
            braw(&f->land, "    jmp [rsi+16]\n");
            if (fin_ctx) fin_pop_ctx(f, fin_ctx->next);   /* 构造结束：弹回进入前的 finally 栈 */
            break;
        }
        case MCN_INLINE_ASM:
            emit_inline_asm(b, f, (const struct mc_inline_asm *)n);
            break;
        default:
            break;
    }
}

/* 生成一个函数（顶层 MCN_METHOD 或类方法） */
static void gen_func(struct buf *b, struct mc_member *m, int is_method, const char *this_type)
{
    if (m->base.src_file) g_cur_src_file = m->base.src_file;
    char sym[1024];
    if (is_method) {
        /* 类相关符号一律用**发射名**（命名空间限定），见 csym()
         * 方法/构造器符号统一走 member_sym_into */
        const char *ct = csym(this_type);
        if (m->base.kind == MCN_CONSTRUCTOR)
            member_sym_into(sym, sizeof sym, ct, NULL, ctor_sig_text(m), 1);
        else if (m->base.kind == MCN_DESTRUCTOR)
            snprintf(sym, sizeof sym, "%s_dtor", ct);
        else
            member_sym_into(sym, sizeof sym, ct, m->name, m->sig_text, 0);
    } else if (m->is_static && this_type) {
        /* 静态方法：沿用实例方法的符号规则 `<类符号>_<方法名><签名键>`；无隐藏 this */
        member_sym_into(sym, sizeof sym, csym(this_type), m->name, m->sig_text, 0);
    } else {
        /* 顶层函数：sema 收集阶段写入的限定符号名（`package myapp; namespace math;` → `myapp$math$f`）
         * 无命名空间（文件局部 / 入口）时就是源码名 */
        snprintf(sym, sizeof sym, "%s", (m->symname && m->symname[0]) ? m->symname : m->name);
    }
    /* 文件局部的函数/方法不导出全局符号：无 namespace 即文件局部（规范 5），
     * 其它单元不可能引用；导出反而会跨单元撞符号；`main` 例外（入口） */
    int weak_sym_emit = 0;
    if ((is_method || (m->is_static && this_type)) && this_type) {
        struct mc_class *wmc = find_mc_class(this_type);
        if (wmc && wmc->base.is_external) weak_sym_emit = 1;
    }
    /* 含内联汇编的函数整段标记交优化器/ICF 跳过（块文本另由 INLINE_ASM 块标记标出） */
    int has_inline_asm = !m->is_asm && iasm_list_has(m->body);
    if (has_inline_asm) braw(b, "# MORTISE_INLINE_ASM_FUNC_BEGIN\n");
    {
        int fl = 0;
        if (is_method || (m->is_static && this_type)) {
            struct cg_class *cc = find_class(this_type);
            fl = cc ? cc->filelocal : 0;
        } else {
            fl = (m->decl_ns == NULL) && !(m->name && strcmp(m->name, "main") == 0) && !m->is_export;
        }
        if (!fl) emit_global(b, weak_sym_emit, sym);
    }
    bfmt(b, "%s:\n", sym);
    /* #asm 裸汇编函数：标签后逐字输出原文，不发射序言/尾声/清理帧/异常 handler
     * 标记区间交优化器与 ICF 整段跳过（注释行，汇编器/PE 均忽略） */
    if (m->is_asm) {
        braw(b, "# MORTISE_ASM_BEGIN\n");
        if (m->asm_body && m->asm_body[0]) {
            size_t bl = strlen(m->asm_body);
            braw(b, m->asm_body);
            if (bl && m->asm_body[bl - 1] != '\n') braw(b, "\n");
        }
        braw(b, "# MORTISE_ASM_END\n");
        return;
    }
    /* 易失访问所在函数整段交优化器/ICF 跳过（注释行，汇编器/PE 均忽略） */
    if (m->uses_volatile) braw(b, "# MORTISE_VOLATILE_BEGIN\n");

    struct cg_func f = {0};
    f.ret = m->type;
    f.frame = 40;   /* 预留 rbp-40..rbp-1：其中 rbp-32..rbp-1 为函数清理帧，局部变量在更低位 */
    f.fn_member = m;
    f.fn_file = g_cur_src_file;
    f.fn_pkg = m->decl_pkg;
    f.fn_ns = m->decl_ns;
    int parm_objoff[MC_MAX_ARGS];   /* 复制类型形参的本地对象槽（0 = 非复制类型；栈槽偏移恒为负） */
    int nparm_obj = 0;
    /* 是否为合成的 transform 方法（规范 7.11：体内 `v` 即 this） */
    int is_transform_fn = is_method && m->name && strcmp(m->name, "__transform") == 0;
    if (is_method) {
        add_var(&f, "this", 8, this_type, NULL);
        /* transform 体内规范规定 `v` 即 this（`this` 与 `v` 都可用）
         * `v` 的别名**只在 transform 方法里**建立；任何名为 `v` 的形参
         * 都会在序言里被 rdi（this）覆盖（`void push(s32 v)` 的 v 因此变成 this） */
        if (is_transform_fn) add_var(&f, "v", 8, this_type, NULL);
    }
    /* 动态线程 entry 的形参是**借用视图**（spawnThreadArg 不移动 arg，线程不拥有对象） */
    int thread_entry_fn = (!is_method && m) ? thread_entry_known((const struct mc_node *)m) : 0;
    for (struct mc_node *p = m->params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        const char *tn = class_type_name(pa->type);
        /* 复制类型形参按值传入（规范 10.4）：为形参分配**自己的对象**，
         * 序言里把实参对象逐位拷贝进来，于是形参内的修改不影响调用方 */
        int poff = 0;
        /* 变参形参在函数体里是 `T[]` 借用视图、非元素类型：不按复制类值分配对象，
         * 序言会把数组指针当“复制对象”改写 → foreach 读 `[ps-8]` 垃圾 */
        if (!pa->varargs && pa->type && pa->type->tkind == MT_PRIMARY && pa->type->name &&
            class_is_copy(pa->type->name)) {
            poff = alloc_anon(&f, copy_obj_size(pa->type->name));
        }
        if (nparm_obj < MC_MAX_ARGS) parm_objoff[nparm_obj++] = poff;
        /* 变参形参（规范 6.4）：函数体里就是 `T[]`（借用视图），非元素类型 */
        struct mc_type *ptype = pa->varargs ? arr_of(pa->type) : pa->type;
        const char *ptn = pa->varargs ? NULL : tn;
        struct cg_var *cv = add_var(&f, pa->name, type_size(ptype), ptn, ptype);
        /* 形参按值接收所有权（普通类带析构）：函数内拥有，退出时析构（`this` 除外，为借用） */
        cv->needs_dtor = (strcmp(pa->name, "this") != 0) && !pa->varargs && !thread_entry_fn &&
                         type_has_dtor(pa->type);
        /* 无析构普通类形参同样按值接收所有权：函数内拥有对象块，退出时 __free
         * 与 sema 的 is_owning_type 一致——按值传普通类（非 copy class）即 move
         * `this` 始终是借用，不拥有（字段/对象由调用方负责） */
        /* 变参形参是借用视图（调用方在调用返回后释放包装数组）→ 不拥有 */
        if (strcmp(pa->name, "this") != 0 && !pa->varargs && !thread_entry_fn &&
            type_is_owned_cls(pa->type))
            cv->is_owned_cls = 1;
    }

    /* 函数体外层块按函数作用域生成：变量由函数级清理帧处理，不单独压块清理帧 */
    struct mc_node *stmts = m->body;
    if (stmts && stmts->kind == MCN_BLOCK && !stmts->next)
        stmts = ((struct mc_block *)stmts)->body;
    /* 第一遍：生成函数体到临时缓冲，同时收集局部变量计算帧大小 */
    struct buf body = {0};
    for (struct mc_node *s = stmts; s; s = s->next) gen_stmt(&body, &f, s);
    /* 循环快照标记回填（循环体与 finally handler 两份缓冲） */
    patch_loop_markers(&body, &f);
    patch_loop_markers(&f.land, &f);
    for (struct cg_loop_meta *lm = f.loop_metas; lm;) {
        struct cg_loop_meta *nx = lm->next;
        free(lm);
        lm = nx;
    }
    f.loop_metas = NULL;

    /* 帧对齐到 16 字节（保证嵌套调用前 rsp 16 对齐） */
    f.frame = (f.frame + 15) & ~15;

    /* 函数清理帧判定：拥有型变量/复制类型形参/清理帧/异常帧/非空 handler 需要帧
     * 返回点先按有帧生成，判定无需求时剔除其链恢复 */
    int has_copy_param = 0;
    for (int pi = 0; pi < nparm_obj; pi++)
        if (parm_objoff[pi]) { has_copy_param = 1; break; }
    int any_owned = has_copy_param;
    for (struct cg_var *v = f.all_vars; v && !any_owned; v = v->all_next)
        if (var_owns(v)) any_owned = 1;
    char restore_pat[160];
    snprintf(restore_pat, sizeof restore_pat, "    mov rcx, [rbp-32]\n    mov %s, rcx\n", frame_slot_ref(0));
    struct buf no_frame_body = {0};
    if (body.s) braw(&no_frame_body, body.s);
    buf_remove_all(&no_frame_body, restore_pat);
    int need_frame = any_owned;
    if (!need_frame && f.land.len > 0) need_frame = 1;
    if (!need_frame && no_frame_body.s &&
        (strstr(no_frame_body.s, frame_slot_ref(0)) ||
         strstr(no_frame_body.s, frame_slot_ref(1)) ||
         strstr(no_frame_body.s, "__throw_clean"))) need_frame = 1;
    if (need_frame) free(no_frame_body.s);
    else { free(body.s); body = no_frame_body; }

    /* 收集函数级仍存活的拥有变量（参数与函数体外层变量）
     * 异常经过本函数回绕时在 func_cleanup handler 中析构 */
    struct cg_var *fnv[128]; int nfn = 0;
    for (struct cg_var *v = f.vars; v && nfn < 128; v = v->next)
        if (var_owns(v) && v->alive) fnv[nfn++] = v;
    const char *fclab = NULL; char fclab_buf[48];
    if (need_frame) { fclab = fclab_buf; snprintf(fclab_buf, sizeof fclab_buf, "__fc_%d", g_seq++); }

    /* 序言 */
    braw(b, "    push rbp\n    mov rbp, rsp\n");
    /* 函数清理帧（固定 32 B，位于 rbp-32..rbp-1；f.frame 已预留）：
     * [+0]=入口 __cleanup_top（返回时恢复） [+8]=rbp [+16]=func_cleanup handler */
    if (need_frame) {
        bfmt(b, "    mov rax, %s\n", frame_slot_ref(0));
        braw(b, "    mov [rbp-32], rax\n");
        braw(b, "    mov [rbp-24], rbp\n");
        bfmt(b, "    lea rax, [rip + %s]\n", fclab);
        braw(b, "    mov [rbp-16], rax\n");
        braw(b, "    mov rax, rbp\n    sub rax, 32\n");
        bfmt(b, "    mov %s, rax\n", frame_slot_ref(0));
        /* 帧内**拥有型局部变量**槽位先清零：块清理 handler 可能在任意抛出点回绕，
         * 声明语句可能尚未执行（`throw` 之后的 `A r = ...` 等未初始化槽按对象指针释放）
         * 参数槽随后由传参代码覆盖，清零在传参之前；handler 对未声明局部调用动态 drop
         * 会段错误 */
        for (struct cg_var *v = f.all_vars; v; v = v->all_next)
            if (var_owns(v)) bfmt(b, "    mov qword ptr [rbp%+d], 0\n", v->offset);
    }
    /* System V 传参：整数 → rdi/rsi/rdx/rcx/r8/r9（方法调用的 this 占 rdi），
     * 浮点 → xmm0..xmm7，寄存器用尽后的实参按**参数顺序**压栈，进入函数后在 rbp+16 起
     * 超出 6 个整数寄存器的形参**不落栈**时（第 7 个起永远读到 0） */
    int ireg = 0, xreg = 0, nstack = 0;
    const char *iregs[6] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
    const char *xregs[8] = {"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7"};
    if (is_method) {
        struct cg_var *v = find_var(&f, "this");
        if (v) bfmt(b, "    mov [rbp%+d], rdi\n", v->offset);
        if (is_transform_fn) {
            struct cg_var *vv = find_var(&f, "v");
            if (vv) bfmt(b, "    mov [rbp%+d], rdi\n", vv->offset);
        }
        ireg = 1;
    }
    for (struct mc_node *p = m->params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        struct cg_var *v = find_var(&f, pa->name);
        if (!v) continue;
        /* 变参形参是 `T[]`（指针）→ 走整数寄存器，按元素类型的浮点走 xmm 会读到浮点值当指针 */
        int isf = !pa->varargs && pa->type && pa->type->tkind == MT_PRIMARY &&
                  (strcmp(pa->type->name, "f32") == 0 || strcmp(pa->type->name, "f64") == 0);
        if (isf) {
            if (xreg < 8) {
                if (v->size == 4) bfmt(b, "    movss [rbp%+d], %s\n", v->offset, xregs[xreg]);
                else bfmt(b, "    movsd [rbp%+d], %s\n", v->offset, xregs[xreg]);
            } else {
                bfmt(b, "    mov rax, [rbp%+d]\n", 16 + nstack * 8);   /* 栈上传参 */
                bfmt(b, "    mov [rbp%+d], rax\n", v->offset);
                nstack++;
            }
            xreg++;
        } else {
            if (ireg < 6) bfmt(b, "    mov [rbp%+d], %s\n", v->offset, iregs[ireg]);
            else {
                bfmt(b, "    mov rax, [rbp%+d]\n", 16 + nstack * 8);   /* 栈上传参 */
                bfmt(b, "    mov [rbp%+d], rax\n", v->offset);
                nstack++;
            }
            ireg++;
        }
    }
    /* 复制类型形参按值传入（规范 10.4）：主循环已把实参对象指针存进形参槽，
     * 这里再把它拷贝到形参**自己的对象**里并改指该对象 —— 形参内的修改不影响调用方 */
    {
        int pi = 0;
        for (struct mc_node *p = m->params; p; p = p->next, pi++) {
            if (pi >= nparm_obj || parm_objoff[pi] == 0) continue;   /* 0 = 非复制类型形参 */
            struct mc_param *pa = (struct mc_param *)p;
            struct cg_var *v = find_var(&f, pa->name);
            if (!v || !pa->type || !pa->type->name) continue;
            bfmt(b, "    mov rsi, [rbp%+d]\n", v->offset);
            bfmt(b, "    lea rdi, [rbp%+d]\n", parm_objoff[pi]);
            bfmt(b, "    lea rax, [%s]\n", vt_sym(pa->type->name));
            braw(b, "    mov [rdi], rax\n");
            emit_byte_copy(b, copy_obj_size(pa->type->name));
            bfmt(b, "    mov [rbp%+d], rdi\n", v->offset);
        }
    }
    if (f.frame > 0) bfmt(b, "    sub rsp, %d\n", f.frame);

    /* 构造器：未显式写 `super(...)` 时隐式调用父类无参构造器（规范 7.10）
     * 无参构造器按 sig_text == "$0" 找（父类可重载构造器） */
    if (is_method && m->base.kind == MCN_CONSTRUCTOR && this_type && !first_super_call(m->body)) {
        struct mc_class *cc2 = find_mc_class(this_type);
        const char *par2 = mc_parent_key(cc2);
        int phas2 = 0;
        const struct mc_node *ct2 = par2 ? class_zero_arg_ctor(par2, &phas2) : NULL;
        if (par2 && phas2 && ct2) {           /* 父类有构造器且为无参 → 隐式 super() */
            struct cg_var *tv2 = find_var(&f, "this");
            if (tv2) bfmt(b, "    mov rdi, [rbp%+d]\n", tv2->offset);
            emit_ctor_call_sym(b, csym(par2), ct2);
        }
    }

    /* 函数体 */
    if (body.s) braw(b, body.s);
    free(body.s);

    /* 函数体结束：释放剩余类局部变量 */
    destroy_live(b, &f);

    /* 弹出函数清理帧（用 rbp-32 存的人口链值恢复链指针）；用 rcx 以免破坏返回值 */
    if (need_frame) {
        bfmt(b, "    mov rcx, [rbp%+d]\n", -32);
        bfmt(b, "    mov %s, rcx\n", frame_slot_ref(0));
    }

    /* 兜底返回（无 return 时） */
    braw(b, "    leave\n    ret\n");

    /* 异常回绕 handler：到达本函数帧时析构函数级拥有变量（参数），继续向外回绕 */
    if (need_frame) {
        bfmt(b, "%s:\n", fclab);
        braw(b, "    mov rbp, [rdi+8]\n");   /* 恢复本函数 rbp（handler 用 [rbp+off] 析构槽位） */
        for (int i = 0; i < nfn; i++)
            emit_destroy_var(b, &f, fnv[i]);
        braw(b, "    jmp __throw_clean\n");
    }

    /* 各 try 落地 handler 与块清理 handler（仅供 __throw 跳转） */
    if (f.land.s) { braw(b, f.land.s); free(f.land.s); }
    if (m->uses_volatile) braw(b, "# MORTISE_VOLATILE_END\n");
    if (has_inline_asm) braw(b, "# MORTISE_INLINE_ASM_FUNC_END\n");
}

/* `iteration T { ... }`：发射成虚表方法 `<类>___iteration`，返回 `T[]`
 * 复用 gen_func 的方法通道（rdi = 本对象）；返回类型包成 `T[]`——与 sema 的 check_func 对称
 * 接口里的无体声明不发射函数（虚表槽为 0，实现类覆盖） */
static void gen_iteration_member(struct buf *b, struct mc_member *mb, const char *cls);

/* 把 `transform <T> {...}` / `from <S> v {...}` 编译成类方法 `<类>___transform` / `<类>___from`
 * - transform：无参、返回目标类型，体内 `this`/`v` 都是本对象
 * - from：单参（源值，名字取自声明），返回本类（体内 `construct ...` 或 `return new 本类(...)`） */
static void gen_conv_member(struct buf *b, struct mc_member *mb, const char *cls)
{
    struct mc_member tmp = {0};
    tmp.base.kind = MCN_METHOD;
    tmp.access = mb->access;
    tmp.body = mb->body;
    tmp.uses_volatile = mb->uses_volatile;
    if (mb->base.kind == MCN_TRANSFORM) {
        /* 方法名里带目标类型：`<类>___transform$<类型>`（同类多目标不冲突） */
        char name[400], suf[256];
        conv_type_suffix_into(mb->type, suf, sizeof suf);
        snprintf(name, sizeof name, "__transform$%s", suf);
        tmp.name = name;
        tmp.type = mb->type;
        gen_func(b, &tmp, 1, cls);            /* 方法：rdi = 本对象（this / v） */
        return;
    }
    /* from：**非方法**，rdi 是源值，不传对象指针；按普通函数生成（无 `this`） */
    {
        char sym[400];
        struct mc_param *p = (struct mc_param *)calloc(1, sizeof *p);
        p->base.kind = MCN_PARAM;
        p->name = mb->from_var ? mb->from_var : (char *)"__src";
        p->type = mb->type;
        {
            char suf[256];
            conv_type_suffix_into(mb->type, suf, sizeof suf);
            snprintf(sym, sizeof sym, "%s___from$%s", csym(cls), suf);
        }
        tmp.name = sym;
        tmp.type = (struct mc_type *)class_name_type(cls);
        /* 转换函数的**导出属性跟随类**：`from` 按普通函数生成（rdi 是源值），而
         * 普通函数的 `.global` 判定靠 `decl_ns` —— 临时结构体里为 NULL 会被当成
         * 文件局部 ⇒ 库导出类的 `___from` 不发全局符号 ⇒ 跨单元转换链接不到
         * （应用侧编译通过、运行崩溃）；故从类声明继承 pkg/ns */
        {
            struct mc_class *cc = find_mc_class(cls);
            tmp.decl_pkg = cc ? cc->decl_pkg : NULL;
            tmp.decl_ns = cc ? cc->decl_ns : NULL;
        }
        tmp.params = (struct mc_node *)p;
        if (!g_conv_from_cls) g_conv_from_cls = cls;
        gen_func(b, &tmp, 0, NULL);
        g_conv_from_cls = NULL;
    }
}

/* `iteration T { ... }`：发射成 `<类>___iteration`（返回 T[]），供虚表槽复用 */
static void gen_iteration_member(struct buf *b, struct mc_member *mb, const char *cls)
{
    if (!mb->body) return;                 /* 接口纯声明：虚表槽 0，无需发射 */
    struct mc_member tmp = {0};
    tmp.base.kind = MCN_METHOD;
    tmp.access = mb->access;
    tmp.name = (char *)"__iteration";
    tmp.body = mb->body;
    tmp.uses_volatile = mb->uses_volatile;
    {
        struct mc_type *arr = (struct mc_type *)calloc(1, sizeof *arr);
        arr->base.kind = MCN_TYPE;
        arr->tkind = MT_ARRAY;
        arr->elem = mb->type;
        tmp.type = arr;
    }
    /* `__iteration` 的**第二返回值**：`rdx` = 有效元素个数
     * `-1` 表示「未提供，调用方按数组头遍历」（现有实现全部走这条 ⇒ 零改动）
     * 由 return 的码生负责写 rdx（见 MCN_RETURN 分支） */
    {
        int saved = g_gen_iteration;
        g_gen_iteration = 1;
        gen_func(b, &tmp, 1, cls);
        g_gen_iteration = saved;
    }
}

/* 入口符号名：顶层 `main` 的限定符号名（sema 写入 mc_member.symname）
 * `main` 在命名空间里时符号名会被 mangle，`_start` 调到同一个名字 */
static const char *entry_sym(const struct mc_node *root)
{
    for (const struct mc_node *n = root; n; n = n->next)
        if (n->kind == MCN_METHOD && ((const struct mc_member *)n)->name &&
            strcmp(((const struct mc_member *)n)->name, "main") == 0) {
            const struct mc_member *m = (const struct mc_member *)n;
            return (m->symname && m->symname[0]) ? m->symname : m->name;
        }
    return "main";
}

/* 运行时：异常回绕链 + 可释放堆分配器 + 越界助手（库单元跳过，见 g_library_mode） */
#define RT_MSG_UNCAUGHT "runtime error: uncaught exception"
#define RT_MSG_UNCAUGHT_AT "runtime error: uncaught exception at line "
#define RT_MSG_DOUBLE_FREE "runtime error: double free"
#define RT_MSG_OOM "runtime error: allocation failed (out of memory or invalid array size)"
#define RT_MSG_OOM_AT "runtime error: allocation failed at line "
#define RT_MSG_CAST_AT "runtime error: invalid type cast at line "
#define RT_MSG_CAST "runtime error: invalid type cast"
#define RT_MSG_BOUNDS "runtime error: array index out of bounds"
#define RT_MSG_BOUNDS_AT "runtime error: array index out of bounds at line "
#define RT_MSG_NIL_AT "runtime error: null dereference at line "
#define RT_MSG_NIL "runtime error: null dereference"
#define RT_MSG_LEAK "runtime error: memory leak detected at exit"

/* 运行时错误信息：先在 rodata 存字符串，失败路径把消息写到 stderr(fd=2) 再以约定退出码结束
 * 这样 `--bounds-check` / 未捕获异常 / 双重释放等不再“静默退出”，便于定位 */
static void rt_rodata_msg(struct buf *b, const char *label, const char *msg)
{
    bfmt(b, "%s:\n    .asciz \"%s\\n\"\n", label, msg);
}
static void rt_write_err(struct buf *b, const char *label, const char *msg)
{
    if (target_windows()) {
        /* Windows：stderr 经 __win_write（GetStdHandle + WriteFile），参数按内部 SysV 约定 */
        bfmt(b, "    lea rdi, [rip + %s]\n", label);
        bfmt(b, "    mov esi, %d\n", (int)strlen(msg) + 1);
        braw(b, "    mov edx, 2\n");
        braw(b, "    call __win_write\n");
        return;
    }
    if (target_tenon()) {
        /* Tenon 没有 fd 概念：SYS_MORTISE_WRITE(11) 只收**一个** NUL 结尾字符串指针
         * （内核把它同时写到 framebuffer 终端与串口）；消息直接进 rdi，不带长度 */
        bfmt(b, "    lea rdi, [rip + %s]\n", label);
        braw(b, "    mov eax, 11\n");
        braw(b, "    syscall\n");
        return;
    }
    bfmt(b, "    mov eax, 1\n");
    bfmt(b, "    mov edi, 2\n");
    bfmt(b, "    lea rsi, [rip + %s]\n", label);
    bfmt(b, "    mov edx, %d\n", (int)strlen(msg) + 1);
    braw(b, "    syscall\n");
}

/* ---- Windows（PE32+）运行时：参数/环境、堆、时钟（docs/14 P3）----
 * 只在 --target windows 下发射；内部实参沿用 SysV 约定（rdi/rsi/rdx，与码生其余部分一致）
 * 与 Win32 交界处按 Win64 约定转换：rsp 16 字节对齐 + 32 字节 shadow space，
 * 局部槽一律放在 shadow space 之上（`and rsp, -16; sub rsp, 64` 之后的 [rsp+32, rsp+64)）
 * Win32 与 SysV 的非易失寄存器集合相同（rbx/rbp/rdi/rsi/r12–r15），边界处无需额外保存 */
static void emit_win_runtime(struct buf *b)
{
    /* 静态缓冲：命令行与环境块各 ≤ 32767 个 UTF-16 单元（Windows 上限），
     * UTF-8 最坏 3 字节/单元 ⇒ 128 KiB 足够；参数表 1024 项、环境表 4096 项，
     * 超出部分截断（Windows 侧的极端上限，正常进程远低于此） */
    braw(b, "    .section .bss\n");
    braw(b, "    .global __argv_ptrs\n");
    braw(b, "__argv_ptrs:\n    .zero 8192\n");
    braw(b, "    .global __win_cmdline\n");
    braw(b, "__win_cmdline:\n    .zero 131072\n");
    braw(b, "    .global __win_envbuf\n");
    braw(b, "__win_envbuf:\n    .zero 131072\n");
    braw(b, "    .global __env_ptrs\n");
    braw(b, "__env_ptrs:\n    .zero 32768\n");
    braw(b, "    .global __win_qpfreq\n");
    braw(b, "__win_qpfreq:\n    .zero 8\n");
    braw(b, "    .section .text\n");
    /* UTF-16LE → UTF-8：rdi = 源串（NUL 结尾）、rsi = 目标缓冲
     * 返回 rax = 字节数（不含 NUL），出口 rdi 停在源串的 NUL 单元上（调用方 add rdi, 2 前进）
     * 代理对按 4 字节编码；孤立代理项写 U+FFFD（EF BF BD） */
    braw(b, "__win_utf16_to_utf8:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 16\n");
    braw(b, "    mov [rbp - 8], rsi\n");
    braw(b, "    mov r8, rsi\n");
    braw(b, ".Lu16_loop:\n");
    braw(b, "    movzx eax, word ptr [rdi]\n");
    braw(b, "    test eax, eax\n");
    braw(b, "    jz .Lu16_done\n");
    braw(b, "    add rdi, 2\n");
    braw(b, "    cmp eax, 55296\n");
    braw(b, "    jb .Lu16_emit\n");
    braw(b, "    cmp eax, 56320\n");
    braw(b, "    jb .Lu16_high\n");
    braw(b, "    mov eax, 65533\n");
    braw(b, "    jmp .Lu16_emit\n");
    braw(b, ".Lu16_high:\n");
    braw(b, "    movzx ecx, word ptr [rdi]\n");
    braw(b, "    mov edx, ecx\n");
    braw(b, "    and edx, 64512\n");
    braw(b, "    cmp edx, 56320\n");
    braw(b, "    jne .Lu16_repl\n");
    braw(b, "    add rdi, 2\n");
    braw(b, "    sub eax, 55296\n");
    braw(b, "    shl eax, 10\n");
    braw(b, "    sub ecx, 56320\n");
    braw(b, "    add eax, ecx\n");
    braw(b, "    add eax, 65536\n");
    braw(b, "    jmp .Lu16_emit4\n");
    braw(b, ".Lu16_repl:\n");
    braw(b, "    mov eax, 65533\n");
    braw(b, ".Lu16_emit:\n");
    braw(b, "    cmp eax, 128\n");
    braw(b, "    jae .Lu16_two\n");
    braw(b, "    mov [r8], al\n");
    braw(b, "    add r8, 1\n");
    braw(b, "    jmp .Lu16_loop\n");
    braw(b, ".Lu16_two:\n");
    braw(b, "    cmp eax, 2048\n");
    braw(b, "    jae .Lu16_three\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    shr ecx, 6\n");
    braw(b, "    or ecx, 192\n");
    braw(b, "    mov [r8], cl\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    and ecx, 63\n");
    braw(b, "    or ecx, 128\n");
    braw(b, "    mov [r8 + 1], cl\n");
    braw(b, "    add r8, 2\n");
    braw(b, "    jmp .Lu16_loop\n");
    braw(b, ".Lu16_three:\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    shr ecx, 12\n");
    braw(b, "    or ecx, 224\n");
    braw(b, "    mov [r8], cl\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    shr ecx, 6\n");
    braw(b, "    and ecx, 63\n");
    braw(b, "    or ecx, 128\n");
    braw(b, "    mov [r8 + 1], cl\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    and ecx, 63\n");
    braw(b, "    or ecx, 128\n");
    braw(b, "    mov [r8 + 2], cl\n");
    braw(b, "    add r8, 3\n");
    braw(b, "    jmp .Lu16_loop\n");
    braw(b, ".Lu16_emit4:\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    shr ecx, 18\n");
    braw(b, "    or ecx, 240\n");
    braw(b, "    mov [r8], cl\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    shr ecx, 12\n");
    braw(b, "    and ecx, 63\n");
    braw(b, "    or ecx, 128\n");
    braw(b, "    mov [r8 + 1], cl\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    shr ecx, 6\n");
    braw(b, "    and ecx, 63\n");
    braw(b, "    or ecx, 128\n");
    braw(b, "    mov [r8 + 2], cl\n");
    braw(b, "    mov ecx, eax\n");
    braw(b, "    and ecx, 63\n");
    braw(b, "    or ecx, 128\n");
    braw(b, "    mov [r8 + 3], cl\n");
    braw(b, "    add r8, 4\n");
    braw(b, "    jmp .Lu16_loop\n");
    braw(b, ".Lu16_done:\n");
    braw(b, "    mov byte ptr [r8], 0\n");
    braw(b, "    mov rax, r8\n");
    braw(b, "    sub rax, [rbp - 8]\n");
    braw(b, "    mov rsp, rbp\n");
    braw(b, "    pop rbp\n");
    braw(b, "    ret\n");
    /* 命令行切分（CommandLineToArgvW 的规则，就地压缩到同一缓冲）：rdi = UTF-8 命令行、
     * rsi = 指针表、rdx = 表容量（含结尾空项）；返回 rax = 参数个数
     * 反斜杠只在引号前成对折半、引号前的奇数个反斜杠转义一个引号、引号成对切换引号态
     * UTF-8 多字节序列的字节都 ≥ 0x80，与空格/引号/反斜杠不重叠，故按字节处理即正确 */
    braw(b, "__win_split_args:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 16\n");
    braw(b, "    mov [rbp - 8], rsi\n");
    braw(b, "    mov [rbp - 16], rdx\n");
    braw(b, "    mov r11, rdi\n");            /* 输出游标 = 输入同一缓冲（就地压缩） */
    braw(b, "    xor r9d, r9d\n");
    braw(b, "    xor r10d, r10d\n");
    braw(b, ".Lwa_skip:\n");
    braw(b, "    mov al, [rdi]\n");
    braw(b, "    cmp al, 32\n");
    braw(b, "    je .Lwa_skip1\n");
    braw(b, "    cmp al, 9\n");
    braw(b, "    jne .Lwa_arg\n");
    braw(b, ".Lwa_skip1:\n");
    braw(b, "    add rdi, 1\n");
    braw(b, "    jmp .Lwa_skip\n");
    braw(b, ".Lwa_arg:\n");
    braw(b, "    test al, al\n");
    braw(b, "    jz .Lwa_end\n");
    braw(b, "    mov rcx, [rbp - 16]\n");
    braw(b, "    sub rcx, 1\n");
    braw(b, "    cmp r9, rcx\n");
    braw(b, "    jae .Lwa_end\n");
    braw(b, "    mov rcx, [rbp - 8]\n");
    braw(b, "    mov [rcx + r9*8], r11\n");     /* 参数起点 = 当前输出游标 */
    braw(b, "    add r9, 1\n");
    braw(b, ".Lwa_loop:\n");
    braw(b, "    mov al, [rdi]\n");
    braw(b, "    test al, al\n");
    braw(b, "    jz .Lwa_arg_end\n");
    braw(b, "    cmp al, 92\n");
    braw(b, "    jne .Lwa_not_bs\n");
    braw(b, "    xor r8d, r8d\n");
    braw(b, ".Lwa_bs_count:\n");
    braw(b, "    mov al, [rdi]\n");
    braw(b, "    cmp al, 92\n");
    braw(b, "    jne .Lwa_bs_done\n");
    braw(b, "    add rdi, 1\n");
    braw(b, "    add r8, 1\n");
    braw(b, "    jmp .Lwa_bs_count\n");
    braw(b, ".Lwa_bs_done:\n");
    braw(b, "    cmp al, 34\n");
    braw(b, "    jne .Lwa_bs_plain\n");
    braw(b, "    mov rcx, r8\n");
    braw(b, "    shr rcx, 1\n");
    braw(b, ".Lwa_bs_half:\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lwa_bs_parity\n");
    braw(b, "    mov byte ptr [r11], 92\n");
    braw(b, "    add r11, 1\n");
    braw(b, "    sub rcx, 1\n");
    braw(b, "    jmp .Lwa_bs_half\n");
    braw(b, ".Lwa_bs_parity:\n");
    braw(b, "    test r8, 1\n");
    braw(b, "    jz .Lwa_quote_toggle\n");
    braw(b, "    mov byte ptr [r11], 34\n");
    braw(b, "    add r11, 1\n");
    braw(b, "    add rdi, 1\n");
    braw(b, "    jmp .Lwa_loop\n");
    braw(b, ".Lwa_quote_toggle:\n");
    braw(b, "    add rdi, 1\n");
    braw(b, "    xor r10d, 1\n");
    braw(b, "    jmp .Lwa_loop\n");
    braw(b, ".Lwa_bs_plain:\n");
    braw(b, "    mov rcx, r8\n");
    braw(b, ".Lwa_bs_emit:\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lwa_loop\n");
    braw(b, "    mov byte ptr [r11], 92\n");
    braw(b, "    add r11, 1\n");
    braw(b, "    sub rcx, 1\n");
    braw(b, "    jmp .Lwa_bs_emit\n");
    braw(b, ".Lwa_not_bs:\n");
    braw(b, "    cmp al, 34\n");
    braw(b, "    je .Lwa_quote\n");
    braw(b, "    test r10d, r10d\n");
    braw(b, "    jnz .Lwa_put\n");
    braw(b, "    cmp al, 32\n");
    braw(b, "    je .Lwa_arg_end\n");
    braw(b, "    cmp al, 9\n");
    braw(b, "    je .Lwa_arg_end\n");
    braw(b, ".Lwa_put:\n");
    braw(b, "    mov [r11], al\n");
    braw(b, "    add r11, 1\n");
    braw(b, "    add rdi, 1\n");
    braw(b, "    jmp .Lwa_loop\n");
    braw(b, ".Lwa_quote:\n");
    braw(b, "    add rdi, 1\n");
    braw(b, "    xor r10d, 1\n");
    braw(b, "    jmp .Lwa_loop\n");
    braw(b, ".Lwa_arg_end:\n");
    braw(b, "    mov byte ptr [r11], 0\n");
    braw(b, "    add r11, 1\n");
    braw(b, "    jmp .Lwa_skip\n");
    braw(b, ".Lwa_end:\n");
    braw(b, "    mov rcx, [rbp - 8]\n");
    braw(b, "    mov qword ptr [rcx + r9*8], 0\n");
    braw(b, "    mov rax, r9\n");
    braw(b, "    mov rsp, rbp\n");
    braw(b, "    pop rbp\n");
    braw(b, "    ret\n");
    /* 入口初始化：命令行 → __argv_ptrs（NULL 结尾），环境块 → __env_ptrs（NULL 结尾）
     * 环境块用 FreeEnvironmentStringsW 归还；__envp 指向 __env_ptrs 供 __getenv 使用
     * 环境变量名按字节精确匹配（与 Linux 目标一致，不做 Windows 的大小写折叠） */
    braw(b, "__win_init:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 96\n");
    braw(b, "    call qword ptr [rip + __imp_GetCommandLineW]\n");
    braw(b, "    mov rdi, rax\n");
    braw(b, "    lea rsi, [rip + __win_cmdline]\n");
    braw(b, "    call __win_utf16_to_utf8\n");
    braw(b, "    lea rdi, [rip + __win_cmdline]\n");
    braw(b, "    lea rsi, [rip + __argv_ptrs]\n");
    braw(b, "    mov edx, 1024\n");
    braw(b, "    call __win_split_args\n");
    braw(b, "    call qword ptr [rip + __imp_GetEnvironmentStringsW]\n");
    braw(b, "    mov [rbp - 8], rax\n");
    braw(b, "    lea rax, [rip + __win_envbuf]\n");
    braw(b, "    mov [rbp - 16], rax\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    mov [rbp - 24], rax\n");
    braw(b, "    mov rax, [rbp - 8]\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jz .Lwi_none\n");
    braw(b, "    mov [rbp - 32], rax\n");
    braw(b, ".Lwi_loop:\n");
    braw(b, "    mov rax, [rbp - 32]\n");
    braw(b, "    movzx eax, word ptr [rax]\n");
    braw(b, "    test eax, eax\n");
    braw(b, "    jz .Lwi_end\n");
    braw(b, "    mov rcx, [rbp - 24]\n");
    braw(b, "    cmp rcx, 4095\n");
    braw(b, "    jae .Lwi_end\n");
    braw(b, "    lea rdx, [rip + __env_ptrs]\n");
    braw(b, "    mov rax, [rbp - 16]\n");
    braw(b, "    mov [rdx + rcx*8], rax\n");
    braw(b, "    add rcx, 1\n");
    braw(b, "    mov [rbp - 24], rcx\n");
    braw(b, "    mov rdi, [rbp - 32]\n");
    braw(b, "    mov rsi, [rbp - 16]\n");
    braw(b, "    call __win_utf16_to_utf8\n");
    braw(b, "    mov rcx, [rbp - 16]\n");
    braw(b, "    add rcx, rax\n");
    braw(b, "    add rcx, 1\n");
    braw(b, "    mov [rbp - 16], rcx\n");
    braw(b, "    add rdi, 2\n");
    braw(b, "    mov [rbp - 32], rdi\n");
    braw(b, "    jmp .Lwi_loop\n");
    braw(b, ".Lwi_end:\n");
    braw(b, "    lea rdx, [rip + __env_ptrs]\n");
    braw(b, "    mov rcx, [rbp - 24]\n");
    braw(b, "    mov qword ptr [rdx + rcx*8], 0\n");
    braw(b, "    mov [rip + __envp], rdx\n");
    braw(b, "    mov rcx, [rbp - 8]\n");
    braw(b, "    call qword ptr [rip + __imp_FreeEnvironmentStringsW]\n");
    braw(b, "    jmp .Lwi_done\n");
    braw(b, ".Lwi_none:\n");
    braw(b, "    lea rdx, [rip + __env_ptrs]\n");
    braw(b, "    mov qword ptr [rdx], 0\n");
    braw(b, "    mov [rip + __envp], rdx\n");
    braw(b, ".Lwi_done:\n");
    braw(b, "    mov rsp, rbp\n");
    braw(b, "    pop rbp\n");
    braw(b, "    ret\n");
    /* VirtualAlloc(NULL, size, MEM_COMMIT|MEM_RESERVE=12288, PAGE_READWRITE=4)
     * 返回块基址（64 KiB 对齐、已清零），失败返回 0 —— 与 mmap 的「页对齐、清零」语义一致 */
    braw(b, "__win_virtual_alloc:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    and rsp, -16\n");
    braw(b, "    sub rsp, 64\n");
    braw(b, "    xor ecx, ecx\n");
    braw(b, "    mov rdx, rdi\n");
    braw(b, "    mov r8d, 12288\n");
    braw(b, "    mov r9d, 4\n");
    braw(b, "    call qword ptr [rip + __imp_VirtualAlloc]\n");
    braw(b, "    mov rsp, rbp\n");
    braw(b, "    pop rbp\n");
    braw(b, "    ret\n");
    /* clock_gettime 的 Win32 实现：rdi = clockid（0 = CLOCK_REALTIME，其余 = 单调）、
     * rsi = 输出 [秒, 纳秒]；返回 0
     * 墙钟 = GetSystemTimePreciseAsFileTime（100ns，1601 起）− 116444736000000000
     * 单调 = QueryPerformanceCounter / QueryPerformanceFrequency（频率首次取后缓存） */
    braw(b, "__win_clock_gettime:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 96\n");
    braw(b, "    mov [rbp - 8], rsi\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jnz .Lcgt_mono\n");
    braw(b, "    lea rcx, [rbp - 32]\n");
    braw(b, "    call qword ptr [rip + __imp_GetSystemTimePreciseAsFileTime]\n");
    braw(b, "    mov rax, [rbp - 32]\n");
    braw(b, "    mov rdx, 116444736000000000\n");
    braw(b, "    sub rax, rdx\n");
    braw(b, "    xor edx, edx\n");
    braw(b, "    mov rcx, 10000000\n");
    braw(b, "    div rcx\n");
    braw(b, "    mov rsi, [rbp - 8]\n");
    braw(b, "    mov [rsi], rax\n");
    braw(b, "    imul rdx, rdx, 100\n");
    braw(b, "    mov [rsi + 8], rdx\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    mov rsp, rbp\n");
    braw(b, "    pop rbp\n");
    braw(b, "    ret\n");
    braw(b, ".Lcgt_mono:\n");
    braw(b, "    lea rcx, [rbp - 40]\n");
    braw(b, "    call qword ptr [rip + __imp_QueryPerformanceCounter]\n");
    braw(b, "    mov rax, [rbp - 40]\n");
    braw(b, "    mov rcx, [rip + __win_qpfreq]\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jnz .Lcgt_have\n");
    braw(b, "    lea rcx, [rbp - 48]\n");
    braw(b, "    call qword ptr [rip + __imp_QueryPerformanceFrequency]\n");
    braw(b, "    mov rcx, [rbp - 48]\n");
    braw(b, "    mov [rip + __win_qpfreq], rcx\n");
    braw(b, "    mov rax, [rbp - 40]\n");
    braw(b, ".Lcgt_have:\n");
    braw(b, "    xor edx, edx\n");
    braw(b, "    div rcx\n");
    braw(b, "    mov rsi, [rbp - 8]\n");
    braw(b, "    mov [rsi], rax\n");
    braw(b, "    mov rax, rdx\n");
    braw(b, "    imul rax, rax, 1000000000\n");
    braw(b, "    xor edx, edx\n");
    braw(b, "    div rcx\n");
    braw(b, "    mov [rsi + 8], rax\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    mov rsp, rbp\n");
    braw(b, "    pop rbp\n");
    braw(b, "    ret\n");
    /* Sleep(ms)：rdi = 毫秒；返回 0 */
    braw(b, "__win_sleep:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    and rsp, -16\n");
    braw(b, "    sub rsp, 64\n");
    braw(b, "    mov ecx, edi\n");
    braw(b, "    call qword ptr [rip + __imp_Sleep]\n");
    braw(b, "    mov rsp, rbp\n");
    braw(b, "    pop rbp\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    ret\n");
    /* GetCurrentProcessId()：返回 eax（写 eax 已把 rax 高 32 位清零） */
    braw(b, "__win_getpid:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    and rsp, -16\n");
    braw(b, "    sub rsp, 64\n");
    braw(b, "    call qword ptr [rip + __imp_GetCurrentProcessId]\n");
    braw(b, "    mov rsp, rbp\n");
    braw(b, "    pop rbp\n");
    braw(b, "    mov eax, eax\n");
    braw(b, "    ret\n");
}

static void emit_runtime(struct buf *b)
{
    /* 异常运行时 —— 作用域感知回绕
     * __exc_top：try 异常帧链（setjmp 上下文 + 清理边界 + 落地 handler），用于 catch 落地
     * __cleanup_top：作用域/函数清理帧链（持有作用域拥有的变量），回绕时逐帧析构
     * __exc_value：抛出的值（rax）跨逐帧清理保存
     * try 帧布局（48 B）：
     *   [+0]=rsp [+8]=rbp [+16]=setjmp返回点 [+24]=prev __exc_top
     *   [+32]=清理边界（try 建立时 __cleanup_top） [+40]=落地 handler（销毁 try 体拥有变量→恢复 setjmp）
     * 清理帧布局（32 B）：[+0]=next [+8]=rbp [+16]=handler（析构本作用域拥有的变量→jmp __throw_clean） */
    braw(b, ".section .rodata\n");
    bfmt(b, ".LRTERR_UNCAUGHT_AT:\n    .asciz \"%s\"\n", RT_MSG_UNCAUGHT_AT);
    bfmt(b, ".LRTERR_UNCAUGHT_END:\n    .asciz \"\\n\"\n");
    rt_rodata_msg(b, ".LRTERR_DOUBLE_FREE", RT_MSG_DOUBLE_FREE);
    bfmt(b, ".LRTERR_OOM_AT:\n    .asciz \"%s\"\n", RT_MSG_OOM_AT);
    bfmt(b, ".LRTERR_OOM_END:\n    .asciz \"\\n\"\n");
    bfmt(b, ".LRTERR_CAST_AT:\n    .asciz \"%s\"\n", RT_MSG_CAST_AT);
    bfmt(b, ".LRTERR_CAST_END:\n    .asciz \"\\n\"\n");
    bfmt(b, ".LRTERR_BOUNDS_AT:\n    .asciz \"%s\"\n", RT_MSG_BOUNDS_AT);
    bfmt(b, ".LRTERR_BOUNDS_END:\n    .asciz \"\\n\"\n");
    bfmt(b, ".LRTERR_NIL_AT:\n    .asciz \"%s\"\n", RT_MSG_NIL_AT);
    bfmt(b, ".LRTERR_NIL_END:\n    .asciz \"\\n\"\n");
    bfmt(b, ".LRTERR_LEAK_PROMPT:\n    .asciz \"%s: \"\n", "runtime error: memory leak detected at exit");
    bfmt(b, ".LRTERR_LEAK_TAIL:\n    .asciz \" block(s)\\n\"\n");
    if (target_windows()) {
        /* Windows 的运行时错误消息不带行号（行号拼装是宿主/ Tenon 的路径）：
         * 文案与 *_AT 版本相同前缀，写出走 __win_write */
        rt_rodata_msg(b, ".LRTERR_UNCAUGHT", RT_MSG_UNCAUGHT);
        rt_rodata_msg(b, ".LRTERR_OOM", RT_MSG_OOM);
        rt_rodata_msg(b, ".LRTERR_CAST", RT_MSG_CAST);
        rt_rodata_msg(b, ".LRTERR_BOUNDS", RT_MSG_BOUNDS);
        rt_rodata_msg(b, ".LRTERR_NIL", RT_MSG_NIL);
    }
    braw(b, ".section .bss\n");
    /* ---- 每线程状态块----
     *
     * 布局（r14 指向块首）：
     *   [r14 +  0] = __cleanup_top   作用域清理帧链栈顶
     *   [r14 +  8] = __exc_top       异常清理帧链栈顶
     *   [r14 + 16] = 当前线程 id（0 = 主线程）
     *
     * 帧链**每线程独立**：`clone` 出的两个线程若共享这两个帧链，一个线程抛异常 /
     * 退出作用域会把另一个线程的帧当成自己的 → 帧链错乱、跳回错误地址
     * r14 相对后，每个线程有自己的块，帧链天然隔离
     *
     * 目前只有主线程一份（`__tstate_main`），多线程创建（`clone`）尚未接入
     * 但接口已经就位：新线程只要把自己那块的首地址装进 r14 即可
     *
     * `__exc_top` / `__cleanup_top` 两个全局**保留为别名**：库单元（`--obj` 产物）
     * 与已编译的旧对象按 `[rip + __cleanup_top]` 访问，主线程与它们同址，
     * 库里的 try/catch 会写到与主程序不同的槽位 */
    /* 三个符号**顺序紧邻**定义，于是 __tstate_main 就是块首：
     *   __cleanup_top   = +0（旧对象/库单元按 `[rip + __cleanup_top]` 访问的就是这一格）
     *   __exc_top       = +8
     *   __tstate_tid    = +16
     * 主线程把 r14 指向 __tstate_main，就与这两个旧符号**同址**，库里的 try/catch 照旧工作 */
    braw(b, "    .global __tstate_main\n");
    braw(b, "    .global __cleanup_top\n");
    braw(b, "__cleanup_top:\n");
    braw(b, "__tstate_main:\n    .zero 8\n");   /* [r14 + 0] */
    braw(b, "    .global __exc_top\n");
    braw(b, "__exc_top:\n    .zero 8\n");       /* [r14 + 8] */
    braw(b, "    .global __tstate_tid\n");
    braw(b, "__tstate_tid:\n    .zero 8\n");    /* [r14 + 16] */
    /* [r14 + 64] = 每线程小对象缓存：17 个尺寸档链头 + 计数（偏移 200） */
    braw(b, "__tstate_cache_pad:\n    .zero 40\n");
    braw(b, "__tstate_cache:\n    .zero 144\n");
    braw(b, ".global __exc_value\n");
    braw(b, "__exc_value:\n    .zero 8\n");
    braw(b, ".global __envp\n");
    braw(b, "__envp:\n    .zero 8\n");
    braw(b, ".global __exc_is_obj\n");
    braw(b, "__exc_is_obj:\n    .zero 8\n");   /* 抛出值是否为类实例（1=对象指针 / 0=标量或浮点位模式） */
    braw(b, ".global __exc_kind\n");           /* 非对象异常的类型标签（见 exc_kind_of_type）：
 * 库单元的抛出点也要写它 → `.global`（阶段 2） */
    braw(b, "__exc_kind:\n    .zero 8\n");
    braw(b, ".global __exc_line\n");
    braw(b, "__exc_line:\n    .zero 8\n");
    braw(b, ".global __live_blocks\n");
    braw(b, "__live_blocks:\n    .zero 8\n");
    braw(b, ".section .text\n");
    braw(b, ".global __setjmp_save\n");
    braw(b, "__setjmp_save:\n");
    /* 保存**调用点**的 rsp（try 帧基址）：进入函数后 rsp 已被 call 压入返回地址而下移 8 字节，
     * +8 才是调用点值：落地时 `mov rsp,[rsi]` 会低 8 字节，`add rsp,48` 便偏 8 字节
     * （依赖落地后精确 rsp 的机制会错位） */
    braw(b, "    mov rax, rsp\n");
    braw(b, "    add rax, 8\n");
    braw(b, "    mov [rdi], rax\n");
    braw(b, "    mov [rdi+8], rbp\n");
    braw(b, "    mov rax, [rsp]\n");
    braw(b, "    mov [rdi+16], rax\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    ret\n");
    braw(b, ".global __throw\n");
    braw(b, "__throw:\n");
    braw(b, "    mov [rip + __exc_line], r8\n");     /* 抛出点源码行号（未捕获时报告） */
    braw(b, "    mov [rip + __exc_value], rax\n");   /* 保存抛出值（跨清理帧存活） */
    bfmt(b, "    mov rsi, %s\n", frame_slot_ref(1));     /* rsi = 最内层 try 帧 */
    braw(b, "    test rsi, rsi\n");
    braw(b, "    jz .Lthrow_uncaught\n");
    braw(b, ".global __throw_clean\n");   /* 库单元的清理帧 handler 会跨对象引用它 */
    braw(b, "__throw_clean:\n");
    /* 每轮都从 try 帧重读边界：清理 handler 会破坏 rax/rsi（调用 __free/析构），
     * 若只加载一次则后续轮次比较会用到被破坏的边界值导致过度回绕 */
    bfmt(b, "    mov rsi, %s\n", frame_slot_ref(1));      /* rsi = try 帧 */
    braw(b, "    mov rax, [rsi + 32]\n");             /* rax = 清理边界 */
    bfmt(b, "    mov rbx, %s\n", frame_slot_ref(0)); /* 当前清理帧 */
    braw(b, "    cmp rbx, rax\n");
    braw(b, "    jz .Lthrow_land\n");                 /* 到达 try 边界 → 落地 */
    braw(b, "    mov rdx, [rbx]\n");                  /* rdx = 下一清理帧 */
    bfmt(b, "    mov %s, rdx\n", frame_slot_ref(0));  /* 弹出 */
    braw(b, "    mov rdi, rbx\n");                    /* 传清理帧给 handler */
    braw(b, "    jmp [rbx + 16]\n");                  /* handler：析构作用域→jmp __throw_clean */
    braw(b, ".Lthrow_land:\n");
    bfmt(b, "    mov rsi, %s\n", frame_slot_ref(1));      /* 重新取 try 帧 */
    braw(b, "    jmp [rsi + 40]\n");                  /* try 落地 handler */
    braw(b, ".Lthrow_uncaught:\n");
    if (target_windows()) {
        /* Windows：stderr 经 __win_write；行号不带（消息文案与 Tenon 侧一致） */
        rt_write_err(b, ".LRTERR_UNCAUGHT", RT_MSG_UNCAUGHT);
    } else if (!target_tenon()) {   /* Tenon：直接打一条静态消息（无 fd/stderr） */
        /* 打印 "runtime error: uncaught exception at line N" */
        braw(b, "    sub rsp, 32\n");
        braw(b, "    mov rax, [rip + __exc_line]\n");
        braw(b, "    lea rdi, [rsp + 16]\n");
        braw(b, "    mov r8, 10\n");
        braw(b, ".Lunc_digits:\n");
        braw(b, "    xor rdx, rdx\n");
        braw(b, "    div r8\n");
        braw(b, "    add edx, 48\n");
        braw(b, "    sub rdi, 1\n");
        braw(b, "    mov [rdi], dl\n");
        braw(b, "    test rax, rax\n");
        braw(b, "    jnz .Lunc_digits\n");
        braw(b, "    mov r10, rdi\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    lea rsi, [rip + .LRTERR_UNCAUGHT_AT]\n");
        bfmt(b, "    mov edx, %d\n", (int)strlen(RT_MSG_UNCAUGHT_AT));
        braw(b, "    syscall\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    mov rsi, r10\n");
        braw(b, "    lea rdx, [rsp + 16]\n");
        braw(b, "    sub rdx, rsi\n");
        braw(b, "    syscall\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    lea rsi, [rip + .LRTERR_UNCAUGHT_END]\n");
        braw(b, "    mov edx, 1\n");
        braw(b, "    syscall\n");
        /* 未捕获异常：退出码 70（EX_SOFTWARE）；目标相关的退出序列见 emit_exit_code */
    } else {
        rt_write_err(b, ".LRTERR_UNCAUGHT_AT", RT_MSG_UNCAUGHT_AT);
    }
    emit_exit_code(b, "70");
    /* 浮点异常抛出：位模式已由抛出点 `movsd [__exc_value], xmm0` 存好，此处不再存 rax */
    braw(b, ".global __throw_f\n");
    braw(b, "__throw_f:\n");
    braw(b, "    mov [rip + __exc_line], r8\n");
    bfmt(b, "    mov rsi, %s\n", frame_slot_ref(1));
    braw(b, "    test rsi, rsi\n");
    braw(b, "    jz .Lthrow_uncaught\n");
    braw(b, "    jmp __throw_clean\n");
    /* 未被任何 catch 命中 → 原值继续向外传播（异常值与 is_obj 标记保持不变） */
    braw(b, ".global __rethrow\n");
    braw(b, "__rethrow:\n");
    braw(b, "    mov rax, [rip + __exc_value]\n");
    braw(b, "    jmp __throw\n");
    /* 异常类型匹配（is-a）：rdi = 对象指针，rsi = 目标类虚表 → eax = 1/0
     * 沿「父类虚表链」逐级比对，并检查每级的 implements 接口虚表列表（虚表布局见 `.LVT_*` 发射处：
     * [0]=父类指针，[8]=implements 列表指针 —— **与槽位数无关**，故可跨编译单元消费库产出的虚表） */
    braw(b, ".global __exc_matches\n");
    braw(b, "__exc_matches:\n");
    braw(b, "    mov rax, [rdi]\n");                       /* vt = obj->vtable */
    braw(b, ".Lem_chain:\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jz .Lem_no\n");
    braw(b, "    cmp rax, rsi\n");
    braw(b, "    je .Lem_yes\n");
    braw(b, "    mov rcx, [rax + 8]\n");                   /* implements 列表起点（0 = 无） */
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lem_parent\n");
    braw(b, ".Lem_iface:\n");
    braw(b, "    mov rdx, [rcx]\n");
    braw(b, "    test rdx, rdx\n");
    braw(b, "    jz .Lem_parent\n");
    braw(b, "    cmp rdx, rsi\n");
    braw(b, "    je .Lem_yes\n");
    braw(b, "    add rcx, 8\n");
    braw(b, "    jmp .Lem_iface\n");
    braw(b, ".Lem_parent:\n");
    braw(b, "    mov rax, [rax]\n");                       /* vt = 父类虚表 */
    braw(b, "    jmp .Lem_chain\n");
    braw(b, ".Lem_yes:\n");
    braw(b, "    mov eax, 1\n");
    braw(b, "    ret\n");
    braw(b, ".Lem_no:\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    ret\n");

    /* 可释放堆分配器（free-list）；块布局：任意块首 8 字节存块大小(size)；空闲块在 [首+8] 存 next
     * __alloc(rdi=字节数) 首次适应：命中空闲块则摘除；从 __heap_cur 扩展；返回数据区指针（块首+8）
     * __free(rdi=数据区指针) 把块插回空闲链表头；此块数据区[0]由调用方放数组元素个数，故 foreach 取
     * 数组指针-8 仍是元素个数，与调用方约定一致 */
    /* 堆区下界：__free 用它区分堆指针与静态数据（字符串字面量在 .rodata，
     * 地址低于任何一次扩堆得到的块）；初值 -1 表示尚未扩堆 */
    braw(b, ".section .data\n");
    braw(b, "    .globl __heap_lo\n");
    braw(b, "__heap_lo:\n    .quad -1\n");
    braw(b, ".section .bss\n");
    braw(b, "    .globl __heap_cur\n");
    braw(b, "__heap_cur:\n    .zero 8\n");
    braw(b, "    .globl __free_head\n");
    braw(b, "__free_head:\n    .zero 8\n");
    /* 线程池：4 槽 × 64 KiB 栈 + 4 个状态块（每块 32 字节：
     * [0]=cleanup_top [8]=exc_top [16]=tid [24]=入口地址）
     * 见 docs/11 附六的设计说明 */
    braw(b, "    .globl __thread_next\n");
    braw(b, "__thread_next:\n    .zero 8\n");
    /* 槽位占用表：每槽 1 字节；1 = 已 spawn 且未 join
     * `__thread_next` 仍记录「用过的最大槽 + 1」，用于句柄上界检查
     * 真正的分配改为**扫描本表找空闲槽** ⇒ join 过的槽可复用（线程池回收） */
    braw(b, "__thread_busy:\n    .zero 4\n");
    braw(b, "__thread_spawn_lock:\n    .zero 4\n");
    /* 对齐到 16 字节：`__thread_stacks` 是 16 的倍数，
     * `and rsp,-16` 之后的栈顶与「栈块边界」错位，子线程写栈会踩到相邻数据
     * —— 表现为**与该夹具无关**的死循环（14 个 codegen 夹具在 --emit 路径卡死） */
    braw(b, "__thread_pad:\n    .zero 8\n");
    braw(b, "__thread_stacks:\n    .zero 262144\n");
    braw(b, "__thread_states:\n    .zero 1024\n");  /* 4 槽 × 256 字节；[32]=pid，[64]=对象缓存 */
    /* 协程：主上下文块 + 当前协程指针 */
    braw(b, "__co_main:\n    .zero 128\n");
    braw(b, "__co_cur:\n    .zero 8\n");
    braw(b, "    .globl __heap_lock\n");
    braw(b, "__heap_lock:\n    .zero 4\n");
    braw(b, "    .globl __heap_mt\n");
    braw(b, "__heap_mt:\n    .zero 8\n");   /* 0 = 进程还没起过线程，分配不必加锁 */

    /* 堆上限（0 = 不限）放 .data；堆本体按需 mmap，不再有静态 __heap_start 区 */
    braw(b, ".section .data\n");
    braw(b, "    .globl __heap_limit\n");
    bfmt(b, "__heap_limit:\n    .quad %ld\n", g_heap_size);
    braw(b, ".section .bss\n");
    braw(b, "__heap_used:\n    .zero 8\n");
    braw(b, "    .globl __heap_end\n");
    braw(b, "__heap_end:\n    .zero 8\n");
    braw(b, ".section .text\n");
    braw(b, "    .global __heap_lock_acquire\n");
    /* ---- 缓冲输出（sys::out / sys::flush） ----
     * 每次 print 一个 write 系统调用太贵（实测 ~2.5 us/次）：先攒进 64 KiB 缓冲，
     * 满了或显式 flush 时再写；进程退出前由 _start 兜底 flush 一次 */
    braw(b, "    .section .bss\n");
    braw(b, "    .globl __obuf\n");
    braw(b, "__obuf:\n    .zero 65536\n");
    braw(b, "__olen:\n    .zero 8\n");
    braw(b, "    .globl __out_lock\n");
    braw(b, "__out_lock:\n    .zero 4\n");
    braw(b, "    .section .text\n");
    braw(b, "__sys_flush_nolock:\n");
    if (target_windows()) {
        /* Windows：缓冲经 __win_write（GetStdHandle + WriteFile）写到 stdout */
        braw(b, "    push rbp\n");
        braw(b, "    mov rbp, rsp\n");
        braw(b, "    and rsp, -16\n");
        braw(b, "    mov rsi, [rip + __olen]\n");
        braw(b, "    test rsi, rsi\n");
        braw(b, "    jz .Lfl_done\n");
        braw(b, "    mov qword ptr [rip + __olen], 0\n");
        braw(b, "    lea rdi, [rip + __obuf]\n");
        braw(b, "    mov edx, 1\n");
        braw(b, "    call __win_write\n");
        braw(b, ".Lfl_done:\n");
        braw(b, "    mov rsp, rbp\n");
        braw(b, "    pop rbp\n");
        braw(b, "    ret\n");
    } else {
        braw(b, "    mov rdx, [rip + __olen]\n");
        braw(b, "    test rdx, rdx\n");
        braw(b, "    jz .Lfl_done\n");
        braw(b, "    mov qword ptr [rip + __olen], 0\n");
        braw(b, "    mov rdi, 1\n");
        braw(b, "    lea rsi, [rip + __obuf]\n");
        braw(b, "    mov eax, 1\n");
        braw(b, "    syscall\n");
        braw(b, ".Lfl_done:\n");
        braw(b, "    ret\n");
    }
    braw(b, "__sys_out_nolock:\n");          /* rdi = data, rsi = len（调用方持输出锁） */
    braw(b, "    mov r8, rdi\n");
    braw(b, "    mov r9, rsi\n");
    braw(b, "    cmp r9, 65536\n");
    braw(b, "    jae .Lout_big\n");
    braw(b, "    mov r10, [rip + __olen]\n");
    braw(b, "    lea r11, [r10 + r9]\n");
    braw(b, "    cmp r11, 65536\n");
    braw(b, "    ja .Lout_make_room\n");
    braw(b, ".Lout_copy:\n");
    braw(b, "    lea rdi, [rip + __obuf]\n");
    braw(b, "    add rdi, r10\n");
    braw(b, "    mov rsi, r8\n");
    braw(b, "    mov rcx, r9\n");
    braw(b, ".Lout_c8:\n");                     /* 按 8 字节搬，尾部按字节 */
    braw(b, "    cmp rcx, 8\n");
    braw(b, "    jb .Lout_c1\n");
    braw(b, "    mov rax, [rsi]\n");
    braw(b, "    mov [rdi], rax\n");
    braw(b, "    add rsi, 8\n");
    braw(b, "    add rdi, 8\n");
    braw(b, "    sub rcx, 8\n");
    braw(b, "    jmp .Lout_c8\n");
    braw(b, ".Lout_c1:\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lout_cdone\n");
    braw(b, "    mov al, [rsi]\n");
    braw(b, "    mov [rdi], al\n");
    braw(b, "    inc rsi\n");
    braw(b, "    inc rdi\n");
    braw(b, "    dec rcx\n");
    braw(b, "    jmp .Lout_c1\n");
    braw(b, ".Lout_cdone:\n");
    braw(b, "    mov [rip + __olen], r11\n");
    braw(b, "    mov rax, r9\n");
    braw(b, "    ret\n");
    braw(b, ".Lout_make_room:\n");
    braw(b, "    push r8\n    push r9\n");
    braw(b, "    call __sys_flush_nolock\n");
    braw(b, "    pop r9\n    pop r8\n");
    braw(b, "    xor r10d, r10d\n");
    braw(b, "    lea r11, [r10 + r9]\n");
    braw(b, "    jmp .Lout_copy\n");
    braw(b, ".Lout_big:\n");                    /* 超大块：flush 后直接写 */
    braw(b, "    push r8\n    push r9\n");
    braw(b, "    call __sys_flush_nolock\n");
    braw(b, "    pop r9\n    pop r8\n");
    if (target_windows()) {
        braw(b, "    mov rdi, r8\n");
        braw(b, "    mov rsi, r9\n");
        braw(b, "    mov edx, 1\n");
        braw(b, "    call __win_write\n");
    } else {
        braw(b, "    mov rdx, r9\n");
        braw(b, "    mov rsi, r8\n");
        braw(b, "    mov rdi, 1\n");
        braw(b, "    mov eax, 1\n");
        braw(b, "    syscall\n");
    }
    braw(b, "    mov rax, r9\n");
    braw(b, "    ret\n");
    /* 输出锁：保护 __obuf / __olen，多线程并发 print 不撕裂
     * TTAS 自旋；__sys_out / __sys_flush 是先加锁再调 nolock 版本，避免重入 */
    braw(b, "__out_lock_acquire:\n");
    braw(b, ".Lol_spin:\n");
    braw(b, "    cmp dword ptr [rip + __out_lock], 0\n");
    braw(b, "    jne .Lol_pause\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    mov edx, 1\n");
    braw(b, "    lock cmpxchg dword ptr [rip + __out_lock], edx\n");
    braw(b, "    je .Lol_got\n");
    braw(b, ".Lol_pause:\n");
    braw(b, "    pause\n");
    braw(b, "    jmp .Lol_spin\n");
    braw(b, ".Lol_got:\n");
    braw(b, "    ret\n");
    braw(b, "__out_lock_release:\n");
    braw(b, "    mov dword ptr [rip + __out_lock], 0\n");
    braw(b, "    ret\n");
    braw(b, "__sys_flush:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    call __out_lock_acquire\n");
    braw(b, "    call __sys_flush_nolock\n");
    braw(b, "    call __out_lock_release\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    braw(b, "__sys_out:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 32\n");
    braw(b, "    mov [rbp - 8], rdi\n");
    braw(b, "    mov [rbp - 16], rsi\n");
    braw(b, "    call __out_lock_acquire\n");
    braw(b, "    mov rdi, [rbp - 8]\n");
    braw(b, "    mov rsi, [rbp - 16]\n");
    braw(b, "    call __sys_out_nolock\n");
    braw(b, "    mov [rbp - 24], rax\n");
    braw(b, "    call __out_lock_release\n");
    braw(b, "    mov rax, [rbp - 24]\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    if (target_windows()) {
        /* Win32 控制台写：内部 SysV 约定（rdi = 数据、rsi = 长度、edx = 1 stdout / 2 stderr），
         * 边界处转 Win64 约定（rcx/rdx/r8/r9 + 32 字节 shadow space） */
        braw(b, "    .global __win_write\n");
        braw(b, "__win_write:\n");
        braw(b, "    push rbp\n");
        braw(b, "    mov rbp, rsp\n");
        braw(b, "    and rsp, -16\n");
        braw(b, "    sub rsp, 64\n");
        braw(b, "    mov [rsp + 48], rdi\n");        /* 数据基址（shadow space 之上） */
        braw(b, "    mov [rsp + 56], rsi\n");        /* 长度 */
        braw(b, "    mov qword ptr [rsp + 32], 0\n");  /* 第 5 实参 lpOverlapped = NULL */
        braw(b, "    mov ecx, -11\n");               /* STD_OUTPUT_HANDLE */
        braw(b, "    cmp edx, 2\n");
        braw(b, "    jne .Lww_stdout\n");
        braw(b, "    mov ecx, -12\n");               /* STD_ERROR_HANDLE */
        braw(b, ".Lww_stdout:\n");
        braw(b, "    call qword ptr [rip + __imp_GetStdHandle]\n");
        braw(b, "    mov rcx, rax\n");
        braw(b, "    mov rdx, [rsp + 48]\n");
        braw(b, "    mov r8, [rsp + 56]\n");
        braw(b, "    lea r9, [rsp + 40]\n");        /* lpNumberOfBytesWritten */
        braw(b, "    mov qword ptr [r9], 0\n");
        braw(b, "    call qword ptr [rip + __imp_WriteFile]\n");
        braw(b, "    mov rsp, rbp\n");
        braw(b, "    pop rbp\n");
        braw(b, "    ret\n");
        /* 参数/环境、堆块、时钟、睡眠、进程标识（P3） */
        emit_win_runtime(b);
    }
    braw(b, "__heap_lock_acquire:\n");
    /* test-and-test-and-set：未抢到锁时只读共享行，命中空闲后再 cmpxchg */
    braw(b, ".Llock_spin:\n");
    braw(b, "    cmp dword ptr [rip + __heap_lock], 0\n");
    braw(b, "    jne .Llock_pause\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    mov edx, 1\n");
    braw(b, "    lock cmpxchg dword ptr [rip + __heap_lock], edx\n");
    braw(b, "    je .Llock_got\n");
    braw(b, ".Llock_pause:\n");
    braw(b, "    pause\n");
    braw(b, "    jmp .Llock_spin\n");
    braw(b, ".Llock_got:\n");
    braw(b, "    ret\n");
    braw(b, "    .global __heap_lock_release\n");
    braw(b, "__heap_lock_release:\n");
    braw(b, "    mov dword ptr [rip + __heap_lock], 0\n");   /* x86 TSO：store-store 有序，普通存储即为 release */
    braw(b, "    ret\n");
    /* ---- 线程运行时----
     *
     * 设计要点：
     *   `clone` 返回后父子**共用同一段代码**，子线程 rsp 已换新栈而 rbp 仍是父值
     *   spawn 函数里用 `[rbp-N]` 取自己的状态读的是父栈
     *   子线程入口是**独立 trampoline**，只依赖 `clone` 保证**保留**的
     *   callee-saved 寄存器 `rbx`（内核复制整个寄存器集，rbx 在 syscall 前后不被改）
     *   父线程在 syscall 前把「自己的状态块地址」放进 rbx，子线程从 rbx 取
     *
     * 布局：state[0]=cleanup_top  state[8]=exc_top  state[16]=tid  state[24]=入口地址
     */
    braw(b, "    .global __thread_tramp\n");
    braw(b, "__thread_tramp:\n");
    braw(b, "    mov r14, rbx\n");                 /* 自己的状态块（帧链） */
    braw(b, "    and rsp, -16\n");                /* SysV：调用前 16 字节对齐 */
    braw(b, "    mov rax, [rbx + 24]\n");         /* 入口地址 */
    braw(b, "    call rax\n");
    /* 完成标志（join 用）：写 state[40] = 1 并 futex 唤醒等待者
     * `wait4` 对 CLONE_THREAD 创建的线程返回 -ECHILD（线程非进程），
     * join 会「立即返回」而子线程还在跑（输出顺序固定为 main 在前） */
    braw(b, "    mov dword ptr [rbx + 40], 1\n");
    braw(b, "    mov eax, 202\n");                /* __NR_futex */
    braw(b, "    lea rdi, [rbx + 40]\n");
    braw(b, "    mov esi, 1\n");                  /* FUTEX_WAKE */
    braw(b, "    mov edx, 2147483647\n");         /* INT_MAX：唤醒所有等待者 */
    braw(b, "    xor r10d, r10d\n");
    braw(b, "    syscall\n");
    emit_exit_code(b, "0");                     /* 线程结束：exit(0) */
    /* 不再跟 `hlt`：ICF 会把这条与 `_start` 尾部等价的 `hlt` 折叠掉，
     * 使两条码生路径的指令数不同（parity 报不一致）；exit 系统调用不返回，
     * 后面落空也无害 */
    braw(b, "    .global __thread_spawn\n");
    braw(b, "__thread_spawn:\n");
    braw(b, "    push rbp\n    mov rbp, rsp\n");
    braw(b, "    sub rsp, 32\n");
    braw(b, "    mov [rbp-8], rdi\n");             /* 入口地址 */
    /* 槽位分配加锁：两个线程并发 spawnThread 不能同时选中同一槽 */
    braw(b, ".Lts_lock:\n");
    braw(b, "    cmp dword ptr [rip + __thread_spawn_lock], 0\n");
    braw(b, "    jne .Lts_lock_pause\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    mov edx, 1\n");
    braw(b, "    lock cmpxchg dword ptr [rip + __thread_spawn_lock], edx\n");
    braw(b, "    je .Lts_locked\n");
    braw(b, ".Lts_lock_pause:\n");
    braw(b, "    pause\n");
    braw(b, "    jmp .Lts_lock\n");
    braw(b, ".Lts_locked:\n");
    /* 扫描 `__thread_busy` 找**空闲槽**（join 过的槽可复用）
     * 之前用 `__thread_next` 单调自增，线程池只能创建 4 个就永久耗尽 */
    braw(b, "    xor ecx, ecx\n");                 /* slot = 0 */
    braw(b, ".Lts_scan:\n");
    braw(b, "    cmp rcx, 4\n");
    braw(b, "    jae .Lts_full\n");
    braw(b, "    lea rax, [rip + __thread_busy]\n");
    braw(b, "    movzx edx, byte ptr [rax + rcx]\n");
    braw(b, "    test edx, edx\n");
    braw(b, "    jz .Lts_found\n");                /* busy == 0 ⇒ 空闲 */
    braw(b, "    add rcx, 1\n");
    braw(b, "    jmp .Lts_scan\n");
    braw(b, ".Lts_found:\n");
    braw(b, "    lea rax, [rip + __thread_busy]\n");
    braw(b, "    mov byte ptr [rax + rcx], 1\n");  /* 标记占用 */
    /* 维护 `__thread_next` 作为「用过的最大槽 + 1」（句柄上界检查用） */
    braw(b, "    mov rax, rcx\n");
    braw(b, "    add rax, 1\n");
    braw(b, "    mov rdx, [rip + __thread_next]\n");
    braw(b, "    cmp rax, rdx\n");
    braw(b, "    jbe .Lts_next_ok\n");
    braw(b, "    mov [rip + __thread_next], rax\n");
    braw(b, ".Lts_next_ok:\n");
    braw(b, "    mov rax, rcx\n");                 /* rax = slot（后续代码按此用） */
    braw(b, "    mov [rbp-16], rax\n");            /* slot */
    /* 状态块 = __thread_states + slot*256 */
    braw(b, "    mov rcx, rax\n");
    braw(b, "    shl rcx, 8\n");                  /* slot*256 */
    braw(b, "    lea rdx, [rip + __thread_states]\n");
    braw(b, "    add rdx, rcx\n");
    braw(b, "    mov [rbp-24], rdx\n");            /* state */
    braw(b, "    mov qword ptr [rdx], 0\n");
    braw(b, "    mov qword ptr [rdx + 8], 0\n");
    braw(b, "    mov rcx, [rbp-16]\n");
    braw(b, "    add rcx, 1\n");
    braw(b, "    mov [rdx + 16], rcx\n");          /* tid = slot + 1 */
    braw(b, "    mov rcx, [rbp-8]\n");
    braw(b, "    mov [rdx + 24], rcx\n");          /* 入口地址 */
    braw(b, "    mov qword ptr [rdx + 32], 0\n");  /* pid */
    braw(b, "    mov dword ptr [rdx + 40], 0\n");  /* 完成标志 */
    /* 栈顶 = __thread_stacks + (slot+1)*65536 */
    braw(b, "    mov rcx, [rbp-16]\n");
    braw(b, "    add rcx, 1\n");
    braw(b, "    shl rcx, 16\n");
    braw(b, "    lea rdx, [rip + __thread_stacks]\n");
    braw(b, "    add rdx, rcx\n");
    braw(b, "    mov [rbp-32], rdx\n");            /* stack top */
    /* clone 前释放槽位锁：子线程从同一段代码分出，不执行父路径的释放 */
    braw(b, "    mov dword ptr [rip + __thread_spawn_lock], 0\n");
    /* clone(flags=69376, stack_top, 0, 0, 0)
     * 69376 = 0x10F00 = CLONE_VM|CLONE_FS|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD
     * **十进制**：内置汇编器的立即数只按 base 10 解析（0x 前缀已支持） */
    braw(b, "    mov rbx, [rbp-24]\n");            /* 子线程从 rbx 取状态块 */
    braw(b, "    mov rdi, 69376\n");
    braw(b, "    mov rsi, [rbp-32]\n");
    braw(b, "    xor edx, edx\n");
    braw(b, "    xor r10d, r10d\n");
    braw(b, "    xor r8d, r8d\n");
    braw(b, "    mov qword ptr [rip + __heap_mt], 1\n");   /* 之后所有分配都加锁 */
    braw(b, "    mov eax, 56\n");                  /* __NR_clone */
    braw(b, "    syscall\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    js .Lts_fail\n");
    braw(b, "    jnz .Lts_parent\n");
    /* 子线程：rax = 0；用 rbx 里的状态块跳到 trampoline（不回 rbp 路径） */
    braw(b, "    lea rax, [rip + __thread_tramp]\n");
    braw(b, "    jmp rax\n");
    braw(b, ".Lts_parent:\n");
    /* rax = 子线程的内核 pid ⇒ 存进状态块 [32]，供 `sys::joinThread(tid)` 用 wait4 等待 */
    braw(b, "    mov rdx, [rbp-24]\n");
    braw(b, "    mov [rdx + 32], rax\n");
    braw(b, "    mov rax, [rbp-16]\n");
    braw(b, "    add rax, 1\n");                   /* tid */
    braw(b, "    leave\n    ret\n");
    braw(b, ".Lts_full:\n");
    braw(b, "    mov dword ptr [rip + __thread_spawn_lock], 0\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n    ret\n");
    braw(b, ".Lts_fail:\n");
    /* clone 失败：归还已占用的槽位 */
    braw(b, "    mov rcx, [rbp-16]\n");
    braw(b, "    lea rax, [rip + __thread_busy]\n");
    braw(b, "    mov byte ptr [rax + rcx], 0\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n    ret\n");
    /* `__thread_join(rdi = tid)`：等该线程结束
     * tid 从 1 开始 ⇒ slot = tid - 1；pid 存在状态块 [32]
     * 用 wait4(pid, &status, 0, NULL)（sysno 61），返回后把该槽的 pid 清零并回收槽位 */
    braw(b, "    .global __thread_join\n");
    braw(b, "__thread_join:\n");
    braw(b, "    push rbp\n    mov rbp, rsp\n");
    braw(b, "    sub rsp, 32\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Ltj_ret\n");                  /* tid 0（失败句柄）直接返回 */
    braw(b, "    mov [rbp-8], rdi\n");             /* tid */
    /* 上界检查：tid 在 [1, __thread_next] 之内；无效句柄直接返回 ——
     * 不检查时去等一个**从未 spawn 的槽**，其完成标志永远是 0 ⇒ futex 永久阻塞
     * （`test-gc` 整套卡死） */
    braw(b, "    mov rax, [rip + __thread_next]\n");
    braw(b, "    cmp rdi, rax\n");
    braw(b, "    ja .Ltj_ret\n");                  /* tid > 已分配数 → 无效 */
    braw(b, "    sub rdi, 1\n");                   /* slot */
    braw(b, "    mov rcx, rdi\n");
    braw(b, "    shl rcx, 8\n");                  /* slot*256 */
    braw(b, "    lea rdx, [rip + __thread_states]\n");
    braw(b, "    add rdx, rcx\n");
    braw(b, "    mov [rbp-16], rdx\n");            /* state */
    /* futex 等待：state[40] 从 0 等到 1
     * FUTEX_WAIT(addr, expected=0) 在 *addr == 0 时睡眠，被唤醒或值变化后返回
     * 子线程结束时写 1 并 FUTEX_WAKE */
    /* **槽位空闲 ⇒ 立即返回**：join 一次后槽位被回收
     * （busy=0、完成标志清 0），此时再 join 同一 tid 会去等一个永远为 0 的标志
     * ⇒ futex 永久阻塞（`thread_spawn` 夹具卡死） */
    braw(b, "    mov rcx, [rbp-8]\n");            /* tid */
    braw(b, "    sub rcx, 1\n");
    braw(b, "    lea rax, [rip + __thread_busy]\n");
    braw(b, "    movzx r8d, byte ptr [rax + rcx]\n");
    braw(b, "    test r8d, r8d\n");
    braw(b, "    jz .Ltj_ret\n");                  /* 已回收 → 无需等待 */
    braw(b, ".Ltj_wait:\n");
    braw(b, "    mov eax, dword ptr [rdx + 40]\n");
    braw(b, "    test eax, eax\n");
    braw(b, "    jnz .Ltj_reap\n");                /* 已完成 */
    braw(b, "    mov [rbp-24], rdx\n");            /* 保存 state（syscall 破坏 rdx/rdi/rsi） */
    braw(b, "    lea rdi, [rdx + 40]\n");
    braw(b, "    xor esi, esi\n");                 /* FUTEX_WAIT */
    braw(b, "    xor edx, edx\n");                 /* expected = 0 */
    braw(b, "    xor r10d, r10d\n");
    braw(b, "    mov eax, 202\n");                 /* __NR_futex */
    braw(b, "    syscall\n");
    braw(b, "    mov rdx, [rbp-24]\n");            /* 恢复 state，重查标志 */
    braw(b, "    jmp .Ltj_wait\n");
    braw(b, ".Ltj_reap:\n");
    /* 归还该线程的小对象缓存（缓存为空时跳过加锁） */
    braw(b, "    mov rdi, [rbp-16]\n");
    braw(b, "    cmp qword ptr [rdi + 200], 0\n");
    braw(b, "    je .Ltj_noflush\n");
    braw(b, "    call __thread_cache_flush\n");
    braw(b, ".Ltj_noflush:\n");
    /* 回收槽位：清 pid、清完成标志、清占用表 ⇒ 该槽可被下次 spawn 复用
     * **先清 busy 再返回**；线程池仍会单调耗尽 */
    braw(b, "    mov rdx, [rbp-16]\n");
    braw(b, "    mov qword ptr [rdx + 32], 0\n");
    braw(b, "    mov dword ptr [rdx + 40], 0\n");
    braw(b, "    mov rax, [rbp-8]\n");             /* tid */
    braw(b, "    sub rax, 1\n");                   /* slot */
    braw(b, "    lea rcx, [rip + __thread_busy]\n");
    braw(b, "    mov byte ptr [rcx + rax], 0\n");
    braw(b, ".Ltj_ret:\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n    ret\n");
    braw(b, "    .global __thread_yield\n");
    braw(b, "__thread_yield:\n");
    braw(b, "    mov eax, 24\n");                  /* __NR_sched_yield */
    braw(b, "    syscall\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    ret\n");
    /* ---- 动态线程运行时----
     * 每次 spawn 用 mmap 分配 [state 4K][guard 4K][stack: OS RLIMIT_STACK]：
     *   state[0]=cleanup_top state[8]=exc_top state[24]=entry state[32]=arg
     *   state[40]=child_tid（dword，初值 1；内核在线程退出时清 0 并 futex 唤醒）
     *   state[48]=mmap 总长
     * guard 页 mprotect(PROT_NONE) 挡在栈低地址端；分配/释放直连 OS，不进堆分配器，
     * 因此不参与 --check-leaks；旧 4 槽静态池（__thread_spawn/__thread_join）完全不动 */
    braw(b, "    .global __thread_spawn_arg\n");
    braw(b, "__thread_spawn_arg:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 96\n");
    braw(b, "    mov [rbp - 8], rdi\n");
    braw(b, "    mov [rbp - 16], rsi\n");
    /* rdx = 自定义栈大小（0 = 用 RLIMIT_STACK 默认）；最小 16 KiB，页对齐 */
    braw(b, "    mov [rbp - 72], rdx\n");
    braw(b, "    test rdx, rdx\n");
    braw(b, "    jz .Ltsa_getrlimit\n");
    braw(b, "    mov rax, rdx\n");
    braw(b, "    cmp rax, 16384\n");
    braw(b, "    jae .Ltsa_sized\n");
    braw(b, "    mov rax, 16384\n");
    braw(b, "    jmp .Ltsa_sized\n");
    braw(b, ".Ltsa_getrlimit:\n");
    braw(b, "    mov qword ptr [rbp - 64], 0\n");
    braw(b, "    mov qword ptr [rbp - 56], 0\n");
    braw(b, "    mov eax, 97\n");
    braw(b, "    mov edi, 3\n");
    braw(b, "    lea rsi, [rbp - 64]\n");
    braw(b, "    syscall\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    js .Ltsa_default\n");
    braw(b, "    mov rax, [rbp - 64]\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jz .Ltsa_default\n");
    braw(b, "    add rax, 1\n");
    braw(b, "    jz .Ltsa_default\n");
    braw(b, "    sub rax, 1\n");
    braw(b, "    jmp .Ltsa_sized\n");
    braw(b, ".Ltsa_default:\n");
    braw(b, "    mov rax, 8388608\n");
    braw(b, ".Ltsa_sized:\n");
    braw(b, "    add rax, 8191\n");
    braw(b, "    and rax, -4096\n");
    braw(b, "    add rax, 8192\n");
    braw(b, "    mov [rbp - 24], rax\n");
    braw(b, "    xor edi, edi\n");
    braw(b, "    mov rsi, [rbp - 24]\n");
    braw(b, "    mov edx, 3\n");
    braw(b, "    mov r10d, 34\n");
    braw(b, "    xor r8d, r8d\n");
    braw(b, "    xor r9d, r9d\n");
    braw(b, "    mov eax, 9\n");
    braw(b, "    syscall\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    js .Ltsa_fail\n");
    braw(b, "    mov [rbp - 32], rax\n");
    braw(b, "    mov qword ptr [rax], 0\n");
    braw(b, "    mov qword ptr [rax + 8], 0\n");
    braw(b, "    mov rcx, [rbp - 8]\n");
    braw(b, "    mov [rax + 24], rcx\n");
    braw(b, "    mov rcx, [rbp - 16]\n");
    braw(b, "    mov [rax + 32], rcx\n");
    braw(b, "    mov dword ptr [rax + 40], 1\n");
    braw(b, "    mov rcx, [rbp - 24]\n");
    braw(b, "    mov [rax + 48], rcx\n");
    braw(b, "    mov rdi, rax\n");
    braw(b, "    add rdi, 4096\n");
    braw(b, "    mov esi, 4096\n");
    braw(b, "    xor edx, edx\n");
    braw(b, "    mov eax, 10\n");
    braw(b, "    syscall\n");
    braw(b, "    mov rbx, [rbp - 32]\n");
    braw(b, "    mov rsi, [rbp - 24]\n");
    braw(b, "    add rsi, rbx\n");
    braw(b, "    mov rdi, 2166528\n");
    braw(b, "    mov r10, rbx\n");
    braw(b, "    add r10, 40\n");
    braw(b, "    xor edx, edx\n");
    braw(b, "    xor r8d, r8d\n");
    /* 起过线程之后分配必须走加锁路径（与静态池的 __thread_spawn 一致） */
    braw(b, "    mov qword ptr [rip + __heap_mt], 1\n");
    braw(b, "    mov eax, 56\n");
    braw(b, "    syscall\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    js .Ltsa_unmap\n");
    braw(b, "    jnz .Ltsa_parent\n");
    braw(b, "    lea rax, [rip + __thread_tramp_arg]\n");
    braw(b, "    jmp rax\n");
    braw(b, ".Ltsa_parent:\n");
    braw(b, "    mov rax, [rbp - 32]\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    braw(b, ".Ltsa_unmap:\n");
    braw(b, "    mov rdi, [rbp - 32]\n");
    braw(b, "    mov rsi, [rbp - 24]\n");
    braw(b, "    mov eax, 11\n");
    braw(b, "    syscall\n");
    braw(b, ".Ltsa_fail:\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    braw(b, "    .global __thread_tramp_arg\n");
    braw(b, "__thread_tramp_arg:\n");
    braw(b, "    mov r14, rbx\n");
    braw(b, "    and rsp, -16\n");
    braw(b, "    mov rdi, [rbx + 32]\n");
    braw(b, "    mov rax, [rbx + 24]\n");
    braw(b, "    call rax\n");
    emit_exit_code(b, "0");                /* 线程结束：sys_exit；内核清 child_tid 并唤醒 join */

    /* ---------- 栈式协程（green thread）运行时 ----------
     *
     * 上下文块（mmap 出来的整块内存的开头，128 字节）：
     *   0 rsp  8 rbp  16 rbx  24 r12  32 r13  40 r14  48 r15  56 清理帧链
     *   64 entry  72 arg  80 status(1=结束)  88 mmap base  96 mmap size
     * 上下文块之后是协程自己的栈，初始 rsp 指向「返回地址 = __co_entry_tramp」，
     * 切进去时 __co_switch 的 ret 就落到 tramp 上
     *
     * 约定：只有**主上下文**能 resume；协程里的 yield 一律切回主上下文（不支持嵌套 resume） */
    braw(b, "    .global __co_switch\n");
    braw(b, "__co_switch:\n");                     /* rdi = from, rsi = to */
    braw(b, "    mov [rdi + 0], rsp\n");
    braw(b, "    mov [rdi + 8], rbp\n");
    braw(b, "    mov [rdi + 16], rbx\n");
    braw(b, "    mov [rdi + 24], r12\n");
    braw(b, "    mov [rdi + 32], r13\n");
    braw(b, "    mov [rdi + 40], r14\n");
    braw(b, "    mov [rdi + 48], r15\n");
    braw(b, "    mov rax, [r14]\n");                /* 当前清理帧链头 */
    braw(b, "    mov [rdi + 56], rax\n");
    braw(b, "    mov rsp, [rsi + 0]\n");
    braw(b, "    mov rbp, [rsi + 8]\n");
    braw(b, "    mov rbx, [rsi + 16]\n");
    braw(b, "    mov r12, [rsi + 24]\n");
    braw(b, "    mov r13, [rsi + 32]\n");
    braw(b, "    mov r14, [rsi + 40]\n");
    braw(b, "    mov r15, [rsi + 48]\n");
    braw(b, "    mov rax, [rsi + 56]\n");
    braw(b, "    mov [r14], rax\n");                /* 恢复目标上下文的帧链头 */
    braw(b, "    ret\n");

    braw(b, "    .global __co_entry_tramp\n");
    braw(b, "__co_entry_tramp:\n");                 /* rbx = 上下文块 */
    braw(b, "    mov rdi, [rbx + 72]\n");           /* arg */
    braw(b, "    mov rax, [rbx + 64]\n");           /* entry */
    braw(b, "    call rax\n");
    braw(b, "    mov qword ptr [rbx + 80], 1\n");   /* 标记结束 */
    braw(b, "    mov rdi, rbx\n");
    braw(b, "    lea rsi, [rip + __co_main]\n");
    braw(b, "    call __co_switch\n");              /* 回主上下文（不再回来） */
    braw(b, ".Lco_halt:\n");
    braw(b, "    jmp .Lco_halt\n");

    braw(b, "    .global __co_create\n");
    braw(b, "__co_create:\n");                      /* rdi=entry, rsi=arg, rdx=stackSize */
    braw(b, "    push rbp\n    mov rbp, rsp\n    sub rsp, 64\n");
    braw(b, "    mov [rbp - 8], rdi\n");
    braw(b, "    mov [rbp - 16], rsi\n");
    braw(b, "    mov rax, rdx\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jnz .Lcc_sz1\n");
    braw(b, "    mov rax, 65536\n");
    braw(b, ".Lcc_sz1:\n");
    braw(b, "    cmp rax, 16384\n");
    braw(b, "    jae .Lcc_sz2\n");
    braw(b, "    mov rax, 16384\n");
    braw(b, ".Lcc_sz2:\n");
    braw(b, "    add rax, 4095\n");
    braw(b, "    and rax, -4096\n");
    braw(b, "    add rax, 128\n");
    braw(b, "    add rax, 4095\n");
    braw(b, "    and rax, -4096\n");
    braw(b, "    add rax, 4096\n");                   /* + guard page（栈溢出立刻段错误） */
    braw(b, "    mov [rbp - 24], rax\n");             /* 总大小（含 guard 与头，页对齐） */
    braw(b, "    xor edi, edi\n");                   /* mmap(NULL, size, RW, PRIVATE|ANON, -1, 0) */
    braw(b, "    mov rsi, rax\n");
    braw(b, "    mov edx, 3\n");
    braw(b, "    mov r10d, 34\n");
    braw(b, "    mov r8, -1\n");
    braw(b, "    xor r9d, r9d\n");
    braw(b, "    mov eax, 9\n    syscall\n");
    braw(b, "    cmp rax, 0\n");
    braw(b, "    jl .Lcc_fail\n");
    braw(b, "    mov [rbp - 32], rax\n");             /* mmap base = guard page 起点 */
    /* 头在 guard 之后：ctx = base + 4096 */
    braw(b, "    add rax, 4096\n");
    braw(b, "    mov [rbp - 40], rax\n");             /* ctx */
    /* mprotect(base, 4096, PROT_NONE) */
    braw(b, "    mov rdi, [rbp - 32]\n");
    braw(b, "    mov esi, 4096\n");
    braw(b, "    xor edx, edx\n");
    braw(b, "    mov eax, 10\n    syscall\n");
    braw(b, "    mov rax, [rbp - 40]\n");
    /* 头清零（128 字节 = 16 个 qword） */
    braw(b, "    xor ecx, ecx\n");
    braw(b, ".Lcc_zero:\n");
    braw(b, "    cmp rcx, 16\n");
    braw(b, "    jae .Lcc_zeroed\n");
    braw(b, "    mov qword ptr [rax + rcx*8], 0\n");
    braw(b, "    inc rcx\n");
    braw(b, "    jmp .Lcc_zero\n");
    braw(b, ".Lcc_zeroed:\n");
    braw(b, "    mov rax, [rbp - 40]\n");           /* 上下文块（guard 之后） */
    braw(b, "    mov rcx, [rbp - 8]\n");
    braw(b, "    mov [rax + 64], rcx\n");           /* entry */
    braw(b, "    mov rcx, [rbp - 16]\n");
    braw(b, "    mov [rax + 72], rcx\n");           /* arg */
    braw(b, "    mov rcx, [rbp - 24]\n");
    braw(b, "    mov [rax + 96], rcx\n");           /* 总大小 */
    braw(b, "    mov rcx, [rbp - 32]\n");
    braw(b, "    mov [rax + 88], rcx\n");           /* mmap base */
    braw(b, "    mov rcx, [rbp - 24]\n");           /* 栈顶 = mmap base + 总大小 */
    braw(b, "    mov rdx, [rbp - 32]\n");
    braw(b, "    add rcx, rdx\n");
    braw(b, "    sub rcx, 16\n");
    braw(b, "    and rcx, -16\n");
    braw(b, "    mov [rax + 0], rcx\n");            /* 初始 rsp */
    braw(b, "    lea rdx, [rip + __co_entry_tramp]\n");
    braw(b, "    mov [rcx], rdx\n");                /* ret 落到 tramp */
    braw(b, "    mov [rax + 16], rax\n");           /* 初始 rbx = 上下文块 */
    braw(b, "    mov [rax + 40], r14\n");           /* 沿用本线程的状态块 */
    braw(b, "    mov qword ptr [rax + 56], 0\n");   /* 协程自己的帧链从空开始 */
    braw(b, "    mov qword ptr [rax + 80], 0\n");
    braw(b, "    leave\n    ret\n");
    braw(b, ".Lcc_fail:\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n    ret\n");

    braw(b, "    .global __co_resume\n");
    braw(b, "__co_resume:\n");                      /* rdi = ctx → 0 被让出 / 1 结束 */
    braw(b, "    push rbp\n    mov rbp, rsp\n    sub rsp, 16\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Lcr_done\n");
    braw(b, "    mov [rbp - 8], rdi\n");
    braw(b, "    cmp qword ptr [rdi + 80], 0\n");
    braw(b, "    jne .Lcr_fin\n");
    braw(b, "    mov rax, [rip + __co_cur]\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jnz .Lcr_fin\n");                  /* 嵌套 resume 不允许 */
    braw(b, "    mov [rip + __co_cur], rdi\n");
    braw(b, "    lea rdi, [rip + __co_main]\n");
    braw(b, "    mov rsi, [rbp - 8]\n");
    braw(b, "    call __co_switch\n");
    braw(b, "    mov qword ptr [rip + __co_cur], 0\n");   /* 回来了：处于主上下文 */
    braw(b, "    mov rdi, [rbp - 8]\n");
    braw(b, "    cmp qword ptr [rdi + 80], 0\n");
    braw(b, "    jne .Lcr_fin\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n    ret\n");
    braw(b, ".Lcr_fin:\n");
    braw(b, "    mov eax, 1\n");
    braw(b, "    leave\n    ret\n");
    braw(b, ".Lcr_done:\n");
    braw(b, "    mov eax, 1\n");
    braw(b, "    leave\n    ret\n");

    braw(b, "    .global __co_yield\n");
    braw(b, "__co_yield:\n");
    braw(b, "    push rbp\n    mov rbp, rsp\n");
    braw(b, "    mov rdi, [rip + __co_cur]\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Lcy_main\n");                   /* 不在协程里：无操作 */
    braw(b, "    mov qword ptr [rip + __co_cur], 0\n");
    braw(b, "    lea rsi, [rip + __co_main]\n");
    braw(b, "    call __co_switch\n");              /* 被 resume 回来：__co_cur 已由 resume 设好 */
    braw(b, ".Lcy_main:\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n    ret\n");

    braw(b, "    .global __co_free\n");
    braw(b, "__co_free:\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Lcf_ret\n");
    braw(b, "    mov rsi, [rdi + 96]\n");
    braw(b, "    mov rdi, [rdi + 88]\n");
    braw(b, "    mov eax, 11\n");                   /* munmap */
    braw(b, "    syscall\n");
    braw(b, ".Lcf_ret:\n");
    braw(b, "    ret\n");

    braw(b, "    .global __thread_join_arg\n");
    braw(b, "__thread_join_arg:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 16\n");
    braw(b, "    mov [rbp - 8], rdi\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Ltja_bad\n");
    braw(b, ".Ltja_wait:\n");
    braw(b, "    mov rdx, [rbp - 8]\n");
    braw(b, "    mov eax, dword ptr [rdx + 40]\n");
    braw(b, "    test eax, eax\n");
    braw(b, "    jz .Ltja_done\n");
    braw(b, "    mov rdi, rdx\n");
    braw(b, "    add rdi, 40\n");
    braw(b, "    xor esi, esi\n");
    braw(b, "    mov edx, 1\n");
    braw(b, "    xor r10d, r10d\n");
    braw(b, "    xor r8d, r8d\n");
    braw(b, "    mov eax, 202\n");
    braw(b, "    syscall\n");
    braw(b, "    jmp .Ltja_wait\n");
    braw(b, ".Ltja_done:\n");
    braw(b, "    mov rdi, [rbp - 8]\n");
    braw(b, "    cmp qword ptr [rdi + 200], 0\n");
    braw(b, "    je .Ltja_noflush\n");
    braw(b, "    call __thread_cache_flush\n");
    braw(b, ".Ltja_noflush:\n");
    braw(b, "    mov rdi, [rbp - 8]\n");
    braw(b, "    mov rsi, [rdi + 48]\n");
    braw(b, "    mov eax, 11\n");
    braw(b, "    syscall\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    braw(b, ".Ltja_bad:\n");
    braw(b, "    mov eax, 1\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    /* __thread_cache_flush(rdi = 线程状态块)：把该线程缓存的小块挂回全局尺寸链
     * 只在线程退出/槽位回收时调用；调用方保证该线程不再访问自己的缓存 */
    braw(b, "    .global __thread_cache_flush\n");
    braw(b, "__thread_cache_flush:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 16\n");
    braw(b, "    mov [rbp - 8], rdi\n");
    braw(b, "    call __heap_lock_acquire\n");
    braw(b, "    mov rdi, [rbp - 8]\n");
    braw(b, "    lea rsi, [rdi + 64]\n");
    braw(b, "    xor ecx, ecx\n");
    braw(b, ".Ltcf_loop:\n");
    braw(b, "    add rcx, 1\n");
    braw(b, "    cmp rcx, 17\n");
    braw(b, "    jae .Ltcf_done\n");
    braw(b, "    mov rax, [rsi + rcx*8]\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jz .Ltcf_loop\n");
    braw(b, "    mov qword ptr [rsi + rcx*8], 0\n");
    braw(b, "    mov rdx, rax\n");
    braw(b, "    xor r10d, r10d\n");
    braw(b, ".Ltcf_tail:\n");
    braw(b, "    mov r8, [rdx + 8]\n");
    braw(b, "    test r8, r8\n");
    braw(b, "    jz .Ltcf_link\n");
    braw(b, "    mov rdx, r8\n");
    braw(b, "    add r10d, 1\n");
    braw(b, "    cmp r10d, 64\n");
    braw(b, "    jae .Ltcf_loop\n");            /* 链超过缓存上限（环）：放弃该档 */
    braw(b, "    jmp .Ltcf_tail\n");
    braw(b, ".Ltcf_link:\n");
    braw(b, "    lea r9, [rip + __size_head]\n");
    braw(b, "    mov r8, [r9 + rcx*8]\n");
    braw(b, "    mov [rdx + 8], r8\n");
    braw(b, "    mov [r9 + rcx*8], rax\n");
    braw(b, "    jmp .Ltcf_loop\n");
    braw(b, ".Ltcf_done:\n");
    braw(b, "    mov qword ptr [rdi + 200], 0\n");
    braw(b, "    call __heap_lock_release\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    braw(b, "    .global __alloc\n");
    braw(b, "__alloc:\n");
    /* 小对象（≤256）先走每线程 LIFO 缓存；未命中再走全局分配路径 */
    braw(b, "    mov rax, rdi\n");
    braw(b, "    add rax, 15\n");
    braw(b, "    add rax, 8\n");
    braw(b, "    and rax, -16\n");
    braw(b, "    cmp rax, 256\n");
    braw(b, "    ja .Lalloc_global\n");
    braw(b, "    mov rcx, rax\n");
    braw(b, "    shr rcx, 4\n");
    /* 外部入口不经过 _start 时 r14 为 0：回退到主线程状态块 */
    braw(b, "    mov r8, r14\n");
    braw(b, "    test r8, r8\n");
    braw(b, "    jnz .Lalloc_state\n");
    braw(b, "    lea r8, [rip + __tstate_main]\n");
    braw(b, ".Lalloc_state:\n");
    braw(b, "    lea rdx, [r8 + 64]\n");
    braw(b, "    mov rax, [rdx + rcx*8]\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jz .Lalloc_global\n");
    braw(b, "    mov rsi, [rax + 8]\n");
    braw(b, "    mov [rdx + rcx*8], rsi\n");
    braw(b, "    dec qword ptr [r8 + 200]\n");
    if (g_check_leaks) braw(b, "    lock inc qword ptr [rip + __live_blocks]\n");
    braw(b, "    add rax, 8\n");
    braw(b, "    ret\n");
    braw(b, ".Lalloc_global:\n");
    braw(b, "    cmp qword ptr [rip + __heap_mt], 0\n");
    braw(b, "    jne .Lalloc_locked\n");
    braw(b, "    jmp __alloc_nolock\n");
    braw(b, ".Lalloc_locked:\n");
    braw(b, "    push rdi\n");
    braw(b, "    call __heap_lock_acquire\n");
    braw(b, "    pop rdi\n");
    braw(b, "    call __alloc_nolock\n");
    braw(b, "    push rax\n");
    braw(b, "    call __heap_lock_release\n");
    braw(b, "    pop rax\n");
    braw(b, "    ret\n");
    /* __heap_grow(rdi = need)：按需扩堆（至少 4 MiB 或 need+8 KiB，页对齐）
     * host：mmap；--target tenon：SYS_SBRK(36)（返回旧 break，新页已清零可写）
     * --target windows：VirtualAlloc（MEM_COMMIT|MEM_RESERVE、PAGE_READWRITE）
     * 三条路径都返回页对齐、已清零的块，失败返回 0（或 -1 经 js 判定）
     * __heap_limit == 0 不限；非 0 是硬上限（--heap-size，Windows 下由分配器记账）；返回 1/0 */
    braw(b, "    .global __heap_grow\n");
    braw(b, "__heap_grow:\n");
    braw(b, "    push rbp\n");
    braw(b, "    mov rbp, rsp\n");
    braw(b, "    sub rsp, 32\n");
    braw(b, "    mov [rbp - 8], rdi\n");              /* need */
    braw(b, "    mov rax, 4194304\n");                /* 4 MiB 起步 */
    braw(b, "    mov rcx, rdi\n");
    braw(b, "    add rcx, 8192\n");
    braw(b, "    cmp rcx, rax\n");
    braw(b, "    jbe .Lhg_size\n");
    braw(b, "    mov rax, rcx\n");
    braw(b, ".Lhg_size:\n");
    braw(b, "    add rax, 4095\n");
    braw(b, "    and rax, -4096\n");
    braw(b, "    mov [rbp - 16], rax\n");              /* chunk */
    braw(b, "    mov rdx, [rip + __heap_limit]\n");
    braw(b, "    test rdx, rdx\n");
    braw(b, "    jz .Lhg_map\n");
    braw(b, "    mov rcx, [rip + __heap_used]\n");
    braw(b, "    mov rsi, rdx\n");
    braw(b, "    sub rsi, rcx\n");                    /* remaining */
    braw(b, "    cmp rsi, rdi\n");
    braw(b, "    jb .Lhg_fail\n");
    braw(b, "    cmp rax, rsi\n");
    braw(b, "    jbe .Lhg_map\n");
    braw(b, "    mov rax, rsi\n");
    braw(b, "    and rax, -4096\n");
    braw(b, "    cmp rax, rdi\n");
    braw(b, "    jb .Lhg_fail\n");
    braw(b, ".Lhg_map:\n");
    braw(b, "    mov [rbp - 16], rax\n");
    if (target_windows()) {
        /* Windows：__win_virtual_alloc(chunk) → 块基址或 0（Win32 的失败值是 0 而非 -errno） */
        braw(b, "    mov rdi, rax\n");
        braw(b, "    call __win_virtual_alloc\n");
        braw(b, "    test rax, rax\n");
        braw(b, "    jz .Lhg_fail\n");
    } else {
        if (target_tenon()) {
            /* Tenon：SYS_SBRK(36)，rdi=页对齐增量，其余寄存器 0
             * 返回旧 break（新区起点，页对齐、已清零、可写）；OOM 返回 (u64)-1
             * （有符号判定即 js，与 mmap 的错误返回共用同一条失败路径） */
            braw(b, "    mov rdi, rax\n");
            braw(b, "    xor esi, esi\n");
            braw(b, "    xor edx, edx\n");
            braw(b, "    xor r10d, r10d\n");
            braw(b, "    xor r8d, r8d\n");
            braw(b, "    xor r9d, r9d\n");
            braw(b, "    mov eax, 36\n");              /* __NR_sbrk（Tenon） */
        } else {
            braw(b, "    xor edi, edi\n");
            braw(b, "    mov rsi, rax\n");
            braw(b, "    mov edx, 3\n");               /* PROT_READ|PROT_WRITE */
            braw(b, "    mov r10d, 34\n");             /* MAP_PRIVATE|MAP_ANONYMOUS */
            braw(b, "    xor r8d, r8d\n");
            braw(b, "    xor r9d, r9d\n");
            braw(b, "    mov eax, 9\n");               /* __NR_mmap */
        }
        braw(b, "    syscall\n");
        braw(b, "    test rax, rax\n");
        braw(b, "    js .Lhg_fail\n");
    }
    braw(b, "    mov rdx, [rbp - 16]\n");
    braw(b, "    mov rcx, [rip + __heap_used]\n");
    braw(b, "    add rcx, rdx\n");
    braw(b, "    mov [rip + __heap_used], rcx\n");
    braw(b, "    mov [rip + __heap_cur], rax\n");
    braw(b, "    lea rcx, [rax + rdx]\n");
    braw(b, "    mov [rip + __heap_end], rcx\n");
    /* 记录最小块基址：mmap 不保证地址递增 */
    braw(b, "    mov rcx, [rip + __heap_lo]\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lhg_setlo\n");
    braw(b, "    cmp rax, rcx\n");
    braw(b, "    jae .Lhg_lo_done\n");
    braw(b, ".Lhg_setlo:\n");
    braw(b, "    mov [rip + __heap_lo], rax\n");
    braw(b, ".Lhg_lo_done:\n");
    braw(b, "    mov eax, 1\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    braw(b, ".Lhg_fail:\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    leave\n");
    braw(b, "    ret\n");
    /* ---- 小对象尺寸分级（≤256 字节）----
     * 空闲链表按地址排序并合并，小对象频繁分配/释放时每次都要走一遍链表（O(列表长)）
     * 这里给 16..256 每 16 字节一档，各挂一条 LIFO 链：分配 O(1)，释放 O(1)，
     * 不再合并（块大小固定对齐，跨档也不会浪费）；大于 256 字节的仍走原路径 */
    braw(b, "    .section .bss\n");
    braw(b, "    .globl __size_head\n");
    braw(b, "__size_head:\n    .zero 136\n");           /* 17 档 × 8 字节 */
    braw(b, "    .section .text\n");
    braw(b, "__alloc_nolock:\n");
    braw(b, "    add rdi, 15\n    add rdi, 8\n    and rdi, -16\n");   /* need = align16(n+8) */
    braw(b, "    cmp rdi, 256\n");
    braw(b, "    ja .Lalloc_big\n");
    braw(b, "    mov rcx, rdi\n");
    braw(b, "    shr rcx, 4\n");
    braw(b, "    lea rdx, [rip + __size_head]\n");
    braw(b, "    mov rax, [rdx + rcx*8]\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jz .Lalloc_big\n");
    braw(b, "    mov rsi, [rax + 8]\n");
    braw(b, "    mov [rdx + rcx*8], rsi\n");
    if (g_check_leaks) braw(b, "    lock inc qword ptr [rip + __live_blocks]\n");
    braw(b, "    add rax, 8\n");
    braw(b, "    ret\n");
    braw(b, ".Lalloc_big:\n");
    braw(b, "    mov rax, [rip + __free_head]\n");                    /* cur */
    braw(b, "    xor rcx, rcx\n");                                    /* prev */
    braw(b, "    test rax, rax\n");
    braw(b, "    jz .Lalloc_expand\n");
    braw(b, "    mov r8d, 24\n");                          /* 最多扫 24 个空闲块：碎片化时不至于 O(列表长) */
    braw(b, ".Lalloc_scan:\n");
    braw(b, "    dec r8d\n");
    braw(b, "    jz .Lalloc_expand\n");
    braw(b, "    mov rdx, [rax]\n");                        /* cur->size */
    braw(b, "    cmp rdx, rdi\n");
    braw(b, "    jge .Lalloc_fit\n");
    braw(b, "    mov rcx, rax\n");                          /* prev = cur */
    braw(b, "    mov rax, [rax + 8]\n");                    /* cur = cur->next */
    braw(b, "    test rax, rax\n");
    braw(b, "    jnz .Lalloc_scan\n");
    braw(b, "    jmp .Lalloc_expand\n");
    braw(b, ".Lalloc_fit:\n");                              /* rax = cur 块首，rcx = prev */
    braw(b, "    mov rdx, [rax + 8]\n");                    /* nxt = cur->next */
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jnz .Lalloc_nothead\n");
    braw(b, "    mov [rip + __free_head], rdx\n");
    braw(b, "    jmp .Lalloc_split\n");
    braw(b, ".Lalloc_nothead:\n");
    braw(b, "    mov [rcx + 8], rdx\n");
    braw(b, ".Lalloc_split:\n");
    braw(b, "    mov rsi, [rax]\n");
    braw(b, "    sub rsi, rdi\n");
    braw(b, "    cmp rsi, 32\n");
    braw(b, "    jb .Lalloc_ret\n");
    braw(b, "    mov [rax], rdi\n");                        /* 命中块缩到 need */
    braw(b, "    lea rcx, [rax + rdi]\n");
    braw(b, "    mov [rcx], rsi\n");
    braw(b, "    mov rdx, [rip + __free_head]\n");
    braw(b, "    mov [rcx + 8], rdx\n");
    braw(b, "    mov [rip + __free_head], rcx\n");
    braw(b, ".Lalloc_ret:\n");
    if (g_check_leaks) braw(b, "    lock inc qword ptr [rip + __live_blocks]\n");
    braw(b, "    add rax, 8\n");
    braw(b, "    ret\n");
    braw(b, ".Lalloc_expand:\n");
    braw(b, "    mov rcx, [rip + __heap_cur]\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lalloc_grow\n");
    braw(b, "    mov rsi, rcx\n");
    braw(b, "    add rsi, rdi\n");
    braw(b, "    mov rdx, [rip + __heap_end]\n");
    braw(b, "    cmp rsi, rdx\n");
    braw(b, "    jbe .Lalloc_in_chunk\n");
    braw(b, ".Lalloc_grow:\n");
    braw(b, "    push rdi\n");
    braw(b, "    call __heap_grow\n");
    braw(b, "    pop rdi\n");
    braw(b, "    test eax, eax\n");
    braw(b, "    jz .Lalloc_oom\n");
    braw(b, "    jmp .Lalloc_expand\n");
    braw(b, ".Lalloc_in_chunk:\n");
    braw(b, "    mov rcx, [rip + __heap_cur]\n");
    braw(b, "    mov [rcx], rdi\n");
    braw(b, "    lea rsi, [rcx + rdi]\n");
    braw(b, "    mov [rip + __heap_cur], rsi\n");
    if (g_check_leaks) braw(b, "    lock inc qword ptr [rip + __live_blocks]\n");
    braw(b, "    lea rax, [rcx + 8]\n");
    braw(b, "    ret\n");
    braw(b, ".Lalloc_oom:\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    ret\n");
    /* __realloc(ptr, newbytes)：ptr 空 → 等同 alloc；newbytes 0 → free 并返回 0
     * 不超过原负载容量 → 原指针；分配新块、复制旧负载、释放旧块 */
    braw(b, "    .global __realloc\n");
    braw(b, "__realloc:\n");
    /* 全程持锁，内部只调 nolock 版本（`call` 破坏 caller-saved ⇒ 关键值放栈） */
    braw(b, "    push rdi\n");
    braw(b, "    push rsi\n");
    braw(b, "    call __heap_lock_acquire\n");
    braw(b, "    pop rsi\n");
    braw(b, "    pop rdi\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jnz .Lre_have\n");
    braw(b, "    mov rdi, rsi\n");
    braw(b, "    call __alloc_nolock\n");
    braw(b, "    push rax\n");
    braw(b, "    call __heap_lock_release\n");
    braw(b, "    pop rax\n");
    braw(b, "    ret\n");
    braw(b, ".Lre_have:\n");
    braw(b, "    test rsi, rsi\n");
    braw(b, "    jnz .Lre_size\n");
    braw(b, "    call __free_nolock\n");
    braw(b, "    call __heap_lock_release\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    ret\n");
    braw(b, ".Lre_size:\n");
    braw(b, "    mov r10, [rdi - 8]\n");
    braw(b, "    sub r10, 8\n");
    braw(b, "    cmp rsi, r10\n");
    braw(b, "    ja .Lre_grow\n");
    braw(b, "    push rdi\n");
    braw(b, "    call __heap_lock_release\n");
    braw(b, "    pop rax\n");
    braw(b, "    ret\n");
    braw(b, ".Lre_grow:\n");
    braw(b, "    sub rsp, 32\n");
    braw(b, "    mov [rsp], rdi\n");
    braw(b, "    mov [rsp+8], r10\n");
    braw(b, "    mov rdi, rsi\n");
    braw(b, "    call __alloc_nolock\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jnz .Lre_got\n");
    braw(b, "    add rsp, 32\n");
    braw(b, "    call __heap_lock_release\n");
    braw(b, "    jmp __oom\n");
    braw(b, ".Lre_got:\n");
    braw(b, "    mov [rsp+16], rax\n");
    braw(b, "    mov rcx, [rsp+8]\n");
    braw(b, "    mov rsi, [rsp]\n");
    braw(b, "    mov rdi, [rsp+16]\n");
    braw(b, ".Lre_tail:\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lre_free\n");
    braw(b, ".Lre_cpb:\n");
    braw(b, "    mov al, [rsi]\n");
    braw(b, "    mov [rdi], al\n");
    braw(b, "    add rsi, 1\n");
    braw(b, "    add rdi, 1\n");
    braw(b, "    sub rcx, 1\n");
    braw(b, "    jnz .Lre_cpb\n");
    braw(b, ".Lre_free:\n");
    braw(b, "    mov rdi, [rsp]\n");
    braw(b, "    call __free_nolock\n");
    braw(b, "    mov rax, [rsp+16]\n");
    braw(b, "    add rsp, 32\n");
    braw(b, "    call __heap_lock_release\n");
    braw(b, "    ret\n");
    braw(b, "    .global __free\n");
    braw(b, "__free:\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Lfree_null_w\n");
    braw(b, "    mov rax, [rip + __heap_lo]\n");
    braw(b, "    cmp rdi, rax\n");
    braw(b, "    jb .Lfree_null_w\n");
    braw(b, "    lea rax, [rdi - 8]\n");
    braw(b, "    mov rdx, [rax]\n");
    braw(b, "    cmp rdx, 256\n");
    braw(b, "    ja .Lfree_global\n");
    braw(b, "    mov rcx, rdx\n");
    braw(b, "    shr rcx, 4\n");
    /* 外部入口不经过 _start 时 r14 为 0：回退到主线程状态块 */
    braw(b, "    mov r8, r14\n");
    braw(b, "    test r8, r8\n");
    braw(b, "    jnz .Lfree_state\n");
    braw(b, "    lea r8, [rip + __tstate_main]\n");
    braw(b, ".Lfree_state:\n");
    braw(b, "    lea rsi, [r8 + 64]\n");
    braw(b, "    cmp qword ptr [rsi + rcx*8], rax\n");
    braw(b, "    je .Lfree_dup\n");
    braw(b, "    mov rdx, [r8 + 200]\n");
    braw(b, "    cmp rdx, 64\n");
    braw(b, "    jae .Lfree_global\n");
    braw(b, "    mov rdx, [rsi + rcx*8]\n");
    braw(b, "    mov [rax + 8], rdx\n");
    braw(b, "    mov [rsi + rcx*8], rax\n");
    braw(b, "    inc qword ptr [r8 + 200]\n");
    if (g_check_leaks) braw(b, "    lock dec qword ptr [rip + __live_blocks]\n");
    braw(b, "    ret\n");
    braw(b, ".Lfree_global:\n");
    braw(b, "    cmp qword ptr [rip + __heap_mt], 0\n");
    braw(b, "    jne .Lfree_locked\n");
    braw(b, "    jmp __free_nolock\n");
    braw(b, ".Lfree_locked:\n");
    braw(b, "    push rdi\n");
    braw(b, "    call __heap_lock_acquire\n");
    braw(b, "    pop rdi\n");
    braw(b, "    call __free_nolock\n");
    braw(b, "    call __heap_lock_release\n");
    braw(b, "    ret\n");
    braw(b, ".Lfree_null_w:\n");
    braw(b, "    ret\n");
    braw(b, "__free_nolock:\n");
    /* free(null) 为空操作：rdi = 0 时 lea [rdi-8] 会写到 -8 并段错误（139）
     * 判空在**加锁之前**：null 不必碰堆，也不需要同步 */
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Lfree_null\n");
    /* 非堆指针（字符串字面量等静态地址）不释放：块头是字面量的长度字，
     * 按空闲链处理会写坏 .data，第二次释放触发 double free */
    braw(b, "    mov rax, [rip + __heap_lo]\n");
    braw(b, "    cmp rdi, rax\n");
    braw(b, "    jb .Lfree_null\n");
    braw(b, "    lea rax, [rdi - 8]\n");
    /* 小对象：按尺寸档挂 LIFO 链，不做排序与合并（O(1)） */
    braw(b, "    mov rdx, [rax]\n");
    braw(b, "    cmp rdx, 256\n");
    braw(b, "    ja .Lfree_big\n");
    braw(b, "    shr rdx, 4\n");
    braw(b, "    lea rcx, [rip + __size_head]\n");
    braw(b, "    mov rsi, [rcx + rdx*8]\n");
    braw(b, "    cmp rsi, rax\n");                      /* 立刻重复释放：链头就是它 */
    braw(b, "    je .Lfree_dup\n");
    braw(b, "    mov [rax + 8], rsi\n");
    braw(b, "    mov [rcx + rdx*8], rax\n");
    if (g_check_leaks) braw(b, "    lock dec qword ptr [rip + __live_blocks]\n");
    braw(b, "    ret\n");
    braw(b, ".Lfree_big:\n");
    braw(b, "    mov rcx, [rip + __free_head]\n");
    braw(b, "    xor rdi, rdi\n");
    braw(b, ".Lfree_scan:\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lfree_insert\n");
    braw(b, "    cmp rcx, rax\n");
    braw(b, "    je .Lfree_dup\n");
    braw(b, "    ja .Lfree_insert\n");
    braw(b, "    mov rdi, rcx\n");
    braw(b, "    mov rcx, [rcx + 8]\n");
    braw(b, "    jmp .Lfree_scan\n");
    braw(b, ".Lfree_insert:\n");
    /* 用 r9：此处 rcx 持有空闲链的 next，clobber 会让链写坏（--check-leaks 下
     * 析构器抛出后再次分配 ⇒ 空闲链头变成 1 ⇒ SIGSEGV） */
    if (g_check_leaks) braw(b, "    lock dec qword ptr [rip + __live_blocks]\n");
    braw(b, "    mov [rax + 8], rcx\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Lfree_sethead\n");
    braw(b, "    mov [rdi + 8], rax\n");
    braw(b, "    jmp .Lfree_co_next\n");
    braw(b, ".Lfree_sethead:\n");
    braw(b, "    mov [rip + __free_head], rax\n");
    braw(b, ".Lfree_co_next:\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lfree_co_prev\n");
    braw(b, "    mov rdx, [rax]\n");
    braw(b, "    lea rsi, [rax + rdx]\n");
    braw(b, "    cmp rsi, rcx\n");
    braw(b, "    jne .Lfree_co_prev\n");
    braw(b, "    mov rdx, [rcx]\n");
    braw(b, "    mov rsi, [rax]\n");
    braw(b, "    add rsi, rdx\n");
    braw(b, "    mov [rax], rsi\n");
    braw(b, "    mov rdx, [rcx + 8]\n");
    braw(b, "    mov [rax + 8], rdx\n");
    braw(b, ".Lfree_co_prev:\n");
    braw(b, "    test rdi, rdi\n");
    braw(b, "    jz .Lfree_done\n");
    braw(b, "    mov rdx, [rdi]\n");
    braw(b, "    lea rsi, [rdi + rdx]\n");
    braw(b, "    cmp rsi, rax\n");
    braw(b, "    jne .Lfree_done\n");
    braw(b, "    mov rdx, [rax]\n");
    braw(b, "    mov rsi, [rdi]\n");
    braw(b, "    add rsi, rdx\n");
    braw(b, "    mov [rdi], rsi\n");
    braw(b, "    mov rdx, [rax + 8]\n");
    braw(b, "    mov [rdi + 8], rdx\n");
    braw(b, ".Lfree_done:\n");
    braw(b, "    ret\n");
    braw(b, ".Lfree_dup:\n");
    rt_write_err(b, ".LRTERR_DOUBLE_FREE", RT_MSG_DOUBLE_FREE);
    emit_exit_code(b, "138");
    braw(b, ".Lfree_null:\n");
    braw(b, "    ret\n");
    /* 运行时致命失败（`new` 分配失败 / 运行期数组长度为负）：以退出码 137 结束
     * `new` 的调用点 `test rax,rax; jz` 直接跳来（拿到 0 继续写 → SIGSEGV） */
    braw(b, "    .global __oom\n");
    braw(b, "__oom:\n");
    if (target_windows()) {
        /* Windows：stderr 经 __win_write（OOM 消息不带行号） */
        rt_write_err(b, ".LRTERR_OOM", RT_MSG_OOM);
    } else if (!target_tenon()) {   /* Tenon：直接打一条静态消息（无 fd/stderr） */
        braw(b, "    sub rsp, 32\n");
        braw(b, "    mov rax, r8\n");
        braw(b, "    lea rdi, [rsp + 16]\n");
        braw(b, "    mov r8, 10\n");
        braw(b, ".Loom_digits:\n");
        braw(b, "    xor rdx, rdx\n");
        braw(b, "    div r8\n");
        braw(b, "    add edx, 48\n");
        braw(b, "    sub rdi, 1\n");
        braw(b, "    mov [rdi], dl\n");
        braw(b, "    test rax, rax\n");
        braw(b, "    jnz .Loom_digits\n");
        braw(b, "    mov r10, rdi\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    lea rsi, [rip + .LRTERR_OOM_AT]\n");
        bfmt(b, "    mov edx, %d\n", (int)strlen(RT_MSG_OOM_AT));
        braw(b, "    syscall\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    mov rsi, r10\n");
        braw(b, "    lea rdx, [rsp + 16]\n");
        braw(b, "    sub rdx, rsi\n");
        braw(b, "    syscall\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    lea rsi, [rip + .LRTERR_OOM_END]\n");
        braw(b, "    mov edx, 1\n");
        braw(b, "    syscall\n");
    } else {
        rt_write_err(b, ".LRTERR_OOM_AT", RT_MSG_OOM_AT);
    }
    emit_exit_code(b, "137");
    /* 非法类型转换（`(B&)a` 的对象实际非 B/其子类）：退出码 71（EX_OSERR） */
    braw(b, "    .global __cast_fail\n");
    braw(b, "__cast_fail:\n");
    if (target_windows()) {
        /* Windows：stderr 经 __win_write（转换失败消息不带行号） */
        rt_write_err(b, ".LRTERR_CAST", RT_MSG_CAST);
    } else if (!target_tenon()) {   /* Tenon：直接打一条静态消息（无 fd/stderr） */
        braw(b, "    sub rsp, 32\n");
        braw(b, "    mov rax, r8\n");
        braw(b, "    lea rdi, [rsp + 16]\n");
        braw(b, "    mov r8, 10\n");
        braw(b, ".Lcast_digits:\n");
        braw(b, "    xor rdx, rdx\n");
        braw(b, "    div r8\n");
        braw(b, "    add edx, 48\n");
        braw(b, "    sub rdi, 1\n");
        braw(b, "    mov [rdi], dl\n");
        braw(b, "    test rax, rax\n");
        braw(b, "    jnz .Lcast_digits\n");
        braw(b, "    mov r10, rdi\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    lea rsi, [rip + .LRTERR_CAST_AT]\n");
        bfmt(b, "    mov edx, %d\n", (int)strlen(RT_MSG_CAST_AT));
        braw(b, "    syscall\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    mov rsi, r10\n");
        braw(b, "    lea rdx, [rsp + 16]\n");
        braw(b, "    sub rdx, rsi\n");
        braw(b, "    syscall\n");
        braw(b, "    mov eax, 1\n    mov edi, 2\n");
        braw(b, "    lea rsi, [rip + .LRTERR_CAST_END]\n");
        braw(b, "    mov edx, 1\n");
        braw(b, "    syscall\n");
    } else {
        rt_write_err(b, ".LRTERR_CAST_AT", RT_MSG_CAST_AT);
    }
    emit_exit_code(b, "71");
    if (g_bounds_check) {
        /* 数组越界：直接以退出码 134（128+SIGABRT 惯例）结束，便于测试断言 */
        braw(b, ".global __bounds_fail\n");
        braw(b, "__bounds_fail:\n");
        if (target_windows()) {
            /* Windows：stderr 经 __win_write（越界消息不带行号） */
            rt_write_err(b, ".LRTERR_BOUNDS", RT_MSG_BOUNDS);
        } else if (!target_tenon()) {   /* Tenon：直接打一条静态消息（无 fd/stderr） */
            /* r8 = 越界发生的源码行号：转十进制并写 "… at line N\n"（不返回） */
            braw(b, "    sub rsp, 32\n");
            braw(b, "    mov rax, r8\n");
            braw(b, "    lea rdi, [rsp + 16]\n");
            braw(b, "    mov r8, 10\n");
            braw(b, ".Lbf_digits:\n");
            braw(b, "    xor rdx, rdx\n");
            braw(b, "    div r8\n");
            braw(b, "    add edx, 48\n");
            braw(b, "    sub rdi, 1\n");
            braw(b, "    mov [rdi], dl\n");
            braw(b, "    test rax, rax\n");
            braw(b, "    jnz .Lbf_digits\n");
            braw(b, "    mov r10, rdi\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    lea rsi, [rip + .LRTERR_BOUNDS_AT]\n");
            bfmt(b, "    mov edx, %d\n", (int)strlen(RT_MSG_BOUNDS_AT));
            braw(b, "    syscall\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    mov rsi, r10\n");
            braw(b, "    lea rdx, [rsp + 16]\n");
            braw(b, "    sub rdx, rsi\n");
            braw(b, "    syscall\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    lea rsi, [rip + .LRTERR_BOUNDS_END]\n");
            braw(b, "    mov edx, 1\n");
            braw(b, "    syscall\n");
        } else {
            rt_write_err(b, ".LRTERR_BOUNDS_AT", RT_MSG_BOUNDS_AT);
        }
        emit_exit_code(b, "134");
    }
    /* envp 查找：rdi = 名字数组指针、rsi = 名字长度；命中返回 '=' 之后的值指针，未命中返回 0 */
    braw(b, ".global __getenv\n");
    braw(b, "__getenv:\n");
    braw(b, "    mov rax, [rip + __envp]\n");
    braw(b, "    test rax, rax\n");
    braw(b, "    jz .Lge_none\n");
    braw(b, ".Lge_next:\n");
    braw(b, "    mov rcx, [rax]\n");
    braw(b, "    test rcx, rcx\n");
    braw(b, "    jz .Lge_none\n");
    braw(b, "    xor edx, edx\n");
    braw(b, ".Lge_cmp:\n");
    braw(b, "    cmp rdx, rsi\n");
    braw(b, "    jae .Lge_eq\n");
    braw(b, "    mov r8b, [rdi + rdx]\n");
    braw(b, "    mov r9b, [rcx + rdx]\n");
    braw(b, "    cmp r8b, r9b\n");
    braw(b, "    jne .Lge_skip\n");
    braw(b, "    inc rdx\n");
    braw(b, "    jmp .Lge_cmp\n");
    braw(b, ".Lge_eq:\n");
    braw(b, "    cmp byte ptr [rcx + rdx], 61\n");   /* '=' */
    braw(b, "    jne .Lge_skip\n");
    braw(b, "    lea rax, [rcx + rdx + 1]\n");
    braw(b, "    ret\n");
    braw(b, ".Lge_skip:\n");
    braw(b, "    add rax, 8\n");
    braw(b, "    jmp .Lge_next\n");
    braw(b, ".Lge_none:\n");
    braw(b, "    xor eax, eax\n");
    braw(b, "    ret\n");
    if (g_nil_check && !g_library_mode) {
        /* 空指针解引用：行号在 r8，打印 "runtime error: null dereference at line N\n" 后 exit 139 */
        braw(b, ".global __nil_fail\n");
        braw(b, "__nil_fail:\n");
        if (target_windows()) {
            /* Windows：stderr 经 __win_write（空引用消息不带行号） */
            rt_write_err(b, ".LRTERR_NIL", RT_MSG_NIL);
        } else if (!target_tenon()) {   /* Tenon：直接打一条静态消息（无 fd/stderr） */
            braw(b, "    sub rsp, 32\n");
            braw(b, "    mov rax, r8\n");
            braw(b, "    lea rdi, [rsp + 16]\n");
            braw(b, "    mov r8, 10\n");
            braw(b, ".Lnf_digits:\n");
            braw(b, "    xor rdx, rdx\n");
            braw(b, "    div r8\n");
            braw(b, "    add edx, 48\n");
            braw(b, "    sub rdi, 1\n");
            braw(b, "    mov [rdi], dl\n");
            braw(b, "    test rax, rax\n");
            braw(b, "    jnz .Lnf_digits\n");
            braw(b, "    mov r10, rdi\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    lea rsi, [rip + .LRTERR_NIL_AT]\n");
            bfmt(b, "    mov edx, %d\n", (int)strlen(RT_MSG_NIL_AT));
            braw(b, "    syscall\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    mov rsi, r10\n");
            braw(b, "    lea rdx, [rsp + 16]\n");
            braw(b, "    sub rdx, rsi\n");
            braw(b, "    syscall\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    lea rsi, [rip + .LRTERR_NIL_END]\n");
            braw(b, "    mov edx, 1\n");
            braw(b, "    syscall\n");
        } else {
            rt_write_err(b, ".LRTERR_NIL_AT", RT_MSG_NIL_AT);
        }
        emit_exit_code(b, "139");
    }
}

/* ---------- `.mortise` 元数据段（规范 15.4.4）----------
 * 阶段 1 用**文本格式**：每行一条记录、NUL 结尾（容器将来换成 ET_DYN 共享对象时内容不变）
 * 只导出**非文件局部**（有 namespace）的顶层声明 —— 规范 5：没有 namespace 的成员无法被其他文件访问
 * 导入方（阶段 2）靠它做跨单元的类型/可见性/所有权检查与链接；运行时符号（__alloc/__free/...）
 * 库代码引用运行时符号时记录 `dep runtime`（由应用单元或 loader 提供，见 g_library_mode）
 *
 * 记录格式（字段以空白分隔，`-` 表示空）：
 *   MORTISE <abi> <arch> <endian>
 *   path <库规范路径>            unit <源文件>
 *   dep runtime
 *   fn  <sym> <vis> <pkg> <ns> <name> <ret> <n> <t1> ...
 *   cls <sym> <kind> <vis> <pkg> <ns> <name> <alloc> <fsize> <copy> <dtor> <parent> <nfield> <nmethod>
 *   fld <cls> <name> <off> <size> <type>
 *   mth <cls> <kind> <name> <slot> <symbol> <ret> <n> <t1> ...
 *   vtb <cls> <nslot>
 *   enumc <cls> <name> <value>
 */
/* 类型树是否带 readonly / volatile（元数据类型串用 `readonly:` / `volatile:` 前缀表示整体深限定） */
static int meta_type_any_ro(const struct mc_type *t)
{
    if (!t) return 0;
    if (t->is_readonly) return 1;
    if (t->tkind == MT_ARRAY || t->tkind == MT_PTR || t->tkind == MT_REF)
        return meta_type_any_ro(t->elem);
    return 0;
}
static int meta_type_any_vol(const struct mc_type *t)
{
    if (!t) return 0;
    if (t->is_volatile) return 1;
    if (t->tkind == MT_ARRAY || t->tkind == MT_PTR || t->tkind == MT_REF)
        return meta_type_any_vol(t->elem);
    return 0;
}

static void meta_type_core_into(const struct mc_type *t, char *buf, int n)
{
    if (!t) { snprintf(buf, n, "-"); return; }
    if (t->tkind == MT_PRIMARY) { mangle_type_into(t, buf, n); return; }   /* 含泛型实参（Foo$s32） */
    char e[200];
    meta_type_core_into(t->elem, e, sizeof e);
    snprintf(buf, n, "%s%s", e, t->tkind == MT_PTR ? "*" : (t->tkind == MT_REF ? "&" : "[]"));
}

/* include_ro=1：只读类型加 `readonly:` 前缀（元数据消费侧还原限定）；var 行的类型列用 0，
 * 只读由单独字段表达；volatile 前缀始终发射（var 行同样记录） */
static void meta_type_into_ro(const struct mc_type *t, char *buf, int n, int include_ro)
{
    if (!t) { snprintf(buf, n, "-"); return; }
    int ro = include_ro && meta_type_any_ro(t);
    int vol = meta_type_any_vol(t);
    if (ro || vol) {
        size_t u = 0;
        if (ro && (int)u < n) u += (size_t)snprintf(buf + u, n - (int)u, "readonly:");
        if (vol && (int)u < n) u += (size_t)snprintf(buf + u, n - (int)u, "volatile:");
        if ((int)u < n) meta_type_core_into(t, buf + u, n - (int)u);
        return;
    }
    meta_type_core_into(t, buf, n);
}
static void meta_type_into(const struct mc_type *t, char *buf, int n)
{
    meta_type_into_ro(t, buf, n, 1);
}

/* 一行文本 → `.asciz`（转义 \ 与 "；换行写进字符串本身） */
static void meta_emit_line(struct buf *b, const char *text)
{
    braw(b, "    .asciz \"");
    for (const char *p = text; *p; p++) {
        if (*p == '"' || *p == '\\') bfmt(b, "\\%c", *p);
        else if (*p == '\n') braw(b, "\\n");
        else bfmt(b, "%c", *p);
    }
    braw(b, "\"\n");
}

/* 符号字符判定：标识符与符号名里的边界字符 */
static int asm_sym_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '$' || c == '.';
}

/* 生成文本中是否引用指定符号（跳过字符串字面量与注释） */
static int text_refs_symbol(const char *src, const char *sym)
{
    size_t n = strlen(sym);
    int in_str = 0;
    for (const char *p = src; *p; p++) {
        if (in_str) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == '"') in_str = 0;
            continue;
        }
        if (*p == '"') { in_str = 1; continue; }
        if (*p == '#') {
            while (*p && *p != '\n') p++;
            if (!*p) break;
            continue;
        }
        if (strncmp(p, sym, n) != 0) continue;
        char prev = (p == src) ? ' ' : p[-1];
        char next = p[n];
        if (!asm_sym_char(prev) && !asm_sym_char(next)) return 1;
    }
    return 0;
}

/* 运行时符号表：`emit_runtime` 文本里行首的 `__` 标签（去重） */
static char **runtime_symbol_list(int *count)
{
    struct buf rt = {0};
    emit_runtime(&rt);
    char **out = NULL;
    int n = 0, cap = 0;
    const char *p = rt.s;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 3 && p[0] == '_' && p[1] == '_') {
            const char *colon = (const char *)memchr(p, ':', len);
            if (colon && (size_t)(colon - p) + 1 == len) {
                size_t sl = (size_t)(colon - p);
                if (sl < 256) {
                    char sym[256];
                    memcpy(sym, p, sl);
                    sym[sl] = '\0';
                    int dup = 0;
                    for (int i = 0; i < n; i++)
                        if (strcmp(out[i], sym) == 0) { dup = 1; break; }
                    if (!dup) {
                        if (n == cap) {
                            cap = cap ? cap * 2 : 32;
                            out = (char **)realloc(out, sizeof *out * (size_t)cap);
                        }
                        if (out) out[n++] = strdup(sym);
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(rt.s);
    *count = n;
    return out;
}

static int runtime_ref_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char **mc_codegen_runtime_refs(const char *src, int *count)
{
    char **syms = NULL;
    int n = 0;
    if (count) *count = 0;
    if (!src) return NULL;
    syms = runtime_symbol_list(&n);
    char **hits = n > 0 ? (char **)calloc((size_t)n, sizeof *hits) : NULL;
    int nh = 0;
    for (int i = 0; i < n; i++) {
        if (hits && text_refs_symbol(src, syms[i])) hits[nh++] = syms[i];
        else free(syms[i]);
    }
    free(syms);
    if (nh > 1) qsort(hits, (size_t)nh, sizeof *hits, runtime_ref_cmp);
    if (count) *count = nh;
    return hits;
}

/* 库单元元数据：是否引用应用侧运行时符号 */
static int emitted_runtime_refs(const char *src)
{
    int n = 0;
    char **refs = mc_codegen_runtime_refs(src, &n);
    for (int i = 0; i < n; i++) free(refs[i]);
    free(refs);
    return n > 0;
}

/* ---------- 全局数据定义（MCN_GLOBAL） ---------- */
/* 全局对象的静态存储大小（数组含 8 字节长度头；字符串初始化数组另留结尾 NUL） */
static int cg_global_copy_class(const struct mc_global *g)
{
    if (!g || !g->type || g->type->tkind != MT_PRIMARY || !g->type->name) return 0;
    const char *cn = class_type_name(g->type);
    struct mc_class *c = cn ? find_mc_class(cn) : NULL;
    return c && c->is_copy;
}

static int cg_global_size(const struct mc_global *g)
{
    const struct mc_type *t = g->type;
    if (!t) return 8;
    if (t->tkind == MT_ARRAY) {
        int esz = t->elem ? type_size(t->elem) : 1;
        return 8 + esz * g->array_len + (g->const_kind == 2 ? 1 : 0);
    }
    if (cg_global_copy_class(g))
        return copy_obj_size(class_type_name(t));
    return type_size(t);
}

static int cg_global_align(const struct mc_type *t)
{
    if (!t) return 8;
    if (t->tkind == MT_ARRAY || t->tkind == MT_PTR || t->tkind == MT_REF) return 8;
    if (t->tkind == MT_PRIMARY) {
        struct cg_class *cls = find_class(class_type_name(t));
        if (cls) return cls->align > 8 ? cls->align : 8;
        int sz = type_size(t);
        if (sz <= 1) return 1;
        if (sz <= 2) return 2;
        if (sz <= 4) return 4;
        return 8;
    }
    return 8;
}

static int cg_global_is_zero(const struct mc_global *g)
{
    if (g->type && g->type->tkind == MT_ARRAY) {
        if (g->array_len != 0) return 0;               /* 长度头非零 */
        return g->const_kind != 2 || g->const_len == 0;
    }
    if (g->const_kind != 1) return 1;
    unsigned long long uv = (unsigned long long)g->const_int;
    int sz = type_size(g->type);
    unsigned long long mask = (sz >= 8) ? ~0ULL : ((1ULL << (sz * 8)) - 1);
    return (uv & mask) == 0;
}

static void emit_global_defs(struct buf *b, const struct mc_node *root)
{
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind != MCN_GLOBAL) continue;
        struct mc_global *g = (struct mc_global *)n;
        if (g->is_extern || n->is_external) continue;
        if (!g->type || !g->name) continue;
        const struct mc_type *t = g->type;
        g->size = cg_global_size(g);
        g->align = cg_global_align(t);
        if (g->attr_align > g->align) g->align = g->attr_align;
        if (g->is_readonly) g->section = 2;             /* .rodata */
        else if (t->tkind == MT_ARRAY && g->array_len > 0) g->section = 0;  /* 长度头是静态初值 */
        else if (cg_global_is_zero(g)) g->section = 1;  /* .bss */
        else g->section = 0;                            /* .data */
        const char *sec = g->attr_section ? g->attr_section : NULL;
        if (sec) {
            if (strcmp(sec, ".text") == 0 || strcmp(sec, ".rodata") == 0 ||
                strcmp(sec, ".data") == 0 || strcmp(sec, ".bss") == 0 ||
                strcmp(sec, ".mortise") == 0)
                bfmt(b, ".section %s\n", sec);
            else
                bfmt(b, ".section %s,%s,@progbits\n", sec, g->is_readonly ? "\"a\"" : "\"aw\"");
        } else {
            braw(b, g->section == 2 ? ".section .rodata\n" :
                     g->section == 1 ? ".section .bss\n" : ".section .data\n");
        }
        const char *sym = g->symname ? g->symname : g->name;
        int want_global = (g->decl_ns != NULL) || g->is_export;
        int pow = 0;
        while (pow < 16 && (1 << pow) < g->align) pow++;
        if (pow) bfmt(b, "    .p2align %d\n", pow);
        if (want_global) bfmt(b, ".global %s\n", sym);
        if (t->tkind == MT_ARRAY) {
            if (g->section == 1) {
                braw(b, "    .zero 8\n");
                bfmt(b, "%s:\n", sym);
                if (g->size > 8) bfmt(b, "    .zero %d\n", g->size - 8);
                continue;
            }
            bfmt(b, "    .quad %d\n", g->array_len);
            bfmt(b, "%s:\n", sym);
            if (g->const_kind == 2) {
                for (int i = 0; i < g->const_len; i++)
                    bfmt(b, "    .byte %d\n", (unsigned char)g->const_str[i]);
                for (int i = g->const_len; i < g->array_len; i++)
                    braw(b, "    .byte 0\n");
                braw(b, "    .byte 0\n");
            } else {
                int esz = t->elem ? type_size(t->elem) : 1;
                if (esz * g->array_len > 0) bfmt(b, "    .zero %d\n", esz * g->array_len);
            }
            continue;
        }
        if (g->section == 1) {
            bfmt(b, "%s:\n", sym);
            if (g->size > 0) bfmt(b, "    .zero %d\n", g->size);
            continue;
        }
        bfmt(b, "%s:\n", sym);
        if (cg_global_copy_class(g) || g->const_kind != 1) {
            if (g->size > 0) bfmt(b, "    .zero %d\n", g->size);
            continue;
        }
        unsigned long long uv = (unsigned long long)g->const_int;
        for (int i = 0; i < g->size; i++)
            bfmt(b, "    .byte %d\n", (int)((uv >> (8 * i)) & 0xFFu));
    }
}

static const char *vis_name(enum mc_access a)
{
    switch (a) {
        case MA_PUBLIC: return "public";
        case MA_PRIVATE: return "private";
        case MA_SELF: return "self";
        default: return "package";
    }
}

static void meta_class_kind(const struct mc_class *c, char *buf, int n)
{
    const char *k = c->ckind == MCK_INTERFACE ? "interface" :
                    (c->ckind == MCK_ABSTRACT ? "abstract" :
                     (c->ckind == MCK_ENUM ? "enum" : (c->is_copy ? "copy" : "class")));
    snprintf(buf, n, "%s", k);
}

static const char *meta_section_name(int s)
{
    return s == 2 ? ".rodata" : (s == 1 ? ".bss" : ".data");
}

/* exp / ext 行收集（去重、排序） */
struct meta_sym { const char *kind; const char *sym; const char *name; };
static void meta_sym_add(struct meta_sym **arr, int *n, int *cap,
                         const char *kind, const char *sym, const char *name)
{
    if (!sym) return;
    for (int i = 0; i < *n; i++)
        if (strcmp((*arr)[i].kind, kind) == 0 && strcmp((*arr)[i].sym, sym) == 0 &&
            ((!name && !(*arr)[i].name) || (name && (*arr)[i].name && strcmp(name, (*arr)[i].name) == 0)))
            return;
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *arr = (struct meta_sym *)realloc(*arr, sizeof **arr * (size_t)*cap);
    }
    (*arr)[*n].kind = kind; (*arr)[*n].sym = sym; (*arr)[*n].name = name;
    (*n)++;
}
static int meta_sym_cmp(const void *a, const void *b)
{
    const struct meta_sym *x = (const struct meta_sym *)a, *y = (const struct meta_sym *)b;
    int c = strcmp(x->kind, y->kind);
    if (c) return c;
    c = strcmp(x->sym, y->sym);
    if (c) return c;
    return (x->name && y->name) ? strcmp(x->name, y->name) : (x->name ? 1 : (y->name ? -1 : 0));
}

static void emit_metadata(struct buf *b, const struct mc_node *root)
{
    braw(b, ".section .mortise,\"a\",@progbits\n");   /* SHF_ALLOC（规范 15.4.3）：随 ELF 加载，只读 */
    /* line 要容纳「类符号 + 方法名 + 签名」的完整 mth 行（DESIGN §5 第 9 字段），
     * 1024 在多重载/长类型名下会截断 */
    char line[4096], t1[256], t2[256];
    /* ABI 2（DESIGN §5）：方法/构造器符号带签名、mth 行追加 <sig> 字段 */
    meta_emit_line(b, "MORTISE 5 x86_64 little");
    /* 记录构建该库时的**码生选项**（P2）：消费侧据此做一致性校验，
     * 避免「同名不同实现」（例如 --bounds-check 生成的实例与未生成的混链） */
    if (g_bounds_check) meta_emit_line(b, "cgopt bounds-check");
    if (g_has_enum_data && g_library_mode) {
        char initsym[900];
        lib_enum_init_symbol(root, initsym, sizeof initsym);
        snprintf(line, sizeof line, "eninit %s", initsym);
        meta_emit_line(b, line);
    }
    /* path / unit：semA 把库的规范路径记在 unit 上下文里；codegen 侧从声明信息重建：
     * path = 各声明共同的 pkg.ns；unit = 源文件名 */
    {
        const char *fpkg = NULL, *fns = NULL, *file = NULL;
        char pkg_fb[512], ns_fb[256];
        pkg_fb[0] = 0;
        ns_fb[0] = 0;
        for (const struct mc_node *n = root; n; n = n->next) {
            const char *p = NULL, *q = NULL;
            if (!file && n->src_file) file = n->src_file;
            if (n->kind == MCN_CLASS) { p = ((struct mc_class *)n)->decl_pkg; q = ((struct mc_class *)n)->decl_ns; }
            else if (n->kind == MCN_METHOD) { p = ((struct mc_member *)n)->decl_pkg; q = ((struct mc_member *)n)->decl_ns; }
            else if (n->kind == MCN_GLOBAL) { p = ((struct mc_global *)n)->decl_pkg; q = ((struct mc_global *)n)->decl_ns; }
            /* 注解声明也是库导出项（`ann` 行）：只含注解的库同样带 path/unit
             * （缺了会让 `--lib <pkg>.<ns>` 找不到、源码自动并入去重失效） */
            else if (n->kind == MCN_ANNOT_DECL) { p = ((struct mc_annot_decl *)n)->decl_pkg; q = ((struct mc_annot_decl *)n)->decl_ns; }
            else if (n->kind == MCN_PACKAGE) {
                if (!pkg_fb[0]) {
                    const struct mc_lexpath *lp = (const struct mc_lexpath *)n;
                    size_t off = 0;
                    for (int i = 0; i < lp->nsegs && off + 2 < sizeof pkg_fb; i++)
                        off += (size_t)snprintf(pkg_fb + off, sizeof pkg_fb - off, "%s%s",
                                                i ? "." : "", lp->segs[i]);
                }
                continue;
            }
            else if (n->kind == MCN_NAMESPACE || n->kind == MCN_LIBRARY) {
                /* 兜底材料：没有任何类/函数/注解声明时，用文件自己的 namespace 声明 */
                if (!ns_fb[0]) {
                    const char *nm = (n->kind == MCN_NAMESPACE)
                                   ? ((const struct mc_ident *)n)->name
                                   : (((const struct mc_lexpath *)n)->nsegs > 0
                                      ? ((const struct mc_lexpath *)n)->segs[0] : NULL);
                    if (nm) snprintf(ns_fb, sizeof ns_fb, "%s", nm);
                }
                continue;
            }
            else continue;
            if (q && !fns) { fns = q; fpkg = p; }
        }
        if (!fns && ns_fb[0]) {
            fns = ns_fb;
            if (!fpkg && pkg_fb[0]) fpkg = pkg_fb;
        }
        if (fns) snprintf(line, sizeof line, "path %s%s%s", fpkg ? fpkg : "", fpkg ? "." : "", fns);
        else snprintf(line, sizeof line, "path -");
        meta_emit_line(b, line);
        snprintf(line, sizeof line, "unit %s", file ? file : "-");
        meta_emit_line(b, line);
    }
    if (emitted_runtime_refs(b->s)) meta_emit_line(b, "dep runtime");
    /* 依赖清单（规范 15.4.4）：本库编译时用 `--lib` 引入的**其他库**的规范路径（按加载顺序），
     * 供导入方**传递解析** —— 应用只给 `--lib A`，编译器能顺着 A 的 dep 行把 B 也读进来
     * 只写**直接依赖**：传递依赖由各库自己的 dep 行递归解析（全量写会让消费方
     * 按依赖距离解析同名父类/接口时失去「直接/传递」的区分）
     * （`path` 行是库自己的身份；`dep` 是它依赖谁） */
    for (int li = 0; li < mc_lib_count(); li++) {
        const char *dp = mc_lib_path_of(li);
        if (!dp) continue;
        if (!mc_lib_is_direct(li)) continue;
        snprintf(line, sizeof line, "dep %s", dp);
        meta_emit_line(b, line);
    }

    /* 顶层函数（规范 15.4.4 符号表）：只导出有 namespace 的（文件局部成员在单元外不可见） */
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind != MCN_METHOD) continue;
        const struct mc_member *m = (const struct mc_member *)n;
        if (m->generics) continue;   /* 未特化骨架不导出（与泛型类同一口径） */
        if (m->is_extern && !m->is_builtin_asm) continue;  /* 外部声明非本库的定义 */
        if (!m->decl_ns) continue;
        meta_type_into(m->type, t1, sizeof t1);
        int npar = 0;
        for (const struct mc_node *q = m->params; q; q = q->next) npar++;
        snprintf(line, sizeof line, "%s %s %s %s %s %s %s %d",
                 m->is_builtin_asm ? "asmfn" : "fn",
                 m->symname ? m->symname : m->name, vis_name(m->access),
                 m->decl_pkg ? m->decl_pkg : "-", m->decl_ns, m->name, t1, npar);
        meta_emit_line(b, line);
        if (m->attr_section_name) {
            snprintf(line, sizeof line, "fsec %s %s",
                     m->symname ? m->symname : m->name, m->attr_section_name);
            meta_emit_line(b, line);
        }
        for (const struct mc_node *q = m->params; q; q = q->next) {
            meta_type_into(((const struct mc_param *)q)->type, t1, sizeof t1);
            /* 末尾 `v` 标记**可变参数**（`T... x`）：消费方据此按变参放宽实参计数，
             * 并在码生时打包数组；旧读取器只取第一个 token、忽略多余 token ⇒ 向后兼容 */
            snprintf(line, sizeof line, "  param %s%s", t1,
                     ((const struct mc_param *)q)->varargs ? " v" : "");
            meta_emit_line(b, line);
        }
    }

    /* 全局数据（ABI 3）：只导出有 namespace 的定义（文件局部导不出去，export 无 namespace 只进 exp） */
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind != MCN_GLOBAL) continue;
        const struct mc_global *g = (const struct mc_global *)n;
        if (g->is_extern || !g->name || !g->decl_ns) continue;
        meta_type_into_ro(g->type, t1, sizeof t1, 0);
        snprintf(line, sizeof line, "var %s %s %s %s %s %s %d %d %s %d",
                 g->symname ? g->symname : g->name, vis_name(g->access),
                 g->decl_pkg ? g->decl_pkg : "-", g->decl_ns, g->name, t1,
                 g->size, g->align,
                 g->attr_section ? g->attr_section : meta_section_name(g->section),
                 g->is_readonly ? 1 : 0);
        meta_emit_line(b, line);
    }

    /* 类 / 接口 / 抽象类 / 枚举（含泛型特化）：布局 + 字段 + 方法 + 虚表槽 */
    for (struct cg_class *cg = g_classes; cg; cg = cg->next) {
        struct mc_class *c = find_mc_class(cg_key(cg));   /* 身份键（同名类不取错） */
        if (!c) continue;
        if (!c->decl_ns) continue;                       /* 文件局部 → 不导出 */
        /* **泛型接口的特化实例不导出**：`List<T> implements Collection<T>` 会让
         * codegen 克隆出 `Collection$T` 这样的特化骨架；它没有实体（接口无方法体），
         * 写进元数据只会让导入方去解析一个不存在的类型 —— 报
         * `library '...list' metadata references type 'T' that cannot be resolved`
         * 泛型**声明**（`Collection`）已由 `gparams` 行导出，消费方按 `implements I<s32>`
         * 在本地特化，不需要别人的特化实例 */
        if (c->ckind == MCK_INTERFACE && c->name && strchr(c->name, '$')) continue;
        char kind[16];
        meta_class_kind(c, kind, sizeof kind);
        const char *sym = mc_key(c);
        int has_dtor = class_has_dtor(mc_key(c)) ? 1 : 0;
        /* 字段与方法（只列本类声明的；继承字段的偏移由父类记录 + 本类 fsize 推出） */
        int nfield = 0, nmeth = 0;
        for (const struct mc_node *m = c->members; m; m = m->next) {
            if (m->kind == MCN_FIELD) nfield++;
            else if (m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE ||
                     m->kind == MCN_CONSTRUCTOR || m->kind == MCN_DESTRUCTOR ||
                     m->kind == MCN_TRANSFORM || m->kind == MCN_FROM) nmeth++;
        }
        /* 枚举常量非字段/方法，但要在 nfield 里排除（prepare_enum 合成的 __value 字段已在成员里） */
        snprintf(line, sizeof line,
                 "cls %s %s %s %s %s %s %d %d %d %d %s %d %d",
                 sym, kind, vis_name(c->access), c->decl_pkg ? c->decl_pkg : "-", c->decl_ns,
                 c->name, cg->alloc_size, cg->fields_size, c->is_copy ? 1 : 0, has_dtor,
                 c->parent ? c->parent : "-", nfield, nmeth);
        meta_emit_line(b, line);
        if (cg->align != 8) {
            snprintf(line, sizeof line, "calign %s %d", sym, cg->align);
            meta_emit_line(b, line);
        }
        /* 泛型参数表：消费侧按 `implements I<s32>` 在本地特化，
         * 或判断 `Holder<s32>` 的实参个数与绑定，元数据只带布局/签名会让实例化退化成
         * 「找不到泛型参数表」
         *
         * 只给 interface 发射（`codegen.c` 原为 `c->ckind == MCK_INTERFACE`）时，
         * 库里导出的泛型**类**在消费侧 `want = 0`，连「写了几个实参」都无法核对：
         * ① 无实参 `Holder h;` 被静默接受（源码侧会报 requires type arguments）
         * ② 已预编译实例之外的实例化只能报 cannot instantiate ...（措辞也误导，见 sema）
         * 泛型类的参数表与接口的参数表语义相同（都只是**名字**，边界不进元数据），
         * 故统一发射；消费侧按 `want` 判定 arity，再按实例键找库里已预编译的实例 */
        if (c->generics) {
            size_t off = (size_t)snprintf(line, sizeof line, "gparams %s", sym);
            int npar = 0;
            for (const struct mc_node *p = c->generics->params; p && off + 2 < sizeof line; p = p->next) {
                const struct mc_param *pa = (const struct mc_param *)p;
                off += (size_t)snprintf(line + off, sizeof line - off, " %s", pa->name ? pa->name : "?");
                npar++;
            }
            meta_emit_line(b, line);
            (void)npar;
        }
        for (const struct mc_node *m = c->members; m; m = m->next) {
            if (m->kind == MCN_FIELD) {
                const struct mc_member *f = (const struct mc_member *)m;
                struct cg_field *cf = find_field(cg, f->name);
                meta_type_into(f->type, t1, sizeof t1);
                /* 末尾追加**成员级访问修饰符**（规范 6.2）：导入方要按它判定字段可见性，
                 * 外部类的成员一律退化成「无修饰符 = 同 package」而被误判 */
                snprintf(line, sizeof line, "fld %s %s %d %d %s %s", sym, f->name,
                         cf ? cf->offset : 0, cf ? cf->size : 0, t1, vis_name(f->access));
                meta_emit_line(b, line);
            } else if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static) {
                /* 静态方法（ABI 5 增量行 smth）：mth 行保持原语义（实例/构造/析构/转换）
                 * 字段：<cls> <name> <symbol> <ret> <n> <vis> <sig> [param…]
                 * 形参类型内联在同一行（旧读取器整行忽略，后续 param 行不挂到前一条方法） */
                const struct mc_member *mm = (const struct mc_member *)m;
                if (mm->generics) continue;
                char msym[1024];
                const char *msig = member_sig_text_of(m);
                member_sym_into(msym, sizeof msym, sym, mm->name, msig, 0);
                meta_type_into(mm->type, t1, sizeof t1);
                int npar = 0;
                for (const struct mc_node *q = mm->params; q; q = q->next) npar++;
                size_t off = (size_t)snprintf(line, sizeof line, "smth %s %s %s %s %d %s %s",
                                              sym, mm->name ? mm->name : "?", msym, t1, npar,
                                              vis_name(mm->access), msig ? msig : "-");
                for (const struct mc_node *q = mm->params; q; q = q->next) {
                    const struct mc_param *pa = (const struct mc_param *)q;
                    meta_type_into(pa->type, t1, sizeof t1);
                    if (off >= sizeof line - 1) break;
                    int w = snprintf(line + off, sizeof line - off, " %s%s",
                                     pa->varargs ? "..." : "", t1);
                    if (w < 0 || off + (size_t)w >= sizeof line) {
                        fprintf(stderr, "codegen error: metadata line too long for static method '%s.%s'\n",
                                c->name ? c->name : "?", mm->name ? mm->name : "?");
                        g_cg_error = 1;
                        break;
                    }
                    off += (size_t)w;
                }
                meta_emit_line(b, line);
            } else if (m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE) {
                if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->generics)
                    continue;   /* 泛型方法骨架不导出 */
                const char *mn = member_name_of(m);
                const struct mc_type *rt = member_type_of(m);
                const struct mc_node *params = (m->kind == MCN_OVERRIDE)
                    ? ((struct mc_override *)m)->params : ((struct mc_member *)m)->params;
                const char *msig = member_sig_text_of(m);   /* mth 第 9 字段 */
                /* 槽键（DESIGN §1.3）：METHOD → 方法名+签名；OVERRIDE → 接口方法名+签名 */
                char mkey[1024];
                if (!member_slot_key_into(mkey, sizeof mkey, m, c)) mkey[0] = '\0';
                int slot = find_vslot(cg, mkey);
                meta_type_into(rt, t1, sizeof t1);
                int npar = 0;
                for (const struct mc_node *q = params; q; q = q->next) npar++;
                /* 抽象方法（接口方法 / `abstract` 方法）**没有函数体** → 虚表槽是 0、也没有符号可调用，
                 * 元数据里标成 `-`（导入方会去引用一个不存在的符号） */
                int is_abs = (c->ckind == MCK_INTERFACE) ||
                             (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_abstract);
                char msym[1024];
                if (is_abs) snprintf(msym, sizeof msym, "-");
                else member_sym_into(msym, sizeof msym, sym, mn, msig, 0);
                /* 规范 7.5：override 与**接口方法**都隐式 public（导入方按元数据判定可见性） */
                enum mc_access macc = (m->kind == MCN_OVERRIDE || c->ckind == MCK_INTERFACE)
                    ? MA_PUBLIC : ((const struct mc_member *)m)->access;
                snprintf(line, sizeof line, "mth %s %s %s %d %s %s %d %s %s",
                         sym, is_abs ? "abstract" : "method", mn, slot, msym, t1, npar,
                         vis_name(macc), msig ? msig : "-");
                meta_emit_line(b, line);
                for (const struct mc_node *q = params; q; q = q->next) {
                    meta_type_into(((const struct mc_param *)q)->type, t1, sizeof t1);
                    snprintf(line, sizeof line, "  param %s%s", t1,
                             ((const struct mc_param *)q)->varargs ? " v" : "");
                    meta_emit_line(b, line);
                }
            } else if (m->kind == MCN_CONSTRUCTOR || m->kind == MCN_DESTRUCTOR) {
                const struct mc_member *mm = (const struct mc_member *)m;
                int is_ctor = (m->kind == MCN_CONSTRUCTOR);
                int npar = 0;
                for (const struct mc_node *q = mm->params; q; q = q->next) npar++;
                /* 构造器可重载（同类多条 ctor 行），符号带签名（DESIGN §1.2/§5） */
                char msym[1024];
                if (is_ctor) ctor_emit_sym_into(msym, sizeof msym, sym, m);
                else snprintf(msym, sizeof msym, "%s_dtor", sym);
                snprintf(line, sizeof line, "mth %s %s %s -1 %s void %d %s %s",
                         sym, is_ctor ? "ctor" : "dtor", is_ctor ? c->name : "~", msym,
                         npar, vis_name(mm->access),
                         (is_ctor && ctor_sig_text(mm)) ? ctor_sig_text(mm) : "-");
                meta_emit_line(b, line);
                for (const struct mc_node *q = mm->params; q; q = q->next) {
                    meta_type_into(((struct mc_param *)q)->type, t1, sizeof t1);
                    snprintf(line, sizeof line, "  param %s", t1);
                    meta_emit_line(b, line);
                }
            } else if (m->kind == MCN_TRANSFORM || m->kind == MCN_FROM) {
                const struct mc_member *mm = (const struct mc_member *)m;
                int is_tr = (m->kind == MCN_TRANSFORM);
                meta_type_into(mm->type, t1, sizeof t1);
                meta_type_into(class_name_type(mc_key(c)), t2, sizeof t2);
                {
                    char csymbuf[400];
                    /* 两者的 `mm->type` 都是「与外部类型那一端」：transform 是目标类型、
                     * from 是来源类型（from 的返回类型才是本类，不参与符号后缀） */
                    conv_symbol_into(csymbuf, sizeof csymbuf, sym, is_tr, mm->type);
                    snprintf(line, sizeof line, "mth %s %s %s -1 %s %s %d %s -",
                             sym, is_tr ? "transform" : "from", is_tr ? "__transform" : "__from",
                             csymbuf, is_tr ? t1 : t2, is_tr ? 0 : 1, vis_name(mm->access));
                }
                meta_emit_line(b, line);
                if (!is_tr) {
                    snprintf(line, sizeof line, "  param %s", t1);
                    meta_emit_line(b, line);
                }
            } else if (m->kind == MCN_ENUM_CONST) {
                const struct mc_enum_const *ec = (const struct mc_enum_const *)m;
                snprintf(line, sizeof line, "enumc %s %s %lld", sym, ec->name, ec->ival);
                meta_emit_line(b, line);
            }
        }
        /* 虚表符号是**导出的全局符号**（`<类的发射符号名>$VT`），导入方才能：
         *  `new` 库里的类时设置虚表指针、`__exc_matches` 跨单元比对、方法槽间接调用 */
        /* implements 清单（规范 15.4.4 类型表）：导入方据此做**跨库 is-a 判定** ——
         * 例如把库里的类实例绑定到库导出的接口引用（`Value& v = c;`）
         * 只记解析得出的接口符号；抽象/实现关系与 vtable 一致 */
        {
            char *ikeys[MC_MAX_IFACE_CLOSURE];
            int nik = 0;
            iface_closure_collect(c, ikeys, &nik, 0);
            for (int ii = 0; ii < nik; ii++) {
                /* 泛型接口的实现关系记**泛型声明**，不记特化实例
                 *
                 * `iface_closure_collect` 对带泛型实参的接口返回特化符号（如
                 * `...$collection$Collection$T`），但**本库只发射了泛型声明**
                 * （`Collection`）—— 特化实例只在使用方按需克隆，不写进 `cls` 表
                 * 于是导入方看到 `impl List ...Collection$T` 却找不到该类型 ⇒
                 * `library '...list' metadata references type 'T' that cannot be resolved`
                 * 归一：名字里带 `$` 且对应的泛型声明存在时，改记泛型声明名 */
                const char *ikey = ikeys[ii];
                if (ikey && strchr(ikey, '$')) {
                    size_t base_len = strlen(ikey);
                    while (base_len > 0) {
                        size_t cut = 0;
                        for (size_t k = base_len; k > 0; k--) {
                            if (ikey[k - 1] == '$') { cut = k - 1; break; }
                        }
                        if (cut == 0) break;
                        char cand[512];
                        if (cut >= sizeof cand) break;
                        memcpy(cand, ikey, cut);
                        cand[cut] = '\0';
                        if (find_mc_class(cand)) { ikey = cand; break; }
                        base_len = cut;
                    }
                }
                snprintf(line, sizeof line, "impl %s %s", sym, ikey);
                meta_emit_line(b, line);
            }
            iface_closure_free(ikeys, nik);
        }
        snprintf(line, sizeof line, "vtb %s %s %d %s", sym, vt_sym(mc_key(c)), g_gmethod_count,
                 drop_sym(mc_key(c)) ? drop_sym(mc_key(c)) : "-");
        meta_emit_line(b, line);
    }

    /* 注解声明（规范 15.1 / 15.4.4）：跨单元 `@Name(...)` 需解析到声明与参数，
     * 应用只能报 unknown annotation；只导出有 namespace 的（文件局部的导不出去） */
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind != MCN_ANNOT_DECL) continue;
        const struct mc_annot_decl *ad = (const struct mc_annot_decl *)n;
        if (!ad->name || !ad->decl_ns) continue;
        int np = 0;
        for (const struct mc_node *q = ad->params; q; q = q->next) np++;
        snprintf(line, sizeof line, "ann %s %s %s %s %d", vis_name(ad->access),
                 ad->decl_pkg ? ad->decl_pkg : "-", ad->decl_ns, ad->name, np);
        meta_emit_line(b, line);
        for (const struct mc_node *q = ad->params; q; q = q->next) {
            const struct mc_param *pa = (const struct mc_param *)q;   /* 注解参数是 mc_param（同形参） */
            meta_type_into(pa->type, t1, sizeof t1);
            /* 第 4 项只记**有没有**默认值：用户注解是纯元数据（不展开取值），
             * 使用点只需要知道「省略这个参数是否合法」 */
            snprintf(line, sizeof line, "  aparam %s %s %d", pa->name ? pa->name : "-", t1,
                     pa->default_value ? 1 : 0);
            meta_emit_line(b, line);
        }
        /* 父注解链（规范 15.1.1：`extends` 继承父注解的全部参数）——父注解本身也在本库里，
         * 各自有 ann/aparam 行，读取方据此把继承参数一起算进来 */
        for (int ei = 0; ei < ad->nextends; ei++) {
            if (!ad->extends[ei]) continue;
            snprintf(line, sizeof line, "  aext %s", ad->extends[ei]);
            meta_emit_line(b, line);
        }
    }

    /* exp（ABI 3）：对外符号清单（export 函数与数据，含无 namespace 的 export） */
    {
        struct meta_sym *exp = NULL; int nexp = 0, capexp = 0;
        for (const struct mc_node *n = root; n; n = n->next) {
            if (n->kind == MCN_METHOD) {
                const struct mc_member *m = (const struct mc_member *)n;
                if (m->is_export && !m->is_extern && !m->is_builtin_asm && m->name)
                    meta_sym_add(&exp, &nexp, &capexp, "fn", m->symname ? m->symname : m->name, m->name);
            } else if (n->kind == MCN_GLOBAL) {
                const struct mc_global *g = (const struct mc_global *)n;
                if (g->is_export && !g->is_extern && g->name)
                    meta_sym_add(&exp, &nexp, &capexp, "var", g->symname ? g->symname : g->name, g->name);
            }
        }
        if (nexp > 1) qsort(exp, (size_t)nexp, sizeof *exp, meta_sym_cmp);
        for (int i = 0; i < nexp; i++) {
            snprintf(line, sizeof line, "exp %s %s %s", exp[i].kind, exp[i].sym, exp[i].name ? exp[i].name : "-");
            meta_emit_line(b, line);
        }
        free(exp);
    }

    /* ext（ABI 3）：单元级引用的外部门符号清单（extern 声明与已加载库符号，按生成文本引用判定） */
    {
        struct meta_sym *ext = NULL; int next = 0, capext = 0;
        for (const struct mc_node *n = root; n; n = n->next) {
            if (n->kind == MCN_METHOD) {
                const struct mc_member *m = (const struct mc_member *)n;
                if (!m->is_extern || m->is_builtin_asm) continue;
                const char *sym = m->symname ? m->symname : m->name;
                if (sym && text_refs_symbol(b->s, sym)) meta_sym_add(&ext, &next, &capext, "fn", sym, NULL);
            } else if (n->kind == MCN_GLOBAL) {
                const struct mc_global *g = (const struct mc_global *)n;
                if (!g->is_extern) continue;
                const char *sym = g->symname ? g->symname : g->name;
                if (sym && text_refs_symbol(b->s, sym)) meta_sym_add(&ext, &next, &capext, "var", sym, NULL);
            }
        }
        for (int li = 0; li < mc_lib_count(); li++) {
            for (const struct mc_node *n = mc_lib_decls_of(li); n; n = n->next) {
                if (n->kind == MCN_METHOD) {
                    const struct mc_member *m = (const struct mc_member *)n;
                    if (m->is_builtin_asm) continue;
                    const char *sym = m->symname ? m->symname : NULL;
                    if (sym && text_refs_symbol(b->s, sym)) meta_sym_add(&ext, &next, &capext, "fn", sym, NULL);
                } else if (n->kind == MCN_GLOBAL) {
                    const struct mc_global *g = (const struct mc_global *)n;
                    const char *sym = g->symname ? g->symname : NULL;
                    if (sym && text_refs_symbol(b->s, sym)) meta_sym_add(&ext, &next, &capext, "var", sym, NULL);
                } else if (n->kind == MCN_CLASS) {
                    const struct mc_class *c = (const struct mc_class *)n;
                    for (const struct mc_node *mnode = c->members; mnode; mnode = mnode->next) {
                        if (mnode->kind != MCN_METHOD && mnode->kind != MCN_CONSTRUCTOR &&
                            mnode->kind != MCN_DESTRUCTOR && mnode->kind != MCN_TRANSFORM &&
                            mnode->kind != MCN_FROM && mnode->kind != MCN_OVERRIDE) continue;
                        const struct mc_member *mm = (const struct mc_member *)mnode;
                        const char *sym = mm->symname ? mm->symname : NULL;
                        if (sym && text_refs_symbol(b->s, sym)) meta_sym_add(&ext, &next, &capext, "fn", sym, NULL);
                    }
                }
            }
        }
        if (next > 1) qsort(ext, (size_t)next, sizeof *ext, meta_sym_cmp);
        for (int i = 0; i < next; i++) {
            snprintf(line, sizeof line, "ext %s %s", ext[i].kind, ext[i].sym);
            meta_emit_line(b, line);
        }
        free(ext);
    }
}

/* P0：程序单元里**泛型声明类的非特化骨架**
 * （方法体 / `$VT` / `$drop`）是死代码 —— 语言层无法使用未特化泛型类，特化实例各自有完整副本
 * 骨架在 `--elf`/`--emit` 产物里 0 引用，却占 .text 的 5%–23%（见设计文档）
 * 库单元（`--obj`/`--shared`）保持原样发射（元数据/导出符号不变，避免跨单元 ABI 变化）
 * 泛型**接口**不在此列（无方法体，其虚表参与 is-a 判定） */
static int cg_skip_generic_skeleton(const struct mc_class *c)
{
    return !g_library_mode && c && c->generics && c->ckind != MCK_INTERFACE;
}

/* 生成整个程序 */
static void gen_program(struct buf *b, const struct mc_node *root)
{
    braw(b, ".intel_syntax noprefix\n");
    emit_dbg_file_table(b, root);
    if (!g_library_mode) {
        braw(b, ".global _start\n");
        braw(b, "_start:\n");
        /* 主线程状态块装进 r14：之后所有帧链访问都是 `[r14 + 偏移]`，
         * 线程之间天然隔离；r14 是 callee-saved 且码生代码从不改它（全文 grep 为 0 处），
         * 所以跨调用一直有效；新线程由创建方在入口把自己的块首装进 r14 即可 */
        braw(b, "    lea r14, [rip + __tstate_main]\n");
        if (target_windows()) {
            /* PE 入口：加载器不压 argc/argv/envp；命令行与环境块由 __win_init 经
             * GetCommandLineW / GetEnvironmentStringsW 取来、转 UTF-8 后填 __argv_ptrs / __envp
             * 入口栈按 Win64 约定进入；先对齐到 16 字节（`call __win_init` 与 `call main`
             * 之后即满足内部 SysV 约定：被调函数入口 rsp % 16 == 8） */
            braw(b, "    and rsp, -16\n");
            braw(b, "    call __win_init\n");
        } else if (target_tenon()) {
            /* Tenon 的 ELF 加载器（kernel/elf/elf.c）只设置 rip=e_entry 与
             * rsp=USER_STACK 顶-8，**不压 argc/argv/envp**（用户程序没有命令行参数）
             * 读 [rsp] 会拿到未映射/零页的垃圾 → 宿主的栈布局假设不成立 */
            braw(b, "    xor eax, eax\n");
            braw(b, "    mov [rip + __envp], rax\n");   /* 没有环境变量 */
        } else {
            /* 记录 envp（`sys::getenv` 用）：[rsp]=argc，argv 后紧跟 envp ⇒ envp = rsp + 16 + 8*argc */
            braw(b, "    mov rax, [rsp]\n");
            braw(b, "    lea rax, [rsp + rax*8 + 16]\n");
            braw(b, "    mov [rip + __envp], rax\n");
        }
        if (g_has_enum_data) braw(b, "    call __enum_init\n");   /* 本单元关联数据常量单例的初始化 */
        /* 已加载库导出的枚举关联数据初始化（元数据 `eninit` 行）：库内单例由库对象定义，
         * 初始化函数由**可执行单元**在入口调用（库没有 `_start`） */
        for (int li = 0; li < mc_lib_count(); li++) {
            const char *es = mc_lib_enum_init_sym(li);
            if (es && es[0]) bfmt(b, "    call %s\n", es);
        }
        /* Linux 进程入口的栈顶是 argc，紧跟 argv[0..] 与 NULL 终止项；`main(char** args)` 收 argv
         * 放在 __enum_init 之后（调用会破坏 rdi）
         * Windows：argv 由 __win_init 填进 __argv_ptrs（UTF-8、NULL 结尾）
         * Tenon：没有 argv ⇒ 传 null */
        if (target_windows()) braw(b, "    lea rdi, [rip + __argv_ptrs]\n");
        else if (target_tenon()) braw(b, "    xor edi, edi\n");
        else braw(b, "    lea rdi, [rsp + 8]\n");
        bfmt(b, "    call %s\n", entry_sym(root));   /* 入口：`main` 的限定符号名（main 若在命名空间里也要调对） */
        braw(b, "    push rax\n");                  /* 退出码先存栈：flush 会破坏 rax */
        braw(b, "    call __sys_flush\n");
        braw(b, "    pop rax\n");
        /* `void main()` 也被接受（docs/03 §3.7）：`call main` 后 eax 未初始化
         * 时，`--elf` 把 `hlt` 换成 exit 系统调用 ⇒ void main 的退出码未定义
         * 这里显式清零：入口返回 void 时退出码约定为 **0** */
        int entry_void = 0;
        for (const struct mc_node *en = root; en; en = en->next)
            if (en->kind == MCN_METHOD && ((const struct mc_member *)en)->name &&
                strcmp(((const struct mc_member *)en)->name, "main") == 0 &&
                ((const struct mc_member *)en)->type &&
                ((const struct mc_member *)en)->type->name &&
                strcmp(((const struct mc_member *)en)->type->name, "void") == 0) {
                entry_void = 1;
                break;
            }
        if (entry_void) braw(b, "    xor eax, eax\n");  /* void main：退出码约定为 0 */
        if (g_check_leaks && (target_tenon() || target_windows())) {
            /* Tenon / Windows：泄漏报告只打一条静态消息后以 140 结束 */
            braw(b, "    mov rcx, [rip + __live_blocks]\n");
            braw(b, "    test rcx, rcx\n");
            braw(b, "    jz .Lno_leak\n");
            rt_write_err(b, ".LRTERR_LEAK_PROMPT", RT_MSG_LEAK);
            emit_exit_code(b, "140");
            braw(b, ".Lno_leak:\n");
        } else if (g_check_leaks) {
            braw(b, "    mov rcx, [rip + __live_blocks]\n");
            braw(b, "    test rcx, rcx\n");
            braw(b, "    jz .Lno_leak\n");
            /* 把泄漏块数转成十进制写入栈缓冲（16 字节足够覆盖 2^64） */
            braw(b, "    sub rsp, 32\n");
            braw(b, "    lea rdi, [rsp + 16]\n");
            braw(b, "    mov rax, rcx\n");
            braw(b, "    mov r8, 10\n");
            braw(b, ".Lleak_digits:\n");
            braw(b, "    xor rdx, rdx\n");
            braw(b, "    div r8\n");
            braw(b, "    add edx, 48\n");
            braw(b, "    sub rdi, 1\n");
            braw(b, "    mov [rdi], dl\n");
            braw(b, "    test rax, rax\n");
            braw(b, "    jnz .Lleak_digits\n");
            braw(b, "    mov r10, rdi\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    lea rsi, [rip + .LRTERR_LEAK_PROMPT]\n");
            braw(b, "    mov edx, 45\n");
            braw(b, "    syscall\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    mov rsi, r10\n");
            braw(b, "    lea rdx, [rsp + 16]\n");
            braw(b, "    sub rdx, rsi\n");
            braw(b, "    syscall\n");
            braw(b, "    mov eax, 1\n    mov edi, 2\n");
            braw(b, "    lea rsi, [rip + .LRTERR_LEAK_TAIL]\n");
            braw(b, "    mov edx, 10\n");
            braw(b, "    syscall\n");
            braw(b, "    add rsp, 32\n");
            emit_exit_code(b, "140");
            braw(b, ".Lno_leak:\n");
        }
        if (target_tenon() || target_windows())
            emit_exit_code(b, "eax");                       /* Tenon / Windows：main 的返回值就是退出码 */
        else braw(b, "    hlt\n");                          /* 宿主：halt（外层会把 hlt 换成 exit） */
    }
    /* 枚举关联数据常量：启动时用编译期常量实参调用枚举构造器，把数据写进单例字段
     * （单例本体在 .data；构造器负责 this.field = 实参 的映射，无需在此重复字段布局知识） */
    if (g_has_enum_data) {
        char initsym[900];
        if (g_library_mode) lib_enum_init_symbol(g_root, initsym, sizeof initsym);
        else snprintf(initsym, sizeof initsym, "__enum_init");
        bfmt(b, ".global %s\n", initsym);
        bfmt(b, "%s:\n", initsym);
        braw(b, "    push rbp\n    mov rbp, rsp\n");
        for (const struct mc_node *n = g_root; n; n = n->next) {
            if (n->kind != MCN_CLASS) continue;
            struct mc_class *c = (struct mc_class *)n;
            if (c->ckind != MCK_ENUM) continue;
            /* 枚举至多一个构造器（sema 已校验）；符号带该构造器的签名 */
            const struct mc_node *ect = NULL;
            for (const struct mc_node *mm = c->members; mm; mm = mm->next)
                if (mm->kind == MCN_CONSTRUCTOR) { ect = mm; break; }
            if (!ect) continue;
            for (const struct mc_node *mm = c->members; mm; mm = mm->next) {
                if (mm->kind != MCN_ENUM_CONST) continue;
                struct mc_enum_const *ec = (struct mc_enum_const *)mm;
                if (!ec->is_data) continue;
                int nargs = 0;
                const struct mc_node *args[MC_MAX_ARGS];
                for (struct mc_node *q = ec->value; q && nargs < MC_MAX_ARGS; q = q->next) args[nargs++] = q;
                for (int k = nargs - 1; k >= 0; k--) {
                    const struct mc_node *a = args[k];
                    if (a->kind == MCN_FLOAT_LIT) {
                        int lc = add_fconst(((struct mc_float_lit *)a)->value);
                        bfmt(b, "    movsd xmm0, [.LC%d]\n", lc);
                        braw(b, "    sub rsp, 8\n    movsd [rsp], xmm0\n");
                    } else if (a->kind == MCN_STRING_LIT) {
                        int lc2 = add_sconst(((struct mc_str_lit *)a)->text);
                        bfmt(b, "    lea rax, [.LS%d]\n", lc2);
                        braw(b, "    push rax\n");
                    } else {
                        long long v = 0;
                        if (a->kind == MCN_INT_LIT) v = ((struct mc_int_lit *)a)->value;
                        else if (a->kind == MCN_CHAR_LIT) v = char_lit_value(((struct mc_str_lit *)a)->text);
                        else if (a->kind == MCN_BOOL_LIT) v = strcmp(((struct mc_ident *)a)->name, "true") == 0;
                        else if (a->kind == MCN_NULL_LIT) v = 0;
                        else if (a->kind == MCN_UNARY && ((struct mc_unary *)a)->op == OP_MINUS) {
                            struct mc_node *op = ((struct mc_unary *)a)->operand;
                            v = (op->kind == MCN_INT_LIT) ? -((struct mc_int_lit *)op)->value : 0;
                        }
                        bfmt(b, "    mov eax, %lld\n", v);
                        braw(b, "    push rax\n");
                    }
                }
                /* 弹出实参：rdi 留给 this，故整数实参从 rsi 起（与普通方法调用一致） */
                int ireg2 = 1, xreg2 = 0;
                const char *iregs[6] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
                const char *xregs[8] = {"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7"};
                for (int k = 0; k < nargs; k++) {
                    if (args[k]->kind == MCN_FLOAT_LIT) {
                        if (xreg2 < 8) bfmt(b, "    movsd %s, [rsp]\n    add rsp, 8\n", xregs[xreg2++]);
                    } else if (ireg2 < 6) {
                        bfmt(b, "    pop %s\n", iregs[ireg2++]);
                    }
                }
                bfmt(b, "    lea rdi, [.LEN_%s_%s]\n", csym(mc_key(c)), ec->name);   /* this = 单例 */
                emit_ctor_call_sym(b, csym(mc_key(c)), ect);
            }
        }
        braw(b, "    leave\n    ret\n");
    }

    /* 运行时（堆/异常/越界助手）：库单元不发射，见 g_library_mode */
    if (!g_library_mode) emit_runtime(b);

    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind == MCN_METHOD) {
            /* 泛型函数骨架：死代码，不发射（调用点各自发实例） */
            if (((struct mc_member *)n)->generics) continue;
            if (((struct mc_member *)n)->is_builtin_asm) continue;   /* 编译器内建：不发射定义 */
            if (((struct mc_member *)n)->is_extern) continue;   /* extern 无定义 */
            g_cur_src_file = n->src_file;
            const char *fsec = ((struct mc_member *)n)->attr_section_name;
            if (fsec) bfmt(b, ".section %s,\"ax\",@progbits\n", fsec);
            gen_func(b, (struct mc_member *)n, 0, NULL);
            if (fsec) braw(b, ".section .text\n");
        } else if (n->kind == MCN_CLASS) {
            struct mc_class *c = (struct mc_class *)n;
            if (c->base.src_file) g_cur_src_file = c->base.src_file;
            if (cg_skip_generic_skeleton(c)) continue;   /* 泛型非特化骨架：死代码，不发射 */
            for (const struct mc_node *m = c->members; m; m = m->next) {
                if (m->kind == MCN_METHOD && ((struct mc_member *)m)->generics)
                    continue;   /* 泛型方法骨架：不发射，实例在成员链里 */
                if (m->kind == MCN_METHOD && ((struct mc_member *)m)->is_static)
                    gen_func(b, (struct mc_member *)m, 0, mc_key(c));   /* 静态方法：无隐藏 this */
                else if (m->kind == MCN_METHOD && !((struct mc_member *)m)->is_abstract)
                    gen_func(b, (struct mc_member *)m, 1, mc_key(c));
                else if (m->kind == MCN_CONSTRUCTOR)
                    gen_func(b, (struct mc_member *)m, 1, mc_key(c));
                else if (m->kind == MCN_DESTRUCTOR)
                    gen_func(b, (struct mc_member *)m, 1, mc_key(c));
                else if (m->kind == MCN_OVERRIDE) {
                    struct mc_override *ov = (struct mc_override *)m;
                    struct mc_member tmp = {0};
                    tmp.base.kind = MCN_METHOD;
                    tmp.name = ov->name;
                    tmp.params = ov->params;
                    tmp.body = ov->body;
                    tmp.sig_text = ov->sig_text;   /* 符号/槽键带签名 */
                    tmp.uses_volatile = ov->uses_volatile;
                    gen_func(b, &tmp, 1, mc_key(c));
                }
                else if (m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
                    gen_conv_member(b, (struct mc_member *)m, mc_key(c));
                else if (m->kind == MCN_ITERATION)
                    gen_iteration_member(b, (struct mc_member *)m, mc_key(c));
            }
        }
    }
    /* 特化类的方法 */
    for (struct mc_class *c = g_specialized; c; c = (struct mc_class *)c->base.next) {
        for (const struct mc_node *m = c->members; m; m = m->next) {
            if (m->kind == MCN_METHOD && ((struct mc_member *)m)->generics)
                continue;   /* 泛型方法骨架：不发射 */
            if (m->kind == MCN_METHOD && ((struct mc_member *)m)->is_static)
                gen_func(b, (struct mc_member *)m, 0, mc_key(c));
            else if (m->kind == MCN_METHOD && !((struct mc_member *)m)->is_abstract)
                gen_func(b, (struct mc_member *)m, 1, mc_key(c));
            else if (m->kind == MCN_CONSTRUCTOR)
                gen_func(b, (struct mc_member *)m, 1, mc_key(c));
            else if (m->kind == MCN_DESTRUCTOR)
                gen_func(b, (struct mc_member *)m, 1, mc_key(c));
            else if (m->kind == MCN_OVERRIDE) {
                struct mc_override *ov = (struct mc_override *)m;
                struct mc_member tmp = {0};
                tmp.base.kind = MCN_METHOD;
                tmp.name = ov->name;
                tmp.params = ov->params;
                tmp.body = ov->body;
                tmp.sig_text = ov->sig_text;   /* 符号/槽键带签名 */
                gen_func(b, &tmp, 1, mc_key(c));
            }
            else if (m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
                gen_conv_member(b, (struct mc_member *)m, mc_key(c));
            else if (m->kind == MCN_ITERATION)
                gen_iteration_member(b, (struct mc_member *)m, mc_key(c));
        }
    }

    /* asm()/asmVoid() 的合成裸汇编函数：每个调用点一段，标记交优化/ICF 整段跳过 */
    for (struct cg_asm_builtin *ab = g_asm_builtins; ab; ab = ab->next) {
        braw(b, ".section .text\n");
        bfmt(b, "%s:\n", ab->sym);
        braw(b, "# MORTISE_ASM_BEGIN\n");
        if (ab->code && ab->code[0]) {
            size_t bl = strlen(ab->code);
            braw(b, ab->code);
            if (bl && ab->code[bl - 1] != '\n') braw(b, "\n");
        }
        braw(b, "# MORTISE_ASM_END\n");
    }

    /* 浮点常量池 */
    if (g_fconsts) {
        braw(b, ".section .rodata\n");
        for (struct cg_fconst *c = g_fconsts; c; c = c->next)
            /* 用 17 位有效数字（%.17g）：`%g` 只有 6 位，会把 1.099511627776e12
             * 写成 1.09951e+12 → 浮点字面量静默丢精度 */
            bfmt(b, ".LC%d:\n    .double %.17g\n", c->label, c->val);
    }

    /* 枚举常量单例（规范 7.4）：每个常量一个静态对象，布局与类实例一致
     * （[0]=虚表指针、字段……、末尾一个拥有字段掩码字）；取值放在合成字段 `__value` 里，
     * 于是 `s32 x = Color.Red;` 通过枚举的合成 `transform s32` 读 `this.__value` 即可
     * 这些对象常驻 .data，**不**由任何变量拥有（见 class_is_enum / type_is_owned_cls） */
    if (g_has_enums) {
        braw(b, ".section .data\n");
        for (struct cg_class *c = g_classes; c; c = c->next) {
            if (!class_is_enum(cg_key(c))) continue;
            struct mc_class *mc = find_mc_class(cg_key(c));
            struct cg_field *vf = c->fields ? find_field(c, "__value") : NULL;
            for (const struct mc_node *mm = mc ? mc->members : NULL; mm; mm = mm->next) {
                if (mm->kind != MCN_ENUM_CONST) continue;
                struct mc_enum_const *ec = (struct mc_enum_const *)mm;
                /* 导出枚举：额外发**全局符号** `<枚举>$<常量>`（指向同一地址），供其它
                 * 单元引用；`.LEN_*` 本地标签仍保留给本单元与调试用 */
                if (!c->filelocal) bfmt(b, ".global %s$%s\n", csym(cg_key(c)), ec->name);
                if (!c->filelocal) bfmt(b, "%s$%s:\n", csym(cg_key(c)), ec->name);
                bfmt(b, ".LEN_%s_%s:\n", csym(cg_key(c)), ec->name);
                bfmt(b, "    .quad %s\n", vt_sym(cg_key(c)));
                for (int off = 8; off < c->fields_size; off += 8) {
                    /* `__value`（序号）对**所有**常量都写：关联数据常量的其余字段留 0，
                     * 由 `__enum_init` 在启动时调构造器填入；构造器不碰 __value，故镜像值保留
                     * （关联数据常量不写时 __value 恒为 0） */
                    if (vf && off == vf->offset) bfmt(b, "    .quad %lld\n", ec->ival);
                    /* 普通枚举没有 `__value` 字段（vf 为 NULL）→ 值固定在 [8]：
                     * 让存储/单例**携带 ival**，比较时才能按整数取值（特性 316 的局限） */
                    else if (!vf && off == 8) bfmt(b, "    .quad %lld\n", ec->ival);
                    else braw(b, "    .quad 0\n");
                }
                for (int off = c->fields_size; off < c->alloc_size; off += 8) braw(b, "    .quad 0\n");
            }
        }
    }

    /* 字符串常量池；每个字符串前面放一个「元素个数」头（不含结尾 '\0'），
     * 于是字符串视图与 `new T[...]` 数组**表示一致**：长度在 [base-8]，
     * `foreach (char c in text)` / 数组字段 / 数组形参都能读到长度
     * 标签在头之后（`.LS%d` 指向字节数据），故 `[.LS-8]` 即长度 */
    if (g_sconsts) {
        braw(b, ".section .rodata\n");
        for (struct cg_sconst *c = g_sconsts; c; c = c->next) {
            bfmt(b, "    .quad %d\n", c->len);
            bfmt(b, ".LS%d:\n", c->label);
            for (int i = 0; i <= c->len; i++)   /* 含结尾 '\0' */
                bfmt(b, "    .byte %d\n", (unsigned char)c->data[i]);
        }
    }

    /* 虚表：布局 [0]=父类虚表指针（0=无） [8]=implements 接口虚表列表指针（0=无，指向独立的
     * `<类>$IMPL` 列表） [16..]=方法槽 i 位于 [vt + (i+2)*8]
     *
     * **implements 列表单独一个指针**：列表紧跟在方法槽之后时，运行期
     * `__exc_matches` 用编译期的 `8 + g_gmethod_count*8` 算起点 —— 那是**每个编译单元各自**的
     * 槽位数，跨单元（规范 15.4 阶段 2：应用 catch 库里的异常类/接口）会算错并越界读
     * 改成指针后 is-a 判定与槽位数无关，库与应用产出的虚表可以互相消费
     * 接口也需要符号（`catch (Iface e)` 要比对），故一并发射（接口不实例化，方法槽全 0） */
    braw(b, ".section .data\n");   /* 虚表是数据：显式设段（不依赖前一个块留下的段状态） */
    for (struct cg_class *c = g_classes; c; c = c->next) {
        struct mc_class *ac = find_mc_class(cg_key(c));
        if (cg_skip_generic_skeleton(ac)) continue;   /* 骨架虚表随骨架方法一起跳过（槽不引用未定义符号） */
        if (!c->filelocal) emit_global(b, c->weak, vt_sym(cg_key(c)));
        bfmt(b, "%s:\n", vt_sym(cg_key(c)));
        const char *pkey = ac ? mc_parent_key(ac) : NULL;
        if (pkey && find_class(pkey))
            bfmt(b, "    .quad %s\n", vt_sym(pkey));
        else
            braw(b, "    .quad 0\n");
        /* [8] implements 列表指针：有接口才发（列表本体在方法槽之后单独发射）
         * 列表是**传递闭包**（含祖先接口），运行期 is-a 判定才能命中接口继承链 */
        char *ikeys[MC_MAX_IFACE_CLOSURE];
        int nik = 0;
        if (ac) iface_closure_collect(ac, ikeys, &nik, 0);
        int has_impl = nik > 0;
        if (has_impl) bfmt(b, "    .quad %s$IMPL\n", csym(cg_key(c)));
        else braw(b, "    .quad 0\n");
        for (int slot = 0; slot < g_gmethod_count; slot++) {
            const char *mn = c->is_interface ? NULL : vmethod_name(c, slot);
            const char *dc = c->is_interface ? NULL : vmethod_def(c, slot);
            const char *mi = c->is_interface ? NULL : vmethod_impl(c, slot);
            const char *isig = c->is_interface ? NULL : vmethod_impl_sig(c, slot);
            /* 槽内符号 = <实现类>_<实现名><实现签名>（DESIGN §4.2） */
            if (mn && dc && mi) {
                char vsym[1024];
                member_sym_into(vsym, sizeof vsym, csym(dc), mi, isig, 0);
                bfmt(b, "    .quad %s\n", vsym);
            } else {
                braw(b, "    .quad 0\n");
            }
        }
        if (has_impl) {
            if (!c->filelocal) { char impl_sym[512]; snprintf(impl_sym, sizeof impl_sym, "%s$IMPL", csym(cg_key(c))); emit_global(b, c->weak, impl_sym); }
            bfmt(b, "%s$IMPL:\n", csym(cg_key(c)));
            for (int ii = 0; ii < nik; ii++) bfmt(b, "    .quad %s\n", vt_sym(ikeys[ii]));
            braw(b, "    .quad 0\n");
        }
        iface_closure_free(ikeys, nik);
    }

    /* 每个类的**动态 drop** 函数（代码段）：释放拥有字段时按对象自带指针动态分派，
     * 静态类型是基类/接口也能释放到具体类的字段，且运行期递归
     * 泛型非特化骨架的 drop 同样跳过（P0；与骨架方法/虚表一致） */
    braw(b, ".section .text\n");
    for (struct cg_class *c = g_classes; c; c = c->next)
        if (!cg_skip_generic_skeleton(find_mc_class(cg_key(c)))) emit_class_drop(b, c);
    for (struct cg_class *c = g_classes; c; c = c->next)
        if (!cg_skip_generic_skeleton(find_mc_class(cg_key(c)))) emit_class_partial(b, c);
    for (struct cg_class *c = g_ext_classes; c; c = c->next) emit_class_partial(b, c);

    /* 全局数据定义：段/大小/对齐在发射前确定（元数据 var 行读取这些字段） */
    emit_global_defs(b, root);

    /* `.mortise` 元数据段（规范 15.4.4）：只在库单元发射（可执行文件不需要导出元数据）
     * 放在最后：它切换段到 .mortise，后面没有其它发射 */
    if (g_library_mode) emit_metadata(b, root);

}

char *mc_codegen(const struct mc_node *root)
{
    struct buf b = {0};
    g_root = root;
    g_cg_error = 0;
    specialize_generics(root);
    collect_thread_entries(root);   /* 标记动态线程 entry（形参按借用处理） */
    collect_external_classes();   /* `--lib` 的类布局/槽位（本地类继承库类时需要先生成） */
    collect_classes(root);
    build_vtables();
    gen_program(&b, root);
    if (g_cg_error) { free(b.s); return NULL; }
    /* P1：汇编文本层的函数体去重（ICF）；库单元保持原样发射（导出符号/元数据/产物字节不变）
     * `-g` 时跳过（多个函数名同址会让 `.debug_line` 只覆盖代表块）；`--no-icf` 可显式关闭 */
    if (g_icf && !g_library_mode && !g_debug) {
        char *dedup = mc_icf_apply(b.s);
        if (dedup) { free(b.s); b.s = dedup; }   /* 失败时退回未去重文本 */
    }
    /* P2：汇编文本层窥孔优化；库单元同样做（不改导出符号与元数据段内容）
     * -g 时跳过（删指令会让 .debug_line 行号错位） */
    if (g_opt && !g_debug && !g_library_mode) {
        char *opt = mc_opt_apply(b.s);
        if (opt) { free(b.s); return opt; }
    }
    return b.s;
}
