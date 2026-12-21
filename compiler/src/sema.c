/* SPDX-License-Identifier: Apache-2.0 */
/* sema.c — Mortise 语义 / 类型检查器实现 */
#include "sema.h"
#include "lib.h"

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdarg.h>
#include <ctype.h>
#include <limits.h>

/* ---------- 符号表 ---------- */
enum mc_sym_kind { SYM_VAR, SYM_FUNC, SYM_CLASS, SYM_NS, SYM_ANNOT };

/* 变量状态（所有权/借用） */
enum mc_var_state { VS_ALIVE, VS_MOVED, VS_BORROWED_MUT, VS_BORROWED_IMMUT, VS_UNINIT };

struct mc_sym {
    enum mc_sym_kind kind;
    const char *name;
    struct mc_type *type;      /* 变量类型 / 函数返回类型 */
    struct mc_node *params;    /* 函数参数（mc_param 链） */
    struct mc_node *node;      /* 对应 AST 节点（mc_class / mc_member） */
    enum mc_var_state state;   /* SYM_VAR 的所有权/借用状态 */
    int owns;                  /* SYM_VAR：是否拥有其对象（拥有类变量由所有权来源初始化时为 1
                                * 形参按值接收所有权 → 1；foreach/catch/引用变量等借用内容 → 0，不可按值移出）
                                * 数组变量：是否拥有其**元素**（元素为拥有类且来自 new/拥有数组 move） */
    int arr_own;               /* SYM_VAR（数组）：是否拥有数组**块**（来自 new / 返回堆数组的调用 / 拥有数组 move） */
    int elems_uninit;          /* SYM_VAR（数组）：元素为**拥有类**且可能存在未写元素 ⇒ 码生把元素槽清零，
                                * 未赋值槽为 0 ⇒ 读元素会 nil 解引用；读时按下面的位图报警 */
    unsigned long long elems_written;  /* 只在 elems_uninit 期间有意义：**字面量下标**已被写过的位（< 64）
                                * 写非字面量下标（或 >= 64）无法精确跟踪 ⇒ 直接清 elems_uninit（保守、不误报） */
    int is_final;              /* SYM_VAR：`final` 只读（规范 3.7：一旦赋值不可再修改） */
    int used;                  /* SYM_VAR：是否被读取（未使用变量警告用） */
    int is_param;              /* SYM_VAR：形参（未使用形参不警告） */
    int is_iter;               /* SYM_VAR：foreach 元素变量（只用于迭代/计数时不警告未使用） */
    mc_src_loc decl_loc;    /* 声明位置（未使用变量警告用） */
    /* 顶层声明（SYM_FUNC / SYM_CLASS）的命名空间身份（规范 4/5） */
    const char *ns;            /* 所在 namespace（NULL = 文件局部） */
    const char *pkg;           /* 所在 package（点分路径，NULL = 无 package 声明） */
    const char *decl_file;     /* 声明所在文件（MA_SELF / 文件局部可见性判定） */
    const char *symname;       /* 发射符号名（按限定名 mangle；无 namespace 时 = name） */
    enum mc_access access;     /* 访问修饰符（public / private / self / 无） */
    struct mc_sym *next;
};

/* ---------- 语言警告 ---------- */
struct mc_sema;   /* 前向声明（本文件后面的完整定义） */
static int g_warnings = 0;
void mc_sema_set_warnings(int on) { g_warnings = on; }

/* 警告：stderr、不影响 errors/退出码；默认关闭（`--warnings`） */
static int g_warn_count = 0;
static int g_in_fn_inst = 0;   /* 正在检查泛型函数实例体：警告会按实例重复，略过 */

int mc_sema_warning_count(void) { return g_warn_count; }

static void sema_warn(struct mc_sema *s, mc_src_loc loc, const char *fmt, ...)
{
    (void)s;
    if (!g_warnings) return;
    /* 泛型实例的函数体按每个实参组合检查一遍：警告会重复，只在声明检查时报 */
    if (g_in_fn_inst) return;
    g_warn_count++;
    fprintf(stderr, "warning: line %d col %d: ", loc.line, loc.col);
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}

/* 作用域内创建的借用（退出时恢复原变量状态） */
struct mc_borrow {
    struct mc_sym *target;
    enum mc_var_state prev;
    struct mc_borrow *next;
};

/* 本函数内已被 move 出的 place 路径（如 "w.inner.f" / "this.value" / "es[0]"）：
 * 移出后该位置不得再被读取（读取报「use of moved value」），重新赋值（初始化该位置）则取消标记 */
struct mc_moved { char *path; struct mc_moved *next; };

struct mc_scope {
    struct mc_sym *syms;
    struct mc_scope *parent;
    struct mc_borrow *borrows;
    struct mc_sema *owner;      /* 仅全局作用域：使 find_sym 走到全局时按命名空间解析 */
};

/* ---------- 包 / 命名空间 / import（规范 4、5） ----------
 * package / namespace / import 都是**按文件**作用的（规范 4.1「当前文件所属的包」、
 * 规范 5「所有使用相同 namespace 的文件」）；多文件合并编译时每个文件的上下文由它自己前导的
 * package/namespace/import 声明给出，声明归属与引用可见性都随文件走
 *
 *   package myapp;             pkg = "myapp"
 *   namespace math;            ns  = "math"（一个文件只有一个 namespace）
 *   import myapp.math::apply;  导入 (pkg=myapp, ns=math) 下的成员 apply
 *   import myapp.math::*;      导入该命名空间下所有成员
 *   import myapp.math;         导入命名空间本身（于是可用 math::apply 限定访问）
 *   import myapp.**;           导入 myapp 及其子包下所有命名空间及其成员
 *
 * 发射符号名：`<pkg 的点换成 $>$<ns>$<名字>`（如 myapp$math$apply）；没有 namespace 的声明是
 * **文件局部**的（规范 5：无法被其他文件访问），保持源码名——也因此要求单元内唯一（见 collect_top） */
enum import_kind { IMP_DOTTED, IMP_NS, IMP_MEMBERS, IMP_MEMBER, IMP_PKG_ALL };

struct import_ent {
    enum import_kind kind;
    char **segs; int nsegs;    /* IMP_DOTTED：完整点分路径（解析后定型为 IMP_NS / IMP_MEMBER） */
    char *pkg;                 /* 包路径（点分；NULL = 无包） */
    char *ns;
    char *member;              /* IMP_MEMBER 的成员名 */
    int used;                  /* 是否被解析路径命中（未使用 import 警告用） */
    mc_src_loc loc;
    struct import_ent *next;
};

struct unit_ctx {
    int unit_id;
    const char *file;
    char *pkg;
    char *ns;
    struct import_ent *imports;
    /* 库单元（规范 15.4.1）：`library namespace <名>;` 声明本文件的 namespace <名> **是库命名空间**
     * （于是本单元按库编译）；库的**身份就是它的命名空间**：`lib_path` = `package + "." + namespace`
     * （无 package 时就是 namespace 名），即元数据里的库路径、导入方索引它用的键
     * `has_main` 记录本文件是否有入口（库单元不应有） */
    int is_library;
    char *lib_path;
    int has_main;
    mc_src_loc lib_loc;
    struct unit_ctx *next;
};

/* 泛型函数/方法的单态化实例（sema 生成、挂进 AST 供 codegen 发射） */
struct fn_inst {
    char *key;                 /* 实例键：声明身份 + 实参类型键 */
    struct mc_member *inst;    /* 特化克隆 */
    struct mc_class *owner;    /* 方法实例的声明类（顶层函数为 NULL） */
    struct fn_inst *next;
};

/* 命名空间"是否库"记录：检查所有同名 namespace 统一为 library */
struct nsrec { char *name; int is_library; struct nsrec *next; };

struct mc_sema {
    int errors;
    struct mc_scope *global;
    struct mc_scope *cur;
    struct mc_class *cur_class;   /* 当前类（this / 成员解析） */
    int in_ctor;                  /* 当前检查的函数是否为构造器（final 字段只许在构造器里初始化） */
    int in_from;                  /* 当前函数体是否是 `from` 体（`construct` 仅限其中） */
    struct mc_type *cur_ret;      /* 当前函数返回类型 */
    int in_iteration;             /* 正在检查 `iteration` 体：允许双返回值 */
    int in_static;                /* 正在检查静态方法体：无 this / super / 隐式实例成员 */
    struct mc_node *type_params;  /* 当前类的泛型类型参数（mc_param 链） */
    struct nsrec *namespaces;     /* 已见命名空间及其库属性 */
    struct mc_moved *moved;       /* 本函数内已 move 出的 place 路径（见 mc_moved） */
    const struct mc_node *root;   /* 翻译单元 AST 根（数组所有权分析用） */
    const struct mc_node *cur_body; /* 当前函数体（数组所有权分析用） */
    struct unit_ctx *units;       /* 各输入文件的 package/namespace/import 上下文 */
    struct unit_ctx *uctx;        /* 当前正在检查的文件（按顶层项切换） */
    int depth;                    /* 递归深度（check_expr/check_stmt）：超限报错而非爆栈 */
    int in_loop;                  /* 当前嵌套的循环层数（while/for/foreach） */
    int in_switch;                /* 当前嵌套的 switch 层数（break 合法，continue 不合法） */
    int uses_volatile;            /* 当前检查的函数体是否引用 volatile 类型/访问 */
    int inh_depth_reported;       /* 继承链过深只报一次（每层各报一条会刷屏） */
    int inh_cycle_broken;         /* 接口继承环已报告并断开（只报一次） */
    int generic_nest_reported;    /* 泛型嵌套过深只报一次（每层各报一条噪声大） */
    int ambiguous;                /* 上一次顶层查找是否因多重 import 而歧义 */
    struct fn_inst *fn_insts;     /* 泛型函数/方法的单态化实例 */
    int fn_inst_count;
    int fn_inst_depth;            /* 实例化嵌套深度（模板递归上限） */
    const char *inst_caller_name; /* 正在检查的实例的**声明名**（调用边的 caller 名；NULL = 用成员名） */
};

/* ---------- 语义引用收集（`--refs-json`） ---------- */
static int g_collect_refs = 0;   /* --refs-json：记录引用位置 */
static int g_collect_calls = 0;  /* --gc：只记录调用边（不建 refs 数组，省时间/内存） */
static struct mc_ref *g_refs = NULL;

void mc_sema_set_refs(int on) { g_collect_refs = on; }
void mc_sema_set_calls(int on) { g_collect_calls = on; }
const struct mc_ref *mc_sema_refs(void) { return g_refs; }

void mc_sema_free_refs(void)
{
    while (g_refs) {
        struct mc_ref *r = g_refs;
        g_refs = r->next;
        free(r->name);
        free(r->type);
        free(r);
    }
}

static void sema_add_ref_name(struct mc_sema *s, const char *name, mc_src_loc loc,
                              mc_src_loc decl_loc, const char *decl_file, const char *kind)
{
    if (!g_collect_refs || !name || !*name || loc.line == 0) return;
    const char *file = (s->uctx && s->uctx->file) ? s->uctx->file : NULL;
    for (struct mc_ref *r = g_refs; r; r = r->next)   /* 同一位置只记一次（读/写路径可能重复） */
        if (r->loc.line == loc.line && r->loc.col == loc.col && strcmp(r->name, name) == 0) return;
    struct mc_ref *r = (struct mc_ref *)calloc(1, sizeof *r);
    if (!r) return;
    r->name = strdup(name);
    r->file = file;
    r->loc = loc;
    r->decl_file = decl_file;
    r->decl_loc = decl_loc;
    r->kind = kind;
    r->next = g_refs;
    g_refs = r;
}

static const char *type_str(const struct mc_type *t);   /* 定义在后（前向声明） */

/* 带静态类型的引用（type 由调用方给，内部 strdup；LSP typeDefinition） */
static void sema_add_ref_name_typed(struct mc_sema *s, const char *name, mc_src_loc loc,
                                    mc_src_loc decl_loc, const char *decl_file, const char *kind,
                                    const struct mc_type *type)
{
    sema_add_ref_name(s, name, loc, decl_loc, decl_file, kind);
    if (!type) return;
    for (struct mc_ref *r = g_refs; r; r = r->next)
        if (r->loc.line == loc.line && r->loc.col == loc.col && r->name && strcmp(r->name, name) == 0) {
            if (!r->type) r->type = strdup(type_str(type));
            return;
        }
}

/* ---------- 调用边收集（`--refs-json` 的 calls，LSP call hierarchy） ---------- */
static struct mc_call_edge *g_call_edges = NULL;
static const char *g_cur_fn_name = NULL;
static const char *g_cur_fn_file = NULL;
static mc_src_loc g_cur_fn_loc = {0, 0};

const struct mc_call_edge *mc_sema_call_edges(void) { return g_call_edges; }

void mc_sema_free_calls(void)
{
    while (g_call_edges) {
        struct mc_call_edge *e = g_call_edges;
        g_call_edges = e->next;
        free(e->callee_name);
        free(e);
    }
}

static void sema_add_call(struct mc_sema *s, const char *callee_name, mc_src_loc callee_loc,
                          const char *callee_file, const char *kind, mc_src_loc call_loc)
{
    if (!(g_collect_refs || g_collect_calls) || !g_cur_fn_name || !callee_name || !*callee_name || call_loc.line == 0) return;
    for (struct mc_call_edge *e = g_call_edges; e; e = e->next)
        if (e->call_loc.line == call_loc.line && e->call_loc.col == call_loc.col &&
            e->callee_name && strcmp(e->callee_name, callee_name) == 0 &&
            e->caller_file && g_cur_fn_file && strcmp(e->caller_file, g_cur_fn_file) == 0) return;
    struct mc_call_edge *e = (struct mc_call_edge *)calloc(1, sizeof *e);
    if (!e) return;
    e->callee_name = strdup(callee_name);
    e->callee_file = callee_file;
    e->callee_loc = callee_loc;
    e->kind = kind;
    e->caller_name = g_cur_fn_name;
    e->caller_file = g_cur_fn_file;
    e->caller_loc = g_cur_fn_loc;
    e->call_loc = call_loc;
    e->next = g_call_edges;
    g_call_edges = e;
    (void)s;
}



static struct nsrec *find_nsrec(struct mc_sema *s, const char *name)
{
    for (struct nsrec *r = s->namespaces; r; r = r->next)
        if (strcmp(r->name, name) == 0) return r;
    return NULL;
}
static void add_nsrec(struct mc_sema *s, const char *name, int is_library)
{
    struct nsrec *r = (struct nsrec *)calloc(1, sizeof *r);
    r->name = strdup(name); r->is_library = is_library;
    r->next = s->namespaces; s->namespaces = r;
}

/* ---------- 错误报告 ---------- */
/* 最近若干条诊断的「位置 + 文案」环形表：同一条错误常被两条分析路径各报一次，
 * 两者之间**可能夹着别的诊断**（例如「已移动」+「实参类型不符」交替出现），
 * 只比对上一条会漏；比较最近 4 条即可覆盖这种交错 */
#define SEMA_ERR_RING 4
static mc_src_loc g_err_ring_loc[SEMA_ERR_RING];
static char g_err_ring_msg[SEMA_ERR_RING][512];
static int g_err_ring_n;      /* 已写入条数（<= SEMA_ERR_RING） */
static int g_err_ring_pos;    /* 下一次写入位置 */

/* 静默解析（签名预扫描用）：形参类型的 resolve_type 只盖章、不报诊断 ——
 * 正式检查（check_func_body）会再解析一遍并在那一遍报诊断，同一错误因此只出现一次 */
static int g_sema_quiet = 0;

static int last_err_same(const struct mc_sema *s, mc_src_loc loc, const char *msg)
{
    (void)s;
    for (int i = 0; i < g_err_ring_n; i++)
        if (g_err_ring_loc[i].line == loc.line && g_err_ring_loc[i].col == loc.col &&
            strcmp(g_err_ring_msg[i], msg) == 0)
            return 1;
    return 0;
}

static void sema_err(struct mc_sema *s, mc_src_loc loc, const char *fmt, ...)
{
    /* 同一条诊断（**位置 + 文案完全相同**）只报一次：同一个根因常被两条分析路径
     * 各报一遍（例：读 `b.f` 先按「成员读取」报 use of moved value，随后
     * `move_place` 再报一次 ⇒ 同一行列、同一文案出现两遍）；完全相同的重复
     * 对用户是纯噪音；不同位置/不同文案仍然各自保留 */
    if (g_sema_quiet) return;
    char msg[512];
    {
        va_list ap0; va_start(ap0, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap0);
        va_end(ap0);
    }
    if (s->errors > 0 && last_err_same(s, loc, msg)) return;
    s->errors++;
    /* 文件级/库级诊断（例如「库元数据里没有注解表」「外部符号重复」）没有源码行，
     * 会打印 `line 0 col 0` —— 本仓库的质量规则要求每条诊断都带 `line >= 1`
     * （`test-diagnostics` 硬性检查）；这里统一钳到 line 1 */
    if (loc.line == 0) loc.line = 1;
    fprintf(stderr, "sema error: line %u col %u: %s\n", loc.line, loc.col, msg);
    g_err_ring_loc[g_err_ring_pos] = loc;
    snprintf(g_err_ring_msg[g_err_ring_pos], sizeof g_err_ring_msg[0], "%s", msg);
    g_err_ring_pos = (g_err_ring_pos + 1) % SEMA_ERR_RING;
    if (g_err_ring_n < SEMA_ERR_RING) g_err_ring_n++;
}

/* ---------- 类型工具 ---------- */
static struct mc_node *mk_node(enum mc_node_kind k)
{
    size_t sz = sizeof(struct mc_node);
    switch (k) {
        case MCN_METHOD: case MCN_FIELD: case MCN_CONSTRUCTOR:
        case MCN_DESTRUCTOR: case MCN_TRANSFORM: case MCN_FROM: case MCN_ITERATION:
            sz = sizeof(struct mc_member); break;
        case MCN_CALL: sz = sizeof(struct mc_call); break;
        case MCN_ENUM_CONST: sz = sizeof(struct mc_enum_const); break;
        case MCN_PARAM: sz = sizeof(struct mc_param); break;
        case MCN_MEMBER: case MCN_NS_MEMBER: sz = sizeof(struct mc_memberx); break;
        case MCN_RETURN: sz = sizeof(struct mc_return); break;
        case MCN_BLOCK: sz = sizeof(struct mc_block); break;
        case MCN_IDENT: sz = sizeof(struct mc_ident); break;
        case MCN_ASSIGN: sz = sizeof(struct mc_assign); break;
        case MCN_EXPR_STMT: sz = sizeof(struct mc_stmtexpr); break;
        case MCN_TYPE: sz = sizeof(struct mc_type); break;
        default: break;
    }
    struct mc_node *n = (struct mc_node *)calloc(1, sz);
    if (n) n->kind = k;
    return n;
}
static struct mc_type *mk_primary(const char *name)
{
    struct mc_type *t = (struct mc_type *)calloc(1, sizeof *t);
    t->base.kind = MCN_TYPE;
    t->tkind = MT_PRIMARY;
    t->name = (char *)name;
    return t;
}
static struct mc_type *mk_array(struct mc_type *elem)
{
    struct mc_type *t = (struct mc_type *)calloc(1, sizeof *t);
    t->base.kind = MCN_TYPE;
    t->tkind = MT_ARRAY;
    t->elem = elem;
    return t;
}
static struct mc_type *mk_ref(struct mc_type *elem)
{
    struct mc_type *t = (struct mc_type *)calloc(1, sizeof *t);
    t->base.kind = MCN_TYPE;
    t->tkind = MT_REF;
    t->elem = elem;
    return t;
}
static struct mc_type *mk_ptr(struct mc_type *elem)
{
    struct mc_type *t = (struct mc_type *)calloc(1, sizeof *t);
    t->base.kind = MCN_TYPE;
    t->tkind = MT_PTR;
    t->elem = elem;
    return t;
}
/* 引用类型的被引用类型 */
static struct mc_type *ref_target(struct mc_type *t)
{
    return (t && t->tkind == MT_REF) ? t->elem : t;
}
/* 是否为 void 类型（避免对 MT_REF 等 tkind 取 ->name） */
static int type_is_void(const struct mc_type *t)
{
    return t && t->tkind == MT_PRIMARY && t->name && strcmp(t->name, "void") == 0;
}

static int is_integer_name(const char *n)
{
    /* `n` 可能为 NULL：MT_REF/PTR/ARRAY 形态没有 name（`new s32[n]` 的 n 若是
     * `s32&` 形参就走到这里）⇒ 直接返回 0；strcmp(NULL) 段错误（fuzz 2031
     * 报编译器段错误 139） */
    if (!n) return 0;
    static const char *ints[] = {"u8","u16","u32","u64","s8","s16","s32","s64",
                                 "usize","ssize","uptr","sptr","char", NULL};
    for (int i = 0; ints[i]; i++) if (strcmp(n, ints[i]) == 0) return 1;
    return 0;
}
static int is_float_name(const char *n)
{ return n && (strcmp(n, "f32") == 0 || strcmp(n, "f64") == 0); }
/* 指针宽整数（x86_64 下 64 位）：指针/数组 → 整数只允许转到这些类型，
 * 避免 `(u8)ptr` / `(s32)ptr` 这类**静默截断** */
static int is_pointer_width_int_name(const char *n)
{
    return n && (strcmp(n, "uptr") == 0 || strcmp(n, "sptr") == 0 ||
                 strcmp(n, "usize") == 0 || strcmp(n, "ssize") == 0 ||
                 strcmp(n, "u64") == 0 || strcmp(n, "s64") == 0);
}
static int is_basic_name(const char *n)
{
    if (!n) return 0;   /* MT_REF 等形态没有 name */
    return strcmp(n, "void") == 0 || strcmp(n, "bool") == 0 ||
           is_integer_name(n) || is_float_name(n);
}

static int is_numeric_type(const struct mc_type *t)
{ return t && t->tkind == MT_PRIMARY && (is_integer_name(t->name) || is_float_name(t->name)); }
static int is_float_type(const struct mc_type *t)
{ return t && t->tkind == MT_PRIMARY && is_float_name(t->name); }
static int is_bool_type(const struct mc_type *t)
{ return t && t->tkind == MT_PRIMARY && t->name && strcmp(t->name, "bool") == 0; }

static void type_str_into(const struct mc_type *t, char *buf, size_t n);
static void type_str_core(const struct mc_type *t, char *buf, size_t n)
{
    if (t->tkind == MT_PRIMARY) {
        if (!t->generics) { snprintf(buf, n, "%s", t->name); return; }
        /* 泛型实例带上实参：诊断里写 `Box<s32>` / `Box<s64>`，避免 "'Box' to 'Box'" */
        size_t used = (size_t)snprintf(buf, n, "%s<", t->name);
        for (const struct mc_node *p = t->generics->params; p; p = p->next) {
            char inner[64];
            type_str_into(((const struct mc_param *)p)->type, inner, sizeof inner);
            if (used < n)
                used += (size_t)snprintf(buf + used, n - used, "%s%s",
                                         p == t->generics->params ? "" : ", ", inner);
        }
        if (used < n) snprintf(buf + used, n - used, ">");
        return;
    }
    char inner[96];
    type_str_into(t->elem, inner, sizeof inner);
    if (t->tkind == MT_PTR) snprintf(buf, n, t->elem ? "%s*" : "void*", inner);
    else if (t->tkind == MT_REF) snprintf(buf, n, "%s&", inner);
    else snprintf(buf, n, "%s[]", inner);
}
static void type_str_into(const struct mc_type *t, char *buf, size_t n)
{
    if (!t) { snprintf(buf, n, "<none>"); return; }
    if (t->is_readonly || t->is_volatile) {
        size_t u = 0;
        if (t->is_readonly && u < n) u += (size_t)snprintf(buf + u, n - u, "readonly ");
        if (t->is_volatile && u < n) u += (size_t)snprintf(buf + u, n - u, "volatile ");
        if (u < n) type_str_core(t, buf + u, n - u);
        return;
    }
    type_str_core(t, buf, n);
}
static const char *type_str(const struct mc_type *t)
{
    /* 轮换缓冲区池，避免同一 printf 内多次调用互相覆盖 */
    static char bufs[4][128];
    static int idx = 0;
    char *buf = bufs[idx];
    idx = (idx + 1) % 4;
    type_str_into(t, buf, 128);
    return buf;
}

/* 类型树里是否带 readonly（数组元素 / 指针目标 / 嵌套） */
static int type_any_readonly(const struct mc_type *t)
{
    if (!t) return 0;
    if (t->is_readonly) return 1;
    if (t->tkind == MT_ARRAY || t->tkind == MT_PTR || t->tkind == MT_REF)
        return type_any_readonly(t->elem);
    return 0;
}

/* 类型树里是否带 volatile（数组元素 / 指针目标 / 嵌套） */
static int type_any_volatile(const struct mc_type *t)
{
    if (!t) return 0;
    if (t->is_volatile) return 1;
    if (t->tkind == MT_ARRAY || t->tkind == MT_PTR || t->tkind == MT_REF)
        return type_any_volatile(t->elem);
    return 0;
}

/* 只读/易失限定视图：给表达式结果类型补限定（不修改原类型对象） */
static struct mc_type *type_qual_view_force(const struct mc_type *t, int ro, int vol)
{
    if (!t) return NULL;
    if ((!ro || t->is_readonly) && (!vol || t->is_volatile)) return (struct mc_type *)t;
    struct mc_type *r = (struct mc_type *)calloc(1, sizeof *r);
    if (!r) return (struct mc_type *)t;
    *r = *t;
    if (ro) r->is_readonly = 1;
    if (vol) r->is_volatile = 1;
    return r;
}
static struct mc_type *type_vol_view_force(const struct mc_type *t)
{
    return type_qual_view_force(t, 0, 1);
}

/* 读取标量基础类型得到的是值副本：去掉 readonly 限定（写入限制已在左值检查里判定）
 * volatile 保留在值类型上，由兼容判定的顶层标量例外处理 */
static struct mc_type *type_read_value(const struct mc_type *t)
{
    if (!t) return NULL;
    if (t->is_readonly && t->tkind == MT_PRIMARY && t->name && is_basic_name(t->name)) {
        struct mc_type *r = (struct mc_type *)calloc(1, sizeof *r);
        if (!r) return (struct mc_type *)t;
        *r = *t;
        r->is_readonly = 0;
        return r;
    }
    return (struct mc_type *)t;
}


/* 结构相等 */
static int generic_args_eq(const struct mc_type *a, const struct mc_type *b);
static int type_eq(const struct mc_type *a, const struct mc_type *b);

/* 泛型实例**非**同一个类型：`Box<s32>` 与 `Box<s64>` 的字段布局不同
 * （4 字节 vs 8 字节），互赋会读错内存；类型等价因此把**实参**也算进去 */
static int generic_args_eq(const struct mc_type *a, const struct mc_type *b)
{
    int na = 0, nb = 0;
    if (a && a->generics) for (const struct mc_node *p = a->generics->params; p; p = p->next) na++;
    if (b && b->generics) for (const struct mc_node *p = b->generics->params; p; p = p->next) nb++;
    if (na != nb) return 0;
    if (na == 0) return 1;
    const struct mc_node *pa = a->generics->params, *pb = b->generics->params;
    for (; pa && pb; pa = pa->next, pb = pb->next)
        if (!type_eq(((const struct mc_param *)pa)->type, ((const struct mc_param *)pb)->type))
            return 0;
    return 1;
}

static int type_eq(const struct mc_type *a, const struct mc_type *b)
{
    if (!a || !b) return 0;
    if (a->tkind != b->tkind) return 0;
    if (a->tkind == MT_PRIMARY) {
        if (!a->name || !b->name || strcmp(a->name, b->name) != 0) return 0;
        return generic_args_eq(a, b);
    }
    return type_eq(a->elem, b->elem);
}

/* ---------- 签名 / 槽键 / 接口契约基础设施（前向声明；定义见下） ---------- */
#define SEMA_MAX_SIG_PARAMS 64
#define SEMA_MAX_ENV 32
#define SEMA_MAX_IFACE_METHODS 128

/* 类型参数 → 类型实参的替换环境（泛型方法签名 / 接口契约替换用） */
struct sig_env {
    const char *name[SEMA_MAX_ENV];
    const struct mc_type *val[SEMA_MAX_ENV];
    int n;
};

/* 接口方法的**契约**（父接口链展开后的参数/返回，已按实参替换） */
struct iface_method {
    const struct mc_class *ic;
    const struct mc_member *meth;
    int is_iter;
    char *sig;
    struct mc_type *ret;
    struct mc_type *pt[SEMA_MAX_SIG_PARAMS];
    int np;
    int varargs;
    char *disp;
};

static struct sig_env env_for_implements(const struct mc_class *ic, const struct mc_node *im);
static struct sig_env env_for_parent(const struct sig_env *cur, const struct mc_class *pic,
                                     const struct mc_node *pim);
static void type_key_into(const struct mc_type *t, char *buf, size_t n);
static char *sig_key_of_params(const struct mc_node *params);
static char *sig_key_of_params_env(const struct mc_node *params, const struct sig_env *e);
static const char *member_sig_text(const struct mc_node *m);
static int sig_key_eq(const char *a, const char *b);
static char *member_slot_key(const struct mc_node *m);
static struct mc_type *env_subst_type(const struct mc_type *t, const struct sig_env *e, int depth);
static int collect_iface_methods(struct mc_sema *s, const struct mc_class *c,
                                 struct iface_method *out, int max);
static int collect_iface_methods_named(struct mc_sema *s, struct mc_class *c,
                                       const struct mc_class *oic,
                                       const struct mc_generics *iface_generics,
                                       struct iface_method *out, int max);
static const struct mc_node *class_has_slot_impl(struct mc_sema *s, const struct mc_class *c,
                                                 const char *name, const char *sig);

/* 赋值兼容：dst = src 是否合法 */
static struct mc_class *find_class_by_name(struct mc_sema *s, const char *name);
static struct mc_sym *annot_in_scope(struct mc_sema *s, const char *name);
static void check_annot_uses(struct mc_sema *s, const struct mc_node *uses);
static int is_type_param(struct mc_sema *s, const char *name);
static int is_subclass(struct mc_sema *s, const char *sub, const char *base);
static int implements_interface(struct mc_sema *s, const char *cls, const char *iface);
static void resolve_type(struct mc_sema *s, struct mc_type *t);
static const struct mc_type *env_lookup(const struct sig_env *e, const char *name);
static void check_func(struct mc_sema *s, struct mc_member *m);
static void check_generic_decl(struct mc_sema *s, struct mc_member *m);
static struct mc_node *param_chain_join(const struct mc_node *a, const struct mc_node *b);
static int args_count(const struct mc_node *args);
static struct mc_member *instantiate_generic_fn(struct mc_sema *s, const struct mc_member *decl,
                                                struct mc_class *owner, const struct sig_env *binds,
                                                mc_src_loc loc);

/* 泛型接口：implements / 接口 extends 列表项的实参替换与匹配 */
static struct mc_type *subst_type(const struct mc_type *t, const struct mc_node *params,
                                  const struct mc_node *args);
static int is_type_param_of_any(const struct mc_class *c, const char *name)
{
    if (!c || !name) return 0;
    for (const struct mc_node *g = c->generics ? c->generics->params : NULL; g; g = g->next) {
        const struct mc_param *pa = (const struct mc_param *)g;
        if (pa->name && strcmp(pa->name, name) == 0) return 1;
    }
    return 0;
}

static int iface_entry_arg_count(const struct mc_node *im);
static struct mc_type *iface_subst_type(struct mc_sema *s, const struct mc_ident *im,
                                        const struct mc_class *ic, const struct mc_type *t);
static int iface_entry_args_match(struct mc_sema *s, const struct mc_ident *im,
                                  const struct mc_class *ic, const struct mc_type *target,
                                  const struct mc_type *sub);
static struct mc_sym *find_sym(struct mc_scope *s, const char *name);
static struct mc_sym *find_sym_qual(struct mc_sema *s, const char *ns, const char *name, int *not_visible);
/* 父链上是否有「依赖闭包内同名多义」的跨库父类：给成员查找失败的诊断加可操作提示 */
static const char *parent_ambiguity_hint(const struct mc_class *c)
{
    for (int d = 0; c && d < 64; d++) {
        if (c->parent_ambiguous)
            return " (a base class name is ambiguous across the loaded libraries: "
                   "import the providing library's namespace explicitly, or link only the library that declares it)";
        c = c->parent_resolved;
    }
    return "";
}

static struct mc_sym *class_sym_of_type(struct mc_sema *s, const struct mc_type *t);
static const char *ns_qual_of(const struct mc_node *obj);

/* 取类的父类（`extends` 目标）；**支持 `ns::Parent` 限定名**（规范 4.2）：
 * 限定名走 find_sym_qual（要求该 namespace 对本文件可见）；按常规名字解析
 * 沿 extends 链的每一级都走这里，故限定父类的祖先链也能解析 */
/* 父类的**检查视图**（见 ast.h parent_view）：泛型父类按本类实参替换后的克隆
 * 定义在 class_view_of 之后；此处的声明供早于它的调用点使用 */
static struct mc_class *class_parent_view(struct mc_sema *s, const struct mc_class *c);

static struct mc_class *class_parent(struct mc_sema *s, const struct mc_class *c)
{
    if (!c || !c->parent) return NULL;
    /* **父类解析缓存**：`find_sym` 是线性查找（global 作用域按声明串起来），
     * 深继承链下「每层 × 每层再查一遍」是立方级 —— 1500 层继承链编译
     * 11 秒；解析结果存进 `parent_resolved`（codegen 本来就用它），后续直接
     * 命中；只在**成功**时写缓存，未解析到（跨库父类等）保持 NULL 以便后续
     * 由 collect_external_classes / 盖章流程补上 */
    if (c->parent_resolved) return (struct mc_class *)c->parent_resolved;
    /* 跨库父类在依赖闭包内同名多义（lib.c 已判定）：不按源码名回退 ——
     * 消费方 import 了同名类之一时会把父类静默绑到错误的类上 */
    if (c->base.is_external && c->parent_ambiguous) return NULL;
    struct mc_sym *y;
    if (c->parent_ns) {
        int nv = 0;
        y = find_sym_qual(s, c->parent_ns, c->parent, &nv);
    } else {
        y = find_sym(s->global, c->parent);
    }
    if (!y || y->kind != SYM_CLASS) return NULL;
    ((struct mc_class *)c)->parent_resolved = (const struct mc_class *)y->node;
    return (struct mc_class *)y->node;
}

/* 解析 `implements` 列表里的一项（支持 `ns::Iface`） */
/* 名字是否是某个类/接口（沿 implements 链）声明的**类型参数**
 * 泛型接口的 `iteration T` 里的 T 就是这种；比对元素类型时跳过它 */
static int is_type_param_of_any(const struct mc_class *c, const char *name);

static struct mc_class *class_of_iface_ref(struct mc_sema *s, const struct mc_node *im)
{
    if (!im || im->kind != MCN_IDENT) return NULL;
    const struct mc_ident *id = (const struct mc_ident *)im;
    /* 已盖章（本单元 stamp_super_refs / 跨库 lib.c 的 impl 解析）→ 直接用它：
     * 祖先接口不可见时按名字重新解析会断链 */
    if (id->iface_resolved) return (struct mc_class *)id->iface_resolved;
    struct mc_sym *y;
    if (id->ns_qual) {
        int nv = 0;
        y = find_sym_qual(s, id->ns_qual, id->name, &nv);
    } else {
        y = find_sym(s->global, id->name);
    }
    return (y && y->kind == SYM_CLASS) ? (struct mc_class *)y->node : NULL;
}

static int iface_entry_arg_count(const struct mc_node *im)
{
    if (!im || im->kind != MCN_IDENT) return 0;
    const struct mc_ident *id = (const struct mc_ident *)im;
    if (!id->generics) return 0;
    int n = 0;
    for (const struct mc_node *p = id->generics->params; p; p = p->next) n++;
    return n;
}

/* 接口方法签名（可能是泛型接口的 `T`）按 implements 实参替换后比较 */
static struct mc_type *iface_subst_type(struct mc_sema *s, const struct mc_ident *im,
                                        const struct mc_class *ic, const struct mc_type *t)
{
    (void)s;
    if (!t || !im || !ic || !ic->generics || !im->generics) return (struct mc_type *)t;
    return subst_type(t, ic->generics->params, im->generics->params);
}

/* 目标接口类型 `I<s32>` 的实参是否与类的 implements 项一致（泛型接口身份 = 基接口 + 实参） */
static int iface_entry_args_match(struct mc_sema *s, const struct mc_ident *im,
                                  const struct mc_class *ic, const struct mc_type *target,
                                  const struct mc_type *sub)
{
    (void)s;
    if (!ic || !ic->generics) return 1;                 /* 非泛型接口：基接口相同即匹配 */
    if (!target || !target->generics || !im || !im->generics) return 0;
    const struct mc_node *tp = ic->generics->params;
    const struct mc_node *ta = target->generics->params;
    const struct mc_node *ea = im->generics->params;
    /* 泛型类实例 `Box<s32>` 实现 `I<T>`：entry 实参 T 先按源实例替换成 s32 再比 */
    const struct mc_node *sp = (sub && sub->generics && sub->resolved && sub->resolved->generics)
                             ? sub->resolved->generics->params : NULL;
    const struct mc_node *sa = (sp && sub->generics) ? sub->generics->params : NULL;
    while (tp && ta && ea) {
        const struct mc_type *et = ((const struct mc_param *)ea)->type;
        if (sp && sa) et = subst_type(et, sp, sa);
        if (!type_eq(((const struct mc_param *)ta)->type, et))
            return 0;
        tp = tp->next; ta = ta->next; ea = ea->next;
    }
    return !tp && !ta && !ea;
}

/* 该类型是否为「参与自动内存管理的普通类型」（普通 class 实例）
 * 规范第 3.3 节：`&`/`*` 对普通类型是 Rust 借用语义，对基础类型（裸数据）是 C 裸指针语义 */
static int is_managed_class_name(struct mc_sema *s, const char *name)
{
    if (!name || is_basic_name(name)) return 0;
    struct mc_class *c = find_class_by_name(s, name);
    return c && !c->is_copy;
}

/* 同上，但从**类型**出发：优先用 sema 盖章的解析结果（同名类在不同 namespace 共存时，
 * 源码名会取错那个类） */
static int is_managed_class_type(struct mc_sema *s, const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY || !t->name || is_basic_name(t->name)) return 0;
    if (t->resolved) return !t->resolved->is_copy;
    return is_managed_class_name(s, t->name);
}
/* 判断 sub 是否为 base 的子类（沿继承链） */
static int is_subclass(struct mc_sema *s, const char *sub, const char *base)
{
    struct mc_class *c = find_class_by_name(s, sub);
    while (c) {
        if (c->parent && strcmp(c->parent, base) == 0) return 1;
        c = class_parent_view(s, c);
    }
    return 0;
}

/* 子类 / 接口实现判定（从**类型**出发）：两个类型都盖了章时按**类指针**比较
 * （同名类在不同 namespace 共存时源码名会歧义）；回退按名字 */
/* 接口 ic 的父接口链里是否有 target（规范 7.2 接口多继承）；深度上限兜住环状继承 */
static int iface_chain_has(const struct mc_class *ic, const struct mc_class *target, int depth)
{
    if (!ic || depth > 16) return 0;
    for (const struct mc_node *im = ic->implements; im; im = im->next) {
        const struct mc_class *pc = ((const struct mc_ident *)im)->iface_resolved;
        if (!pc) continue;
        if (pc == target) return 1;
        if (iface_chain_has(pc, target, depth + 1)) return 1;
    }
    return 0;
}

/* 类身份：泛型类的实例上下文归并到被具体化的声明类
 * （`Box$s32` 的实例上下文与源码里的 `Box<s32>` 是同一个类的不同具体化） */
static const struct mc_class *class_identity(const struct mc_class *c)
{
    while (c && c->inst_of) c = c->inst_of;
    return c;
}

static int type_is_subclass(struct mc_sema *s, const struct mc_type *sub, const struct mc_type *base)
{
    if (sub && base && sub->resolved && base->resolved) {
        const struct mc_class *bid = class_identity(base->resolved);
        for (const struct mc_class *c = sub->resolved; c; c = class_parent_view(s, c)) {
            if (class_identity(c) == bid) return 1;
            for (const struct mc_node *im = c->implements; im; im = im->next) {
                const struct mc_class *ic = ((const struct mc_ident *)im)->iface_resolved;
                if (ic == base->resolved && iface_entry_args_match(s, (const struct mc_ident *)im, ic, base, sub))
                    return 1;
                if (ic && base->generics == NULL && iface_chain_has(ic, base->resolved, 0)) return 1;
                /* 泛型接口继承链：`A implements Child<s32>`、`Child<T> extends Base<T>`
                 * → A 也是 Base<s32>；只解析一层父链的实参替换（足够覆盖常见用法） */
                if (ic && base->generics && ic->generics && ((const struct mc_ident *)im)->generics) {
                    for (const struct mc_node *pim = ic->implements; pim; pim = pim->next) {
                        const struct mc_ident *pid = (const struct mc_ident *)pim;
                        if (pid->iface_resolved != base->resolved) continue;
                        int ok = 1;
                        const struct mc_node *pa = pid->generics ? pid->generics->params : NULL;
                        const struct mc_node *ba = base->generics->params;
                        while (pa && ba && ok) {
                            struct mc_type *st = iface_subst_type(s, (const struct mc_ident *)im, ic,
                                                                  ((const struct mc_param *)pa)->type);
                            if (!type_eq(((const struct mc_param *)ba)->type, st)) ok = 0;
                            pa = pa->next; ba = ba->next;
                        }
                        if (ok && !pa && !ba) return 1;
                    }
                }
            }
        }
        return 0;
    }
    return is_subclass(s, sub ? sub->name : NULL, base ? base->name : NULL) ||
           implements_interface(s, sub ? sub->name : NULL, base ? base->name : NULL);
}

/* 两侧的源码名相同、但**类身份不同**时的诊断后缀（避免 "expected 'Item', got 'Item'"）
 * 只在两个类型都解析到类、且名字相同而身份不同时给出 */
static const char *type_identity_hint(const struct mc_type *a, const struct mc_type *b)
{
    static char buf[320];
    if (!a || !b || !a->resolved || !b->resolved || a->resolved == b->resolved) return "";
    if (!a->name || !b->name || strcmp(a->name, b->name) != 0) return "";
    snprintf(buf, sizeof buf, " ('%s' and '%s' are different classes sharing the source name '%s')",
             a->resolved->symname ? a->resolved->symname : a->name,
             b->resolved->symname ? b->resolved->symname : b->name, a->name);
    return buf;
}

/* 接口 ic 的**父接口链**里是否有 iface（规范 7.2 接口多继承；父接口存在 implements 列表里）
 * 深度上限兜住环状继承 */
static int iface_extends(struct mc_sema *s, struct mc_class *ic, const char *iface, int depth)
{
    if (!ic || depth > 16) return 0;
    for (const struct mc_node *im = ic->implements; im; im = im->next) {
        const char *n = ((const struct mc_ident *)im)->name;
        if (!n) continue;
        if (strcmp(n, iface) == 0) return 1;
        struct mc_class *pc = class_of_iface_ref(s, im);
        if (pc && iface_extends(s, pc, iface, depth + 1)) return 1;
    }
    return 0;
}


/* ---------- 接口契约 / 抽象实现 / 覆写判定（按**槽键**=方法名+sig） ---------- */

/* 形参表的显示文本（诊断用）：`s32, Box<s64>` */
static int iface_args_same(const struct mc_ident *a, const struct mc_ident *b);
static size_t sig_append(char *buf, size_t cap, size_t used, const char *s);
static int iface_extends(struct mc_sema *s, struct mc_class *ic, const char *iface, int depth);
static int type_is_subclass(struct mc_sema *s, const struct mc_type *sub, const struct mc_type *base);
static void params_display_into(const struct mc_node *params, char *buf, size_t n)
{
    size_t used = 0;
    buf[0] = '\0';
    for (const struct mc_node *p = params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        char t[200], piece[220];
        type_str_into(pa->type, t, sizeof t);
        snprintf(piece, sizeof piece, "%s%s%s", used ? ", " : "", t, pa->varargs ? "..." : "");
        used = sig_append(buf, n, used, piece);
    }
}

static void iface_contracts_free(struct iface_method *ms, int n)
{
    for (int i = 0; i < n; i++) { free(ms[i].sig); free(ms[i].disp); }
}

/* 同一槽（名字+sig）被多个已实现接口声明、且返回类型不同 → 一个实现满足不了所有契约
 * 返回 1 表示已报冲突（调用方不再补返回类型不符的次要诊断） */
static int iface_contract_conflicts(struct mc_sema *s, struct mc_class *c, mc_src_loc loc,
                                    const char *name, const char *sig)
{
    struct iface_method *ms = (struct iface_method *)calloc(SEMA_MAX_IFACE_METHODS, sizeof *ms);
    if (!ms) return 0;
    int n = collect_iface_methods(s, c, ms, SEMA_MAX_IFACE_METHODS);
    const struct iface_method *a = NULL, *b = NULL;
    for (int i = 0; i < n; i++) {
        if (ms[i].is_iter || !ms[i].meth || !ms[i].meth->name) continue;
        if (strcmp(ms[i].meth->name, name) != 0) continue;
        if (!sig_key_eq(ms[i].sig, sig)) continue;
        if (!a) { a = &ms[i]; continue; }
        if (!type_eq(a->ret, ms[i].ret)) { b = &ms[i]; break; }
    }
    int hit = 0;
    if (a && b) {
        sema_err(s, loc,
                 "conflicting interface contracts for '%s(%s)': '%s::%s' returns %s, "
                 "'%s::%s' returns %s",
                 name, a->disp ? a->disp : "", a->ic->name, name, type_str(a->ret),
                 b->ic->name, name, type_str(b->ret));
        hit = 1;
    }
    iface_contracts_free(ms, n);
    free(ms);
    return hit;
}

/* 普通方法形式实现接口方法时的返回类型检查（参数按槽键匹配 = 同签名即实现） */
static void method_iface_contract_check(struct mc_sema *s, struct mc_class *c,
                                        const struct mc_member *mm)
{
    if (!mm->name || !mm->sig_text) return;
    if (iface_contract_conflicts(s, c, mm->base.loc, mm->name, mm->sig_text)) return;
    struct iface_method *ms = (struct iface_method *)calloc(SEMA_MAX_IFACE_METHODS, sizeof *ms);
    if (!ms) return;
    int n = collect_iface_methods(s, c, ms, SEMA_MAX_IFACE_METHODS);
    for (int i = 0; i < n; i++) {
        if (ms[i].is_iter || !ms[i].meth || !ms[i].meth->name) continue;
        if (strcmp(ms[i].meth->name, mm->name) != 0) continue;
        if (!sig_key_eq(ms[i].sig, mm->sig_text)) continue;
        if (!type_eq(mm->type, ms[i].ret))
            sema_err(s, mm->base.loc,
                     "method '%s' does not match interface method '%s::%s' (return type differs)",
                     mm->name, ms[i].ic->name, mm->name);
        break;
    }
    iface_contracts_free(ms, n);
    free(ms);
}

/* 具体类（非 abstract / 非 interface）实现祖先链上的所有**抽象方法槽**（规范 7.3）
 * 不同签名 = 新重载（合法），不算实现 ⇒ 仍报未实现 */
static void check_abstract_impls(struct mc_sema *s, struct mc_class *c)
{
    if (!c->parent || c->ckind != MCK_CLASS) return;
    struct { const char *name; const char *sig; int line, col; } abs[64];
    int n = 0;
    for (struct mc_class *k = class_parent_view(s, c); k && n < 64; k = class_parent_view(s, k)) {
        for (const struct mc_node *m = k->members; m; m = m->next) {
            if (m->kind != MCN_METHOD) continue;
            const struct mc_member *mm = (const struct mc_member *)m;
            if (!mm->is_abstract || !mm->name) continue;
            int dup = 0;
            for (int i = 0; i < n; i++)
                if (strcmp(abs[i].name, mm->name) == 0 && sig_key_eq(abs[i].sig, mm->sig_text)) { dup = 1; break; }
            if (dup) continue;
            abs[n].name = mm->name;
            abs[n].sig = mm->sig_text;
            abs[n].line = k->base.loc.line;
            abs[n].col = k->base.loc.col;
            n++;
        }
    }
    for (int i = 0; i < n; i++) {
        const struct mc_node *impl = class_has_slot_impl(s, c, abs[i].name, abs[i].sig);
        if (impl) {
            if (impl->kind == MCN_METHOD) ((struct mc_member *)impl)->used = 1;
            continue;
        }
        sema_err(s, c->base.loc,
                 "class '%s' must implement inherited abstract method '%s' (or be declared 'abstract')",
                 c->name, abs[i].name);
    }
}

/* 规范 6.3：`final` 方法不允许被子类重写（同槽覆写会静默改变经基类的分派结果）
 * 不同签名 = 新重载，非覆写 ⇒ 不报 */
static void check_final_override(struct mc_sema *s, struct mc_class *c)
{
    if (!c->parent) return;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE) continue;
        if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static) continue;   /* 静态方法不覆写 */
        const char *mn = (m->kind == MCN_OVERRIDE) ? ((const struct mc_override *)m)->name
                                                    : ((const struct mc_member *)m)->name;
        const char *msig = member_sig_text(m);
        if (!mn || !msig) continue;
        for (const struct mc_class *k = class_parent_view(s, c); k; k = class_parent_view(s, k)) {
            for (const struct mc_node *q = k->members; q; q = q->next) {
                if (q->kind != MCN_METHOD) continue;
                const struct mc_member *om = (const struct mc_member *)q;
                if (!om->name || !om->is_final || strcmp(om->name, mn) != 0) continue;
                if (!sig_key_eq(om->sig_text, msig)) continue;
                sema_err(s, m->loc, "cannot override 'final' method '%s' of class '%s'", mn, k->name);
            }
        }
    }
}

/* 覆写/实现判定：
 * - 普通方法：同槽 = 覆写（查返回类型）；不同槽 = 新重载（合法）
 * - `override I::m`：目标按**槽键**在指定接口里定位（找不到 → interface ... has no method matching）
 *   定位成功盖章 iface_resolved；同槽多接口契约返回类型不同 → conflicting interface contracts
 * - `override A::m` 指向**祖先类方法**（A 非接口）：文案「ancestor class method ...」 */
static void check_override_signatures(struct mc_sema *s, struct mc_class *c)
{
    /* ① 普通方法形式 */
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_METHOD) continue;
        const struct mc_member *mm = (const struct mc_member *)m;
        if (mm->is_static) continue;   /* 静态方法不覆写父类实例方法，也不受接口契约约束 */
        if (!mm->name || mm->is_abstract) continue;
        for (const struct mc_class *k = class_parent_view(s, c); k; k = class_parent_view(s, k)) {
            for (const struct mc_node *q = k->members; q; q = q->next) {
                if (q->kind != MCN_METHOD) continue;
                const struct mc_member *om = (const struct mc_member *)q;
                if (om->is_static) continue;
                if (!om->name || strcmp(om->name, mm->name) != 0) continue;
                if (!sig_key_eq(om->sig_text, mm->sig_text)) continue;
                if (!type_eq(mm->type, om->type))
                    sema_err(s, mm->base.loc,
                             "method '%s' overrides an inherited method with a different return type",
                             mm->name);
            }
        }
        method_iface_contract_check(s, c, mm);
    }
    /* ② `override ...` 形式 */
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_OVERRIDE) continue;
        struct mc_override *ov = (struct mc_override *)m;
        if (!ov->iface_method) continue;
        struct iface_method *ms = (struct iface_method *)calloc(SEMA_MAX_IFACE_METHODS, sizeof *ms);
        if (!ms) return;
        const struct iface_method *tgt = NULL;
        int bad = 0;
        if (ov->iface) {
            struct mc_ident tid;
            memset(&tid, 0, sizeof tid);
            tid.base.kind = MCN_IDENT;
            tid.name = ov->iface;
            tid.ns_qual = ov->iface_ns;
            tid.generics = ov->iface_generics;
            struct mc_class *oic = class_of_iface_ref(s, (struct mc_node *)&tid);
            if (oic && oic->ckind == MCK_INTERFACE) {
                int want = 0, got = 0;
                for (const struct mc_node *p = oic->generics ? oic->generics->params : NULL; p; p = p->next) want++;
                if (ov->iface_generics)
                    for (const struct mc_node *p = ov->iface_generics->params; p; p = p->next) got++;
                if (oic->generics && !ov->iface_generics) {
                    sema_err(s, m->loc,
                             "interface '%s' is generic: override it with type arguments (override %s<...>::%s)",
                             oic->name, oic->name, ov->iface_method);
                    bad = 1;
                } else if (oic->generics && want != got) {
                    sema_err(s, m->loc, "override interface '%s' expects %d type argument(s), got %d",
                             oic->name, want, got);
                    bad = 1;
                } else if (!oic->generics && ov->iface_generics) {
                    sema_err(s, m->loc, "interface '%s' is not generic (remove the type arguments)", oic->name);
                    bad = 1;
                } else {
                    if (ov->iface_generics)
                        for (const struct mc_node *p = ov->iface_generics->params; p; p = p->next)
                            if (((struct mc_param *)p)->type) resolve_type(s, ((struct mc_param *)p)->type);
                    int matched = 0;
                    for (const struct mc_class *k = c; k && !matched; k = class_parent_view(s, k)) {
                        for (const struct mc_node *im = k->implements; im; im = im->next) {
                            const struct mc_ident *imi = (const struct mc_ident *)im;
                            /* 目标接口可以是**父接口**（class C implements B、B extends A，
                             * 却写 override A::a）：沿接口 extends 链接受 */
                            const struct mc_class *imi_ic = imi->iface_resolved;
                            if (imi_ic != oic &&
                                !(imi_ic && imi_ic->ckind == MCK_INTERFACE &&
                                  iface_extends(s, (struct mc_class *)imi_ic, oic->name, 0)))
                                continue;
                            int ok = 1;
                            const struct mc_node *ep = imi->generics ? imi->generics->params : NULL;
                            const struct mc_node *op = ov->iface_generics ? ov->iface_generics->params : NULL;
                            while (ep && op && ok) {
                                if (!type_eq(((const struct mc_param *)ep)->type,
                                             ((const struct mc_param *)op)->type)) ok = 0;
                                ep = ep->next; op = op->next;
                            }
                            if (ok && !ep && !op) { matched = 1; break; }
                        }
                    }
                    if (!matched) {
                        sema_err(s, m->loc,
                                 "class does not implement interface '%s' with the given type arguments",
                                 oic->name);
                        bad = 1;
                    } else {
                        int n = collect_iface_methods_named(s, c, oic, ov->iface_generics, ms,
                                                            SEMA_MAX_IFACE_METHODS);
                        for (int i = 0; i < n; i++) {
                            if (ms[i].is_iter || !ms[i].meth || !ms[i].meth->name) continue;
                            if (strcmp(ms[i].meth->name, ov->iface_method) != 0) continue;
                            if (!sig_key_eq(ms[i].sig, ov->sig_text)) continue;
                            tgt = &ms[i];
                            break;
                        }
                        if (!tgt) {
                            char disp[320];
                            params_display_into(ov->params, disp, sizeof disp);
                            sema_err(s, m->loc, "interface '%s' has no method matching '%s(%s)'",
                                     oic->name, ov->iface_method, disp);
                            bad = 1;
                        }
                    }
                }
            }
        }
        if (!tgt && !bad) {
            int n = collect_iface_methods(s, c, ms, SEMA_MAX_IFACE_METHODS);
            for (int i = 0; i < n; i++) {
                if (ms[i].is_iter || !ms[i].meth || !ms[i].meth->name) continue;
                if (strcmp(ms[i].meth->name, ov->iface_method) != 0) continue;
                if (!sig_key_eq(ms[i].sig, ov->sig_text)) continue;
                tgt = &ms[i];
                break;
            }
        }
        if (tgt) {
            ov->iface_resolved = tgt->ic;   /* 设计 §10.2：显式目标定位后盖章 */
            /* override 的**实现名**与祖先**具体类方法**同名同签名时，codegen 会把
             * 继承的普通虚表槽也指向这个实现 ⇒ 返回类型与祖先一致；与接口目标返回类型
             * 不符合并成一条祖先文案（同一位置不双报） */
            const struct mc_member *anc = NULL;
            for (const struct mc_class *k = class_parent_view(s, c); k && !anc; k = class_parent_view(s, k)) {
                for (const struct mc_node *q = k->members; q; q = q->next) {
                    if (q->kind != MCN_METHOD) continue;
                    const struct mc_member *om = (const struct mc_member *)q;
                    if (om->is_static) continue;
                    if (!om->name || !ov->name || strcmp(om->name, ov->name) != 0) continue;
                    if (!sig_key_eq(om->sig_text, ov->sig_text)) continue;
                    anc = om;
                    break;
                }
            }
            if (anc && !type_eq(ov->type, anc->type)) {
                sema_err(s, m->loc,
                         "override of ancestor class method '%s' has a different return type "
                         "(expected '%s', got '%s')",
                         anc->name, type_str(anc->type), type_str(ov->type));
            } else if (!iface_contract_conflicts(s, c, m->loc, ov->iface_method, ov->sig_text)) {
                if (!type_eq(ov->type, tgt->ret))
                    sema_err(s, m->loc, "override of '%s::%s' has a different return type",
                             tgt->ic->name, ov->iface_method);
            }
            iface_contracts_free(ms, SEMA_MAX_IFACE_METHODS);
            free(ms);
            continue;
        }
        if (bad) { iface_contracts_free(ms, SEMA_MAX_IFACE_METHODS); free(ms); continue; }
        /* 祖先类方法目标（`override A::m`，A 为类，非接口） */
        const struct mc_member *at = NULL;
        const struct mc_class *ak = NULL;
        for (const struct mc_class *k = class_parent_view(s, c); k && !at; k = class_parent_view(s, k)) {
            for (const struct mc_node *q = k->members; q; q = q->next) {
                if (q->kind != MCN_METHOD) continue;
                const struct mc_member *om = (const struct mc_member *)q;
                if (om->is_static) continue;
                if (om->name && strcmp(om->name, ov->iface_method) == 0) { at = om; ak = k; break; }
            }
        }
        if (!at) {
            sema_err(s, m->loc,
                     "override target '%s' not found in implemented interfaces or ancestor classes",
                     ov->iface_method);
            iface_contracts_free(ms, SEMA_MAX_IFACE_METHODS);
            free(ms);
            continue;
        }
        {
            int n1 = 0, n2 = 0;
            for (const struct mc_node *p = ov->params; p; p = p->next) n1++;
            for (const struct mc_node *p = at->params; p; p = p->next) n2++;
            if (n1 != n2) {
                sema_err(s, m->loc, "override of '%s::%s' has different parameter count (%d vs %d)",
                         ak->name, at->name, n1, n2);
            } else {
                int pbad = 0;
                const struct mc_node *p1 = ov->params, *p2 = at->params;
                for (; p1 && p2; p1 = p1->next, p2 = p2->next)
                    if (!type_eq(((struct mc_param *)p1)->type, ((struct mc_param *)p2)->type)) {
                        sema_err(s, m->loc, "override of '%s::%s' has different parameter types",
                                 ak->name, at->name);
                        pbad = 1;
                        break;
                    }
                if (!pbad && !type_eq(ov->type, at->type))
                    sema_err(s, m->loc,
                             "override of ancestor class method '%s' has a different return type "
                             "(expected '%s', got '%s')",
                             at->name, type_str(at->type), type_str(ov->type));
            }
        }
        iface_contracts_free(ms, SEMA_MAX_IFACE_METHODS);
        free(ms);
    }
}

/* 类（含祖先）是否已有该接口（同一泛型接口的另一种实参列表）——设计 §10.2 的重复实现判定 */
static int class_iface_dup_args(struct mc_sema *s, struct mc_class *c)
{
    const struct mc_ident *seen[128];
    int n = 0;
    for (const struct mc_class *k = c; k; k = class_parent_view(s, k)) {
        for (const struct mc_node *im = k->implements; im; im = im->next) {
            const struct mc_ident *imi = (const struct mc_ident *)im;
            for (int i = 0; i < n; i++) {
                if (seen[i]->iface_resolved != imi->iface_resolved) continue;
                if (iface_args_same(seen[i], imi)) continue;
                const struct mc_class *ic = imi->iface_resolved;
                sema_err(s, c->base.loc,
                         "class '%s' implements interface '%s' with more than one type argument list",
                         c->name, (ic && ic->name) ? ic->name : (imi->name ? imi->name : "?"));
                return 1;
            }
            if (n < 128) seen[n++] = imi;
        }
    }
    return 0;
}

/* 具体类/枚举实现它（及其祖先）声明的**所有接口方法槽**（规范 7.5）：
 * 同签名普通方法或同槽 override 都算实现；未实现的槽在虚表里是 0 → 经接口调用即 call 0 */
static void check_interface_impls(struct mc_sema *s, struct mc_class *c)
{
    if (c->ckind != MCK_CLASS && c->ckind != MCK_ENUM) return;
    if (class_iface_dup_args(s, c)) return;   /* 重复实现已报：跳过逐槽检查（避免级联噪音） */
    struct iface_method *ms = (struct iface_method *)calloc(SEMA_MAX_IFACE_METHODS, sizeof *ms);
    if (!ms) return;
    int n = collect_iface_methods(s, c, ms, SEMA_MAX_IFACE_METHODS);
    for (int i = 0; i < n; i++) {
        if (ms[i].is_iter) {
            int has = 0;
            for (const struct mc_class *k = c; k && !has; k = class_parent_view(s, k))
                for (const struct mc_node *q = k->members; q; q = q->next)
                    if (q->kind == MCN_ITERATION) { has = 1; break; }
            if (!has)
                sema_err(s, c->base.loc,
                         "class '%s' does not implement interface iteration '%s::iteration' "
                         "(add 'override iteration %s { return <array>; }')",
                         c->name, ms[i].ic->name,
                         (ms[i].meth && ms[i].meth->type) ? type_str(ms[i].meth->type) : "T");
            continue;
        }
        if (!ms[i].meth || !ms[i].meth->name) continue;
        const char *name = ms[i].meth->name;
        const struct mc_node *impl = class_has_slot_impl(s, c, name, ms[i].sig);
        if (impl) {
            if (impl->kind == MCN_METHOD) ((struct mc_member *)impl)->used = 1;   /* --gc（设计 §10.7） */
            continue;
        }
        sema_err(s, c->base.loc,
                 "class '%s' does not implement interface method '%s::%s(%s)' "
                 "(add 'override %s::%s ...' or a same-signature method, or declare the class 'abstract')",
                 c->name, ms[i].ic->name, name, ms[i].disp ? ms[i].disp : "",
                 ms[i].ic->name, name);
    }
    iface_contracts_free(ms, n);
    free(ms);
}

/* 判断 cls 是否实现接口 iface（含类继承链 + 接口多继承链） */

static int implements_interface(struct mc_sema *s, const char *cls, const char *iface)
{
    struct mc_class *c = find_class_by_name(s, cls);
    while (c) {
        for (const struct mc_node *im = c->implements; im; im = im->next) {
            const char *n = ((const struct mc_ident *)im)->name;
            if (!n) continue;
            if (strcmp(n, iface) == 0) return 1;
            struct mc_class *ic = class_of_iface_ref(s, im);
            if (ic && ic->ckind == MCK_INTERFACE && iface_extends(s, ic, iface, 0)) return 1;
        }
        c = class_parent_view(s, c);
    }
    return 0;
}

/* 是否存在**用户定义转换**（规范第 7.11 节）：
 *  - src 是类且声明了 `transform <dst>`  → src → dst
 *  - dst 是类且声明了 `from <src>`    → src → dst */
static int user_conv_exists(struct mc_sema *s, const struct mc_type *dst, const struct mc_type *src)
{
    if (!dst || !src) return 0;
    /* 枚举 → s32 是语言内建语义（`prepare_enum` 给每个枚举合成 `__value` 字段与
     * `transform s32`）；这里不只扫描成员：多文件下**使用方可能先于声明方检查**
     * （check_top 按输入顺序），此时合成成员还没挂上 ⇒ 导入的枚举变量做 `(s32)e` 会误报
     * 「no user-defined transform」；按类种类直接放行（codegen 侧该 transform 在全部
     * check_class 之后才发射，符号一定存在） */
    if (dst->tkind == MT_PRIMARY && dst->name && strcmp(dst->name, "s32") == 0 &&
        src->tkind == MT_PRIMARY && src->name) {
        struct mc_sym *ss0 = class_sym_of_type(s, src);
        if (ss0 && ss0->kind == SYM_CLASS &&
            ((const struct mc_class *)ss0->node)->ckind == MCK_ENUM)
            return 1;
    }
    if (src->tkind == MT_PRIMARY && src->name) {
        /* 用类型节点解析类：`ns::Type` 限定类型在引用文件里未必能**非限定**查到 */
        struct mc_sym *ss = class_sym_of_type(s, src);
        struct mc_class *sc = ss ? (struct mc_class *)ss->node : NULL;
        for (struct mc_class *c = sc; c; c = class_parent_view(s, c))
            for (const struct mc_node *m = c->members; m; m = m->next)
                if (m->kind == MCN_TRANSFORM && type_eq(((struct mc_member *)m)->type, dst)) {
                    ((struct mc_member *)m)->used = 1;   /* 未使用的私有转换告警用 */
                    return 1;
                }
    }
    if (dst->tkind == MT_PRIMARY && dst->name) {
        struct mc_sym *ds = class_sym_of_type(s, dst);
        struct mc_class *dc = ds ? (struct mc_class *)ds->node : NULL;
        for (struct mc_class *c = dc; c; c = class_parent_view(s, c))
            for (const struct mc_node *m = c->members; m; m = m->next) {
                if (m->kind != MCN_FROM) continue;
                /* 本单元 `from <源> v`：`type` 就是源类型；**库元数据**里 `mth from` 的
                 * `type` 字段写的是**目标类身份**（元数据格式如此），源类型只在随后的
                 * `param` 行 ⇒ 回退到首个形参类型；跨库 from 转换判不出来 */
                if (type_eq(((struct mc_member *)m)->type, src)) {
                    ((struct mc_member *)m)->used = 1;
                    return 1;
                }
                const struct mc_node *p0 = ((struct mc_member *)m)->params;
                if (p0 && type_eq(((struct mc_param *)p0)->type, src)) {
                    ((struct mc_member *)m)->used = 1;
                    return 1;
                }
            }
    }
    return 0;
}

/* 「错误类型」：名字非基础类型、非泛型参数、也没解析到类（`resolve_type` 已报未知类型）
 * `type_compatible` 遇到它直接放行，一个拼错的类型名只报一条错误 */
static int is_error_type(struct mc_sema *s, const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY || !t->name) return 0;
    if (is_basic_name(t->name) || is_type_param(s, t->name)) return 0;
    if (t->resolved) return 0;
    /* **外部声明**里的未解析类型名非「源侧已报错的 error type」，而是坏掉的库元数据，
     * 走正常类型判定报错（类型检查被整体短路时这类错误会被放过） */
    if (t->from_external) return 0;
    return class_sym_of_type(s, t) == NULL;
}

/* 引用/指针的**元素类型兼容**：同一类，或「子类/实现类 → 父类/接口」的向上转换
 * 引用的 ABI 表示都是对象地址，向上转换不需要额外代码；早先这里只认 `type_eq`
 * ⇒ `AB&` 实参传 `A&` 形参、`Impl&` 传 `I&` 都被拒绝（与 5.2 的 is-a 语义矛盾） */
/* readonly 方向：只读源不能流入可变目标（可变 → 只读允许），按类型树逐层判 */
static int ro_compatible(const struct mc_type *dst, const struct mc_type *src)
{
    if (!dst || !src) return 1;
    if (src->is_readonly && !dst->is_readonly) return 0;
    if (dst->tkind == src->tkind &&
        (dst->tkind == MT_ARRAY || dst->tkind == MT_PTR || dst->tkind == MT_REF))
        return ro_compatible(dst->elem, src->elem);
    return 1;
}

/* volatile 方向：易失源不能流入非易失目标（非易失 → 易失允许）
 * 顶层标量读取得到值副本，可赋给非易失标量 */
static int vo_compatible(const struct mc_type *dst, const struct mc_type *src)
{
    if (!dst || !src) return 1;
    int sv = type_any_volatile(src), dv = type_any_volatile(dst);
    if (!sv || dv) return 1;
    if (src->tkind == MT_PRIMARY && src->name && is_basic_name(src->name) &&
        dst->tkind == MT_PRIMARY && dst->name && is_basic_name(dst->name))
        return 1;
    return 0;
}

static int elem_compatible(struct mc_sema *s, const struct mc_type *dst, const struct mc_type *src)
{
    if (!dst || !src) return 0;
    if (!ro_compatible(dst, src)) return 0;
    if (type_eq(dst, src)) return 1;
    if (is_error_type(s, dst) || is_error_type(s, src)) return 1;
    if (dst->tkind == MT_PRIMARY && src->tkind == MT_PRIMARY) {
        if (dst->resolved && src->resolved &&
            (dst->resolved == src->resolved || type_is_subclass(s, src, dst)))
            return 1;
        if (type_is_subclass(s, src, dst)) return 1;
    }
    return 0;
}

static int type_compatible(struct mc_sema *s, const struct mc_type *dst, const struct mc_type *src)
{
    if (is_error_type(s, dst) || is_error_type(s, src)) return 1;   /* 错误类型：不再级联 */
    if (!dst || !src) return 0;
    /* null 可赋给类 / 指针 / 引用 / 数组 */
    if (src->tkind == MT_PRIMARY && strcmp(src->name, "null") == 0)
        return dst->tkind == MT_PTR || dst->tkind == MT_REF ||
               dst->tkind == MT_ARRAY || dst->tkind == MT_PRIMARY;
    /* readonly：只读源不能流入可变目标 */
    if (!ro_compatible(dst, src)) return 0;
    /* volatile：易失源不能流入非易失目标 */
    if (!vo_compatible(dst, src)) return 0;
    /* 隐式用户定义转换（transform / from）：适用于任意形状（含 char[] ↔ String） */
    if (user_conv_exists(s, dst, src)) return 1;
    if (dst->tkind == MT_PRIMARY && src->tkind == MT_PRIMARY) {
        /* **类身份优先**：两侧都解析到类时按「同一类 / 子类或实现关系」判，
         * 源码名相同不代表兼容（不同 namespace 的同名类是两个不同的类，H5） */
        if (dst->resolved && src->resolved) {
            if (class_identity(dst->resolved) == class_identity(src->resolved)) {
                /* 同一泛型类的不同实例（`Box<s32>` vs `Box<s64>`）非同一类型
                 * 但两侧都解析到**同一个已具体化实例**时（跨库预编译实例：
                 * 消费侧写 `Holder<s32[]>`、库导出侧的类名已是 `Holder$As32`），
                 * 只有一侧带实参链 —— 身份已由 resolved 证明，直接放行 */
                if (dst->generics && src->generics) return generic_args_eq(dst, src);
                return 1;
            }
            if (type_is_subclass(s, src, dst)) return 1;
            return 0;
        }
        const char *dn = dst->name, *sn = src->name;
        if (strcmp(dn, sn) == 0) return 1;
        if (is_integer_name(dn) && is_integer_name(sn)) return 1;
        if (is_float_name(dn) && is_float_name(sn)) return 1;
        if (is_float_name(dn) && is_integer_name(sn)) return 1;
        /* 子类可赋给基类；实现类可赋给接口 */
        if (type_is_subclass(s, src, dst)) return 1;
        return 0;
    }
    /* **无元素类型的裸指针**（`memory::alloc` 的返回，等价 `void*`，规范 10.3）：
     * 只与指针/数组/引用相容（赋给标量报错） */
    if ((dst->tkind == MT_PTR && !dst->elem) || (src->tkind == MT_PTR && !src->elem)) {
        int dok = dst->tkind == MT_PTR || dst->tkind == MT_REF || dst->tkind == MT_ARRAY;
        int sok = src->tkind == MT_PTR || src->tkind == MT_REF || src->tkind == MT_ARRAY;
        return dok && sok;
    }
    /* 指针与引用在 ABI 上同为 8 字节地址：允许 T* 与 T& 互相赋值
     * `&x` 的静态形态取决于操作数是否为类实例（类 → T& 借用，基础类型 → T* 取地址），
     * 但二者语义一致（都是指向 x 的非拥有别名），故这里放行 */
    if (dst->tkind == MT_REF && src->tkind == MT_REF)
        return elem_compatible(s, dst->elem, src->elem);
    if (dst->tkind == MT_PTR && src->tkind == MT_PTR)
        return elem_compatible(s, dst->elem, src->elem);
    if ((dst->tkind == MT_PTR && src->tkind == MT_REF) ||
        (dst->tkind == MT_REF && src->tkind == MT_PTR))
        return elem_compatible(s, dst->elem, src->elem);
    /* 数组与裸指针在 ABI 上同为「元素首地址」：允许互相赋值（C 的数组退化 / 反向视图） */
    if ((dst->tkind == MT_PTR && src->tkind == MT_ARRAY) ||
        (dst->tkind == MT_ARRAY && src->tkind == MT_PTR))
        return type_eq(dst->elem, src->elem);
    if (dst->tkind == MT_PTR || dst->tkind == MT_REF || dst->tkind == MT_ARRAY)
        return type_eq(dst, src);
    return 0;
}

/* 泛型类型替换：把类型中的泛型参数名替换为实参类型
 * params = 类声明的泛型参数（mc_param 链，name 为参数名）
 * args   = 实例化的类型实参（mc_param 链，type 为实参类型） */
static struct mc_generics *subst_generics(const struct mc_generics *g,
                                          const struct mc_node *params, const struct mc_node *args);
static struct mc_type *subst_type(const struct mc_type *t,
                                  const struct mc_node *params, const struct mc_node *args)
{
    if (!t) return NULL;
    if (t->tkind == MT_PRIMARY) {
        int i = 0;
        for (const struct mc_node *p = params; p; p = p->next, i++) {
            struct mc_param *pa = (struct mc_param *)p;
            if (pa->name && strcmp(pa->name, t->name) == 0) {
                const struct mc_node *a = args;
                for (int j = 0; j < i && a; j++) a = a->next;
                if (a) {
                    struct mc_param *ap = (struct mc_param *)a;
                    if (ap->type) return ap->type;
                    return mk_primary(ap->name);   /* 类型实参以 name 承载 */
                }
                return NULL;
            }
        }
        /* 该类型本身是**泛型实例**（例如字段类型 `Box<T>`）：实参也要替换、并随类型带走
         * 直接 `return t` 时 `o.inner` 的类型里 `generics` 仍是**未替换的参数名**，
         * 后续 `.get()` 的替换条件虽成立却替换不出实参 → 返回类型仍是 `T`，表达式语境被判非数值
         * （特性 267：`o.inner.get() + 1` 误报 binary operator requires numeric operands） */
        if (t->generics && t->generics->params) {
            struct mc_type *r = (struct mc_type *)calloc(1, sizeof *r);
            r->base.kind = MCN_TYPE;
            r->tkind = t->tkind;
            r->name = t->name;
            r->is_readonly = t->is_readonly;
            r->is_volatile = t->is_volatile;
            r->generics = subst_generics(t->generics, params, args);
            return r;
        }
        return (struct mc_type *)t;
    }
    struct mc_type *ne = subst_type(t->elem, params, args);
    struct mc_type *r = (struct mc_type *)calloc(1, sizeof *r);
    r->base.kind = MCN_TYPE;
    r->tkind = t->tkind;
    r->elem = ne;
    r->is_readonly = t->is_readonly;
    r->is_volatile = t->is_volatile;
    r->generics = t->generics ? subst_generics(t->generics, params, args) : NULL;
    return r;
}

/* 替换泛型实例的**实参表**（`Box<T>` 的 `T` → 实参类型） */
static struct mc_generics *subst_generics(const struct mc_generics *g,
                                          const struct mc_node *params, const struct mc_node *args)
{
    if (!g) return NULL;
    struct mc_generics *ng = (struct mc_generics *)calloc(1, sizeof *ng);
    struct mc_node **tail = &ng->params;
    for (const struct mc_node *q = g->params; q; q = q->next) {
        struct mc_param *qp = (struct mc_param *)q;
        struct mc_param *np = (struct mc_param *)calloc(1, sizeof *np);
        np->base.kind = qp->base.kind;
        np->name = qp->name;
        np->type = subst_type(qp->type, params, args);
        *tail = (struct mc_node *)np;
        tail = &np->base.next;
    }
    return ng;
}

/* ---------- 符号表操作 ---------- */
static struct mc_sym *find_sym_top(struct mc_sema *s, const char *name);
static struct mc_sym *find_sym(struct mc_scope *s, const char *name)
{
    for (; s; s = s->parent) {
        /* 全局作用域：顶层声明要做**命名空间感知**的解析（规范 4/5，见 find_sym_top）
         * `owner` 只在全局作用域上设置，块作用域（局部变量）保持原有的按名查找 */
        if (s->owner) return find_sym_top(s->owner, name);
        for (struct mc_sym *sym = s->syms; sym; sym = sym->next)
            if (strcmp(sym->name, name) == 0) return sym;
    }
    return NULL;
}
static void add_sym(struct mc_scope *s, struct mc_sym *sym)
{
    sym->next = s->syms;
    s->syms = sym;
}
static struct mc_sym *new_sym(enum mc_sym_kind k, const char *name)
{
    struct mc_sym *sym = (struct mc_sym *)calloc(1, sizeof *sym);
    sym->kind = k;
    sym->name = name;
    return sym;
}

/* 内层声明遮蔽外层同名变量（--warnings）：同作用域重名由其它检查报错，不重复告警 */
static void warn_shadow_var(struct mc_sema *s, struct mc_scope *scope, const char *name, mc_src_loc loc)
{
    if (!g_warnings || !name || !scope) return;
    for (struct mc_sym *y = scope->syms; y; y = y->next)
        if (y->name && strcmp(y->name, name) == 0) return;
    struct mc_sym *found = find_sym(scope, name);
    if (found && found->kind == SYM_VAR)
        sema_warn(s, loc, "declaration of '%s' shadows an outer variable", name);
}

/* ---------- 命名空间：上下文 / 命名 / 可见性 / 解析（规范 4、5） ---------- */

static struct unit_ctx *unit_get(struct mc_sema *s, const struct mc_node *n, int create)
{
    for (struct unit_ctx *u = s->units; u; u = u->next)
        if (u->unit_id == n->unit_id) return u;
    if (!create) return NULL;
    struct unit_ctx *u = (struct unit_ctx *)calloc(1, sizeof *u);
    u->unit_id = n->unit_id;
    u->file = n->src_file ? n->src_file : "<unit>";
    u->next = s->units;
    s->units = u;
    return u;
}

static char *join_segs(char **segs, int upto)
{
    if (upto <= 0) return NULL;
    size_t n = 1;
    for (int i = 0; i < upto; i++) n += strlen(segs[i]) + 1;
    char *out = (char *)malloc(n);
    out[0] = 0;
    for (int i = 0; i < upto; i++) {
        if (i) strcat(out, ".");
        strcat(out, segs[i]);
    }
    return out;
}

/* 包路径 → 符号名片段（点换成 $，避免与标识符/其它路径撞名） */
static char *pkg_to_sym(const char *pkg)
{
    if (!pkg || !*pkg) return NULL;
    char *out = strdup(pkg);
    for (char *p = out; *p; p++) if (*p == '.') *p = '$';
    return out;
}

/* 顶层声明的**发射符号名**（限定名 mangle）；无 namespace（文件局部 / 入口）→ 保持源码名 */
static char *mangle_top(const char *pkg, const char *ns, const char *name)
{
    if (!ns) return strdup(name);
    char *p = pkg_to_sym(pkg);
    size_t n = strlen(ns) + strlen(name) + 4 + (p ? strlen(p) : 0);
    char *out = (char *)malloc(n);
    if (p) snprintf(out, n, "%s$%s$%s", p, ns, name);
    else snprintf(out, n, "%s$%s", ns, name);
    free(p);
    return out;
}

static int pkgeq(const char *a, const char *b)
{
    if (!a || !*a) return !b || !*b;
    return b && strcmp(a, b) == 0;
}

/* 设置本文件的 namespace —— `namespace X;`（普通）与 `library namespace X;`（库命名空间）共用
 * 一个文件只能属于一个 namespace（规范 5），两种声明形式混用同一名字由 nsrec 检查报错 */
static void set_unit_ns(struct mc_sema *s, struct unit_ctx *u, const char *nm, mc_src_loc loc)
{
    if (u->ns && strcmp(u->ns, nm) != 0)
        sema_err(s, loc, "file '%s' declares two different namespaces ('%s' and '%s'); "
                         "a file belongs to exactly one namespace (规范 5)", u->file, u->ns, nm);
    else if (!u->ns) u->ns = strdup(nm);
}

/* (pkg, ns) 是否存在（至少有一个顶层声明落在其中） */
static int ns_exists(struct mc_sema *s, const char *pkg, const char *ns)
{
    for (struct mc_sym *y = s->global->syms; y; y = y->next)
        if (y->ns && strcmp(y->ns, ns) == 0 && pkgeq(y->pkg, pkg)) return 1;
    return 0;
}

/* 顶层符号按 (pkg, ns, name) 精确查找（不看访问修饰符） */
static struct mc_sym *find_sym_q(struct mc_sema *s, const char *pkg, const char *ns, const char *name)
{
    for (struct mc_sym *y = s->global->syms; y; y = y->next)
        if (y->ns && ns && strcmp(y->ns, ns) == 0 && pkgeq(y->pkg, pkg) && strcmp(y->name, name) == 0)
            return y;
    return NULL;
}

/* 包前缀匹配（IMP_PKG_ALL：`import a.b.**;` 覆盖 a.b 及其子包） */
static int pkg_prefix(const char *pkg, const char *prefix)
{
    if (!prefix || !*prefix) return 1;
    if (!pkg) return 0;
    size_t n = strlen(prefix);
    return strncmp(pkg, prefix, n) == 0 && (pkg[n] == 0 || pkg[n] == '.');
}

/* 访问修饰符判定（规范 5 + 6.2），**顶层声明与类成员共用同一份判定**：
 *   无 namespace      → 文件局部，只有同一文件能引用
 *   public            → 任何文件
 *   private           → 同一 namespace
 *   self              → 同一文件
 *   无修饰符           → 同一 package
 * 成员用**声明所在类**的 pkg / ns / 文件作为「声明方」（见 member_visible_from） */
static int access_visible_from(enum mc_access access, const char *pkg, const char *ns,
                               const char *decl_file, const struct unit_ctx *u)
{
    if (!u) return 1;   /* 无上下文（理论不发生）：保持旧行为 */
    if (!ns) return decl_file && u->file && strcmp(decl_file, u->file) == 0;
    if (access == MA_PUBLIC) return 1;
    if (access == MA_SELF)
        return decl_file && u->file && strcmp(decl_file, u->file) == 0;
    if (access == MA_PRIVATE) return u->ns && strcmp(ns, u->ns) == 0;
    return pkgeq(pkg, u->pkg);
}

static int sym_visible_from(struct mc_sema *s, const struct mc_sym *y, const struct unit_ctx *u)
{
    (void)s;
    return access_visible_from(y->access, y->pkg, y->ns, y->decl_file, u);
}

/* 两个顶层符号是否同一**命名空间身份**（pkg + ns）；同一身份下的同名多声明是
 * **重载**（非歧义）；不同身份的同名才按「多 import 歧义」处理 */
static int same_ns_ident(const struct mc_sym *a, const struct mc_sym *b)
{
    if (!a || !b || !a->ns || !b->ns) return 0;
    return strcmp(a->ns, b->ns) == 0 && pkgeq(a->pkg, b->pkg);
}

/* 两个**顶层函数**是否处在同一个重载作用域：
 *   - 命名空间函数：(pkg, ns, name) 相同（不同文件同 pkg/ns 视为同一集合）
 *   - 文件局部函数：(decl_file, name) 相同（不同文件互不影响） */
static int func_same_scope(const struct mc_sym *a, const struct mc_sym *b)
{
    if (!a || !b || !a->name || !b->name) return 0;
    if (strcmp(a->name, b->name) != 0) return 0;
    if (a->ns || b->ns) {
        if (!a->ns || !b->ns) return 0;
        if (strcmp(a->ns, b->ns) != 0) return 0;
        return pkgeq(a->pkg, b->pkg);
    }
    if (a->decl_file == b->decl_file) return 1;
    return a->decl_file && b->decl_file && strcmp(a->decl_file, b->decl_file) == 0;
}

/* 诊断里候选按**声明顺序**列：先文件（字符串序），再行/列 */
static int func_decl_before(const struct mc_sym *a, const struct mc_sym *b)
{
    const struct mc_node *na = a ? a->node : NULL;
    const struct mc_node *nb = b ? b->node : NULL;
    if (!na || !nb) return 0;
    const char *fa = na->src_file ? na->src_file : "";
    const char *fb = nb->src_file ? nb->src_file : "";
    int c = strcmp(fa, fb);
    if (c != 0) return c < 0;
    if (na->loc.line != nb->loc.line) return na->loc.line < nb->loc.line;
    return na->loc.col < nb->loc.col;
}

/* 顶层名字解析（规范 4/5）：当前 namespace → import 列表 → 本文件的文件局部声明
 * 命中多个互不相同的候选（多重 import 重名）→ 置 s->ambiguous 并返回 NULL */
static struct mc_sym *find_sym_top(struct mc_sema *s, const char *name)
{
    struct unit_ctx *u = s->uctx;
    if (!u) {
        for (struct mc_sym *y = s->global->syms; y; y = y->next)
            if (strcmp(y->name, name) == 0) return y;
        return NULL;
    }
    /* 1) 当前 namespace 的成员 */
    if (u->ns) {
        struct mc_sym *y = find_sym_q(s, u->pkg, u->ns, name);
        if (y && sym_visible_from(s, y, u)) return y;
    }
    /* 2) import 列表（`.**` 可能同时命中多个命名空间 → 逐个比对，多于一个即歧义） */
    struct mc_sym *hit = NULL;
    int multi = 0;   /* 命中**不同命名空间身份**的同名 → 歧义；同一身份的多声明是重载 */
    for (struct import_ent *e = u->imports; e; e = e->next) {
        for (struct mc_sym *q = s->global->syms; q; q = q->next) {
            if (!q->ns || strcmp(q->name, name) != 0) continue;
            int matches = 0;
            if (e->kind == IMP_MEMBER)
                matches = e->member && strcmp(e->member, name) == 0 &&
                          pkgeq(q->pkg, e->pkg) && e->ns && strcmp(q->ns, e->ns) == 0;
            else if (e->kind == IMP_MEMBERS)
                matches = pkgeq(q->pkg, e->pkg) && e->ns && strcmp(q->ns, e->ns) == 0;
            else if (e->kind == IMP_PKG_ALL)
                matches = pkg_prefix(q->pkg, e->pkg);
            if (!matches) continue;
            if (!sym_visible_from(s, q, u)) continue;
            e->used = 1;
            if (!hit) hit = q;
            else if (!same_ns_ident(hit, q)) multi = 1;
        }
    }
    if (multi) { s->ambiguous = 1; return NULL; }
    if (hit) return hit;
    /* 3) 本文件的文件局部声明（无 namespace） */
    for (struct mc_sym *y = s->global->syms; y; y = y->next)
        if (!y->ns && y->decl_file && u->file && strcmp(y->decl_file, u->file) == 0 &&
            strcmp(y->name, name) == 0) return y;
    return NULL;
}

/* 限定名 `ns::name`（规范 4.2/8）：命名空间需对本文件可见（自身 namespace，或被 import 引入）
 * `not_visible` 用于区分「命名空间里没有这个名字」与「有但访问修饰符不允许」 */
static struct mc_sym *find_sym_qual(struct mc_sema *s, const char *ns, const char *name, int *not_visible)
{
    if (not_visible) *not_visible = 0;
    struct unit_ctx *u = s->uctx;
    if (!u || !ns) return NULL;
    /* 多段限定 `a.b.c::name`：拆成 package=a.b / namespace=c
     * 与「命名空间需对本文件可见」一致：自身 namespace 或 import 覆盖该包/命名空间 */
    if (strchr(ns, '.')) {
        char pkg[512];
        snprintf(pkg, sizeof pkg, "%s", ns);
        char *dot = strrchr(pkg, '.');
        *dot = 0;
        const char *nsn = dot + 1;
        int vis = 0;
        if (u->ns && strcmp(u->ns, nsn) == 0 && u->pkg && pkgeq(u->pkg, pkg)) vis = 1;
        for (struct import_ent *e = u->imports; e && !vis; e = e->next) {
            if ((e->kind == IMP_NS || e->kind == IMP_MEMBERS) && e->ns && strcmp(e->ns, nsn) == 0 &&
                e->pkg && (pkgeq(e->pkg, pkg) || pkgeq(pkg, e->pkg)))
                vis = 1;
            else if (e->kind == IMP_PKG_ALL && e->pkg && pkg_prefix(pkg, e->pkg))
                vis = 1;
            else if (e->kind == IMP_MEMBER && e->member && strcmp(e->member, name) == 0 &&
                     e->ns && strcmp(e->ns, nsn) == 0 && e->pkg &&
                     (pkgeq(e->pkg, pkg) || pkgeq(pkg, e->pkg)))
                vis = 1;
        }
        if (!vis) {
            if (not_visible) *not_visible = 1;
            return NULL;
        }
        struct mc_sym *y = find_sym_q(s, pkg, nsn, name);
        int multi = 0;
        if (!y) {
            for (struct mc_sym *q = s->global->syms; q; q = q->next)
                if (q->ns && strcmp(q->ns, nsn) == 0 && q->name && strcmp(q->name, name) == 0 &&
                    q->pkg && pkg_prefix(q->pkg, pkg)) {
                    if (!y) y = q;
                    else if (!pkgeq(y->pkg, q->pkg)) multi = 1;   /* 不同包 = 不同身份 → 歧义 */
                }
            if (multi) { s->ambiguous = 1; return NULL; }
        }
        if (y && !sym_visible_from(s, y, u)) {
            if (not_visible) *not_visible = 1;
            return NULL;
        }
        return y;
    }
    struct mc_sym *hit = NULL;
    int multi = 0;   /* 不同命名空间身份 → 歧义；同一身份的多声明是重载 */
    int saw_invisible = 0;
    /* 候选包路径：自身 namespace + 各 import 覆盖到的同名 namespace */
    const char *pkgs[64];
    int npkg = 0;
    if (u->ns && strcmp(u->ns, ns) == 0 && npkg < 64) pkgs[npkg++] = u->pkg;
    for (struct import_ent *e = u->imports; e && npkg < 64; e = e->next) {
        if (e->kind == IMP_NS || e->kind == IMP_MEMBERS) {
            if (e->ns && strcmp(e->ns, ns) == 0) pkgs[npkg++] = e->pkg;
        } else if (e->kind == IMP_PKG_ALL) {
            pkgs[npkg++] = e->pkg;   /* 前缀匹配，逐个查（同一前缀下可能有多包） */
        } else if (e->kind == IMP_MEMBER) {
            if (e->ns && strcmp(e->ns, ns) == 0 && e->member && strcmp(e->member, name) == 0)
                pkgs[npkg++] = e->pkg;
        }
    }
    for (int i = 0; i < npkg; i++) {
        /* IMP_PKG_ALL 候选是「前缀」，非精确包名；两种查法都试 */
        struct mc_sym *y = find_sym_q(s, pkgs[i], ns, name);
        if (!y) {
            for (struct mc_sym *q = s->global->syms; q; q = q->next)
                if (q->ns && strcmp(q->ns, ns) == 0 && pkg_prefix(q->pkg, pkgs[i]) &&
                    strcmp(q->name, name) == 0) { y = q; break; }
        }
        if (!y) continue;
        if (!hit) hit = y;
        else if (!same_ns_ident(hit, y)) multi = 1;
        if (!sym_visible_from(s, y, u)) saw_invisible = 1;
    }
    if (multi) { s->ambiguous = 1; if (not_visible) *not_visible = 0; return NULL; }
    if (hit)
        for (struct import_ent *e = u->imports; e; e = e->next) {
            if ((e->kind == IMP_NS || e->kind == IMP_MEMBERS) && e->ns && strcmp(e->ns, ns) == 0 &&
                (hit->pkg == e->pkg || (hit->pkg && e->pkg && strcmp(hit->pkg, e->pkg) == 0)))
                e->used = 1;
            else if (e->kind == IMP_PKG_ALL && hit->pkg && e->pkg && pkg_prefix(hit->pkg, e->pkg))
                e->used = 1;
            else if (e->kind == IMP_MEMBER && e->member && hit->name && strcmp(e->member, hit->name) == 0 &&
                     e->ns && hit->ns && strcmp(e->ns, e->ns) == 0)
                e->used = 1;
        }
    if (hit && !sym_visible_from(s, hit, u)) {
        if (not_visible) *not_visible = 1;
        return NULL;
    }
    if (!hit && saw_invisible && not_visible) *not_visible = 1;
    return hit;
}

/* ---------- 顶层函数重载的调用候选 ---------- */
#define SEMA_MAX_FUNC_CANDS 64

struct func_cands {
    struct mc_sym *syms[SEMA_MAX_FUNC_CANDS];
    int n;
    int overflow;
    int ambiguous;   /* 不同命名空间身份的同名候选 → 歧义（同一身份的多声明是重载） */
};

static void func_cand_add(struct func_cands *fc, struct mc_sym *y)
{
    if (!y) return;
    for (int i = 0; i < fc->n; i++) {
        if (fc->syms[i] == y) return;
        /* 同作用域 + 同签名的重复声明已在声明处报错：候选里只留一个，
         * 避免调用点再附送「歧义」（设计 §2 的重复规则是声明错误，非重载） */
        if (y->kind == SYM_FUNC && fc->syms[i]->kind == SYM_FUNC &&
            func_same_scope(fc->syms[i], y) &&
            sig_key_eq(((const struct mc_member *)fc->syms[i]->node)->sig_text,
                       ((const struct mc_member *)y->node)->sig_text))
            return;
    }
    if (fc->n >= SEMA_MAX_FUNC_CANDS) { fc->overflow = 1; return; }
    fc->syms[fc->n++] = y;
}

/* 非限定名 `f(...)` 的候选（设计 §3）：当前 namespace → import（member / 通配 / 包前缀）
 * → 本文件的文件局部声明；同一 (pkg,ns,name) 的全部重载一起进候选
 * **不同命名空间**同名才置 ambiguous（沿用既有「多 import 歧义」诊断） */
static void collect_func_cands_ident(struct mc_sema *s, const char *name, struct func_cands *fc)
{
    struct unit_ctx *u = s->uctx;
    if (!u) {
        for (struct mc_sym *y = s->global->syms; y; y = y->next)
            if (y->name && strcmp(y->name, name) == 0) func_cand_add(fc, y);
        return;
    }
    /* 1) 当前 namespace 的同名声明 */
    int any = 0;
    for (struct mc_sym *y = s->global->syms; y; y = y->next) {
        if (!y->ns || !y->name || strcmp(y->name, name) != 0) continue;
        if (!u->ns || strcmp(y->ns, u->ns) != 0) continue;
        if (!pkgeq(y->pkg, u->pkg)) continue;
        if (!sym_visible_from(s, y, u)) continue;
        func_cand_add(fc, y);
        any = 1;
    }
    if (any) return;
    /* 2) import 列表 */
    for (struct import_ent *e = u->imports; e; e = e->next) {
        for (struct mc_sym *q = s->global->syms; q; q = q->next) {
            if (!q->ns || !q->name || strcmp(q->name, name) != 0) continue;
            int matches = 0;
            if (e->kind == IMP_MEMBER)
                matches = e->member && strcmp(e->member, name) == 0 &&
                          pkgeq(q->pkg, e->pkg) && e->ns && strcmp(q->ns, e->ns) == 0;
            else if (e->kind == IMP_MEMBERS)
                matches = pkgeq(q->pkg, e->pkg) && e->ns && strcmp(q->ns, e->ns) == 0;
            else if (e->kind == IMP_PKG_ALL)
                matches = pkg_prefix(q->pkg, e->pkg);
            if (!matches) continue;
            if (!sym_visible_from(s, q, u)) continue;
            e->used = 1;
            func_cand_add(fc, q);
        }
    }
    if (fc->n > 0) {
        for (int i = 1; i < fc->n; i++)
            if (!same_ns_ident(fc->syms[0], fc->syms[i])) fc->ambiguous = 1;
        return;
    }
    /* 3) 本文件的文件局部声明 */
    for (struct mc_sym *y = s->global->syms; y; y = y->next)
        if (!y->ns && y->decl_file && u->file && strcmp(y->decl_file, u->file) == 0 &&
            y->name && strcmp(y->name, name) == 0)
            func_cand_add(fc, y);
}

/* 限定名 `ns::f(...)` / `ns.f(...)` 的候选（设计 §3）：复用 find_sym_qual 的
 * 命名空间可见性与歧义判定，再把命中的**同一命名空间身份**下的全部同名声明收进来 */
static void collect_func_cands_qual(struct mc_sema *s, const char *ns, const char *name,
                                    int *not_visible, struct func_cands *fc)
{
    if (not_visible) *not_visible = 0;
    s->ambiguous = 0;
    int nv = 0;
    struct mc_sym *hit = find_sym_qual(s, ns, name, &nv);
    if (s->ambiguous) { fc->ambiguous = 1; return; }
    if (!hit) { if (not_visible) *not_visible = nv; return; }
    struct unit_ctx *u = s->uctx;
    for (struct mc_sym *q = s->global->syms; q; q = q->next) {
        if (!q->ns || !q->name || strcmp(q->name, name) != 0) continue;
        if (strcmp(q->ns, hit->ns) != 0) continue;
        if (!pkgeq(q->pkg, hit->pkg)) continue;
        if (!sym_visible_from(s, q, u)) continue;
        func_cand_add(fc, q);
    }
    if (fc->n == 0) func_cand_add(fc, hit);
}

/* 是否存在同名的、但本文件看不到的顶层声明（用于区分「未定义」与「不可见」） */
static int vis_hidden(struct mc_sema *s, const char *name)
{
    for (struct mc_sym *y = s->global->syms; y; y = y->next)
        if (strcmp(y->name, name) == 0 && !sym_visible_from(s, y, s->uctx)) return 1;
    return 0;
}

/* 名字存在但当前文件看不到时的诊断后缀（返回静态缓冲；紧跟其后的错误打印使用） */
static const char *vis_hint(struct mc_sema *s, const char *name)
{
    static char buf[400];
    struct unit_ctx *u = s->uctx;
    for (struct mc_sym *y = s->global->syms; y; y = y->next) {
        if (strcmp(y->name, name) != 0) continue;
        if (sym_visible_from(s, y, u)) continue;
        if (!y->ns) {
            snprintf(buf, sizeof buf,
                     " ('%s' is file-local: declared in %s without a namespace; give it a namespace — 规范 5)",
                     name, y->decl_file ? y->decl_file : "another file");
        } else if (y->access == MA_SELF) {
            snprintf(buf, sizeof buf, " ('%s' is 'self' (file-private) and declared in %s)",
                     name, y->decl_file ? y->decl_file : "another file");
        } else if (y->access == MA_PRIVATE) {
            snprintf(buf, sizeof buf,
                     " ('%s' is 'private' to namespace '%s': only files of that namespace may use it — 规范 6.2)",
                     name, y->ns);
        } else {
            snprintf(buf, sizeof buf,
                     " ('%s' has no access modifier (same-package only): declared in namespace '%s' of package '%s', "
                     "but this file's package is '%s'; mark it 'public' or import from the same package — 规范 6.2)",
                     name, y->ns, y->pkg ? y->pkg : "<none>", (u && u->pkg) ? u->pkg : "<none>");
        }
        return buf;
    }
    return "";
}

/* 名字**可见**（访问修饰符允许）但当前文件没有把它引入作用域 —— 例如只 `import demo.util;`
 * 而没有 `import demo.util::only;` / `import demo.util::*;`；提示怎么引用它 */
static const char *scope_hint(struct mc_sema *s, const char *name)
{
    static char buf[400];
    for (struct mc_sym *y = s->global->syms; y; y = y->next) {
        if (strcmp(y->name, name) != 0) continue;
        if (!y->ns) continue;                                  /* 文件局部：由 vis_hint 说明 */
        if (!sym_visible_from(s, y, s->uctx)) continue;        /* 不可见：由 vis_hint 说明 */
        if (y->ns && s->uctx && s->uctx->ns && strcmp(y->ns, s->uctx->ns) == 0) continue;  /* 本命名空间：早该解析到 */
        char path[256];
        snprintf(path, sizeof path, "%s%s%s", y->pkg ? y->pkg : "",
                 (y->pkg && *y->pkg) ? "." : "", y->ns);
        snprintf(buf, sizeof buf,
                 " (declared in namespace '%s'%s%s%s; import it ('import %s::%s;') or use '%s::%s')",
                 y->ns, y->pkg ? " of package '" : "", y->pkg ? y->pkg : "", y->pkg ? "'" : "",
                 path, name, y->ns, name);
        return buf;
    }
    return "";
}

/* 编辑距离（截断到 limit 以上直接返回 limit+1，省 DP） */
static int edit_distance_capped(const char *a, const char *b, int limit)
{
    int la = a ? (int)strlen(a) : 0, lb = b ? (int)strlen(b) : 0;
    if (la > 96 || lb > 96) return limit + 1;
    if (abs(la - lb) > limit) return limit + 1;
    int prev[100], cur[100];
    for (int j = 0; j <= lb; j++) prev[j] = j;
    for (int i = 1; i <= la; i++) {
        cur[0] = i;
        int row_min = cur[0];
        for (int j = 1; j <= lb; j++) {
            int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            int v = prev[j - 1] + cost;
            if (prev[j] + 1 < v) v = prev[j] + 1;
            if (cur[j - 1] + 1 < v) v = cur[j - 1] + 1;
            cur[j] = v;
            if (v < row_min) row_min = v;
        }
        if (row_min > limit) return limit + 1;
        for (int j = 0; j <= lb; j++) prev[j] = cur[j];
    }
    return prev[lb];
}

/* 未解析到名字时若存在**近似拼写**的可见名字，给出建议（编辑距离 ≤2） */
static const char *typo_hint(struct mc_sema *s, const char *name)
{
    static char buf[256];
    if (!name || !*name || strlen(name) < 3) return "";
    const char *best = NULL;
    int bestd = 3;
    for (struct mc_sym *y = s->global ? s->global->syms : NULL; y; y = y->next) {
        if (!y->name || strcmp(y->name, name) == 0) continue;
        if (!sym_visible_from(s, y, s->uctx)) continue;
        int d = edit_distance_capped(name, y->name, 2);
        if (d < bestd) { bestd = d; best = y->name; }
    }
    for (struct mc_scope *sc = s->cur; sc; sc = sc->parent)
        for (struct mc_sym *y = sc->syms; y; y = y->next) {
            if (!y->name || strcmp(y->name, name) == 0) continue;
            int d = edit_distance_capped(name, y->name, 2);
            if (d < bestd) { bestd = d; best = y->name; }
        }
    if (!best || bestd > 2) return "";
    snprintf(buf, sizeof buf, " (did you mean '%s'?)", best);
    return buf;
}

/* 成员名拼写建议（沿父类链，编辑距离 ≤2） */
static const char *member_typo_hint(struct mc_sema *s, struct mc_class *cls, const char *name)
{
    static char buf[256];
    if (!cls || !name || strlen(name) < 3) return "";
    /* `setX` 是注解/`final` 字段的**生成 setter**：用户写 `setY` 的真实原因是 Y 只读，
     * setter 一族不给拼写建议：建议名会指向另一个字段 */
    if (strncmp(name, "set", 3) == 0) return "";
    const char *best = NULL;
    int bestd = 3;
    for (struct mc_class *c = cls; c; c = class_parent_view(s, c)) {
        for (const struct mc_node *m = c->members; m; m = m->next) {
            const char *mn = NULL;
            if (m->kind == MCN_FIELD || m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR)
                mn = ((const struct mc_member *)m)->name;
            else if (m->kind == MCN_ENUM_CONST)
                mn = ((const struct mc_enum_const *)m)->name;
            if (!mn || strcmp(mn, name) == 0) continue;
            int d = edit_distance_capped(name, mn, 2);
            if (d < bestd) { bestd = d; best = mn; }
        }
    }
    if (!best || bestd > 2) return "";
    snprintf(buf, sizeof buf, " (did you mean '%s'?)", best);
    return buf;
}

/* 枚举常量拼写建议（沿 extends 链，编辑距离 ≤2） */
static const char *enum_const_typo_hint(struct mc_sema *s, struct mc_class *ec, const char *name)
{
    static char buf[256];
    if (!ec || !name || strlen(name) < 2) return "";
    const char *best = NULL;
    int bestd = 3;
    for (struct mc_class *c = ec; c; c = class_parent_view(s, c))
        for (const struct mc_node *m = c->members; m; m = m->next) {
            if (m->kind != MCN_ENUM_CONST) continue;
            const char *cn = ((const struct mc_enum_const *)m)->name;
            if (!cn || strcmp(cn, name) == 0) continue;
            int d = edit_distance_capped(name, cn, 2);
            if (d < bestd) { bestd = d; best = cn; }
        }
    if (!best || bestd > 2) return "";
    snprintf(buf, sizeof buf, " (did you mean '%s'?)", best);
    return buf;
}

/* 命名空间成员拼写建议（import 成员名，编辑距离 ≤2） */
static const char *ns_member_typo_hint(struct mc_sema *s, const char *ns, const char *name)
{
    static char buf[256];
    if (!s || !s->global || !ns || !name || strlen(name) < 3) return "";
    const char *best = NULL;
    int bestd = 3;
    for (struct mc_sym *y = s->global->syms; y; y = y->next) {
        if (!y->ns || strcmp(y->ns, ns) != 0 || !y->name || strcmp(y->name, name) == 0) continue;
        int d = edit_distance_capped(name, y->name, 2);
        if (d < bestd) { bestd = d; best = y->name; }
    }
    if (!best || bestd > 2) return "";
    snprintf(buf, sizeof buf, " (did you mean '%s'?)", best);
    return buf;
}

/* import 路径拼写建议：在「已知命名空间路径」与「命名空间::成员」里找编辑距离 ≤2 的（≤2 段时） */
static const char *import_path_typo_hint(struct mc_sema *s, const char *path)
{
    static char buf[300];
    if (!s || !s->global || !path || !*path) return "";
    if (strlen(path) < 3 || strlen(path) > 120) return "";
    char best[200] = {0};           /* **拷贝**：cand 是循环内局部缓冲 */
    int bestd = 3;
    for (struct mc_sym *y = s->global->syms; y; y = y->next) {
        if (!y->ns) continue;
        char cand[200];
        if (y->pkg && *y->pkg) snprintf(cand, sizeof cand, "%s.%s", y->pkg, y->ns);
        else snprintf(cand, sizeof cand, "%s", y->ns);
        int d = edit_distance_capped(path, cand, 2);
        if (d < bestd) { bestd = d; snprintf(best, sizeof best, "%s", cand); }
    }
    if (!best[0] || bestd > 2) return "";
    snprintf(buf, sizeof buf, " (did you mean '%s'?)", best);
    return buf;
}

/* 命名空间名拼写建议（按 ns 名找最近；用于 `namespace 'X' of package 'Y' is not declared`） */
static const char *ns_name_typo_hint(struct mc_sema *s, const char *name)
{
    static char buf[256];
    if (!s || !s->global || !name || strlen(name) < 2) return "";
    const char *best = NULL;
    int bestd = 3;
    for (struct mc_sym *y = s->global->syms; y; y = y->next) {
        if (!y->ns || strcmp(y->ns, name) == 0) continue;
        int d = edit_distance_capped(name, y->ns, 2);
        if (d < bestd) { bestd = d; best = y->ns; }
    }
    if (!best || bestd > 2) return "";
    snprintf(buf, sizeof buf, " (did you mean '%s'?)", best);
    return buf;
}

/* 注解名拼写建议：全局注解符号（内置 @Getter/@Setter/@Data 与已加载的用户注解）里找最近名 */
static const char *annot_name_typo_hint(struct mc_sema *s, const char *name)
{
    static char buf[256];
    if (!s || !s->global || !name || strlen(name) < 3) return "";
    const char *best = NULL;
    int bestd = 3;
    for (struct mc_sym *y = s->global->syms; y; y = y->next) {
        if (y->kind != SYM_ANNOT || !y->name || strcmp(y->name, name) == 0) continue;
        int d = edit_distance_capped(name, y->name, 2);
        if (d < bestd) { bestd = d; best = y->name; }
    }
    if (!best || bestd > 2) return "";
    snprintf(buf, sizeof buf, " (did you mean '@%s'?)", best);
    return buf;
}

/* 未解析到名字时的统一诊断后缀：不可见 → 说清原因；可见但未引入作用域 → 说清怎么引用
 * 都非 → 若存在近似拼写的可见名字，给出拼写建议 */
static const char *name_hint(struct mc_sema *s, const char *name)
{
    const char *h = vis_hint(s, name);
    if (h && *h) return h;
    h = scope_hint(s, name);
    if (h && *h) return h;
    return typo_hint(s, name);
}

/* 顶层声明登记命名空间身份 + 发射符号名（collect_top 用） */
/* 文件局部符号名（规范 5）：无 namespace 的声明只在**本文件**可见，两个文件可以各自定义同名的
 * `helper` —— 但两条声明最终发射到**同一个目标文件**，故加文件名词干前缀
 * `<stem>$<name>` 区分；不加前缀会撞成同一个符号
 * `main` 例外：保持裸名（入口约定，也便于调试） */
/* 文件词干的覆盖表：驱动层为同名输入文件分配带路径哈希后缀的词干 */
static char **g_stem_files = NULL;
static char **g_stem_names = NULL;
static int g_stem_n = 0;
static int g_stem_cap = 0;

void mc_sema_set_file_stem(const char *file, const char *stem)
{
    if (!file || !stem) return;
    for (int i = 0; i < g_stem_n; i++)
        if (strcmp(g_stem_files[i], file) == 0) {
            free(g_stem_names[i]);
            g_stem_names[i] = strdup(stem);
            return;
        }
    if (g_stem_n == g_stem_cap) {
        int nc = g_stem_cap ? g_stem_cap * 2 : 16;
        char **nf = (char **)realloc(g_stem_files, (size_t)nc * sizeof *nf);
        if (!nf) return;
        g_stem_files = nf;
        char **nn = (char **)realloc(g_stem_names, (size_t)nc * sizeof *nn);
        if (!nn) return;
        g_stem_names = nn;
        g_stem_cap = nc;
    }
    g_stem_files[g_stem_n] = strdup(file);
    g_stem_names[g_stem_n] = strdup(stem);
    g_stem_n++;
}

/* 文件词干（mangle 规则）：去目录 → 只剥结尾 `.mortise` → 非字母数字换 `_` →
 * 空则为 `unit` → 首字符是数字时前置 `_`；有覆盖值时直接用覆盖值 */
void mc_file_stem(const char *file, char *buf, size_t bufn)
{
    if (file) {
        for (int i = 0; i < g_stem_n; i++)
            if (strcmp(g_stem_files[i], file) == 0) {
                snprintf(buf, bufn, "%s", g_stem_names[i]);
                return;
            }
    }
    const char *base = file ? file : "unit";
    for (const char *q = base; *q; q++) if (*q == '/') base = q + 1;   /* 去目录 */
    size_t blen = strlen(base);
    /* 只去掉结尾的 `.mortise`（**非**在第一个点处截断）；`my.a.mortise` 与
     * `my.b.mortise` 会得到同一个前缀 `my`，两条文件局部声明又会撞同一个符号 */
    if (blen > 8 && strcmp(base + blen - 8, ".mortise") == 0) blen -= 8;
    size_t k = 0;
    for (size_t i = 0; i < blen && k + 1 < bufn; i++) {
        char c = base[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_';
        buf[k++] = ok ? c : '_';   /* 其余字符（点/连字符/空格…）换成 '_'，符号名里不含它们 */
    }
    if (k == 0) { snprintf(buf, bufn, "unit"); return; }
    /* 符号名以数字开头时：`9x.mortise` 的词干 mangle 成 `9x$helper` 后内置汇编器
     * 报 `undefined symbol ''` → 首位是数字时前置 '_' */
    if (buf[0] >= '0' && buf[0] <= '9' && k + 1 < bufn) {
        memmove(buf + 1, buf, k + 1);
        buf[0] = '_';
        k++;
    }
    buf[k] = '\0';
}

static char *filelocal_symname(const char *file, const char *name)
{
    char stem[240];
    mc_file_stem(file, stem, sizeof stem);
    size_t n = strlen(stem) + strlen(name) + 2;
    char *out = (char *)malloc(n);
    snprintf(out, n, "%s$%s", stem, name);
    return out;
}

static void set_decl_namespace(struct mc_sema *s, struct mc_sym *sym, enum mc_access access)
{
    struct unit_ctx *u = unit_get(s, sym->node, 0);
    sym->ns = u ? u->ns : NULL;
    sym->pkg = u ? u->pkg : NULL;
    sym->decl_file = u ? u->file : NULL;
    sym->access = access;
    sym->symname = mangle_top(sym->pkg, sym->ns, sym->name);
    /* export / extern 的发射符号固定为简单名（规范 19） */
    if (sym->kind == SYM_FUNC && sym->node && sym->node->kind == MCN_METHOD) {
        const struct mc_member *fm = (const struct mc_member *)sym->node;
        if ((fm->is_export || fm->is_extern) && sym->name) {
            free((void *)sym->symname);
            sym->symname = strdup(sym->name);
            return;
        }
    }
    if (sym->kind == SYM_VAR && sym->node && sym->node->kind == MCN_GLOBAL) {
        const struct mc_global *gm = (const struct mc_global *)sym->node;
        if ((gm->is_export || gm->is_extern) && sym->name) {
            free((void *)sym->symname);
            sym->symname = strdup(sym->name);
            return;
        }
    }
    /* 文件局部声明加文件名前缀（不同文件可同名共存，规范 5）；`main` 保持裸名（入口）
     * **类与函数同规**：无 namespace 的类也是文件局部的，同样会撞符号
     * （早先只给函数加前缀，故两个文件的同名文件局部类只能报重复声明） */
    if ((sym->kind == SYM_FUNC || sym->kind == SYM_CLASS ||
         (sym->kind == SYM_VAR && sym->node && sym->node->kind == MCN_GLOBAL)) &&
        !sym->ns && sym->name && strcmp(sym->name, "main") != 0) {
        free((void *)sym->symname);
        sym->symname = filelocal_symname(sym->decl_file, sym->name);
    }
}

/* 在类中查找字段/方法 */
/* 按类名查找类声明（全局作用域） */
static struct mc_class *find_class_by_name(struct mc_sema *s, const char *name)
{
    struct mc_sym *cs = find_sym(s->global, name);
    if (cs && cs->kind == SYM_CLASS) return (struct mc_class *)cs->node;
    return NULL;
}

/* 按**限定符号名**查外部类：两个库各导出同名泛型类时，裸名键（`Box$s32`）会歧义，
 * 而符号名（`demo$aa$aalib$Box$s32`）唯一 */
static struct mc_class *find_class_by_symname(struct mc_sema *s, const char *sym)
{
    if (!sym) return NULL;
    for (struct mc_sym *y = s->global->syms; y; y = y->next)
        if (y->kind == SYM_CLASS && y->symname && strcmp(y->symname, sym) == 0)
            return (struct mc_class *)y->node;
    return NULL;
}

/* 泛型实例化键：用于消费侧在库元数据里查找**已预编译**的实例化
 *
 * 命名规则与**生产侧构造实例类名**的那条路径一致 —— 即 `codegen.c` 的
 * `mangle_ident_into`（`mangle_class_name` 用它拼类名），而非
 * `mangle_type_into`（那条只用于元数据里的**源码名**，例如字段类型）
 * 差别在类实参：生产侧写**限定身份**（`Holder$demo$two$ltwo$Base`），
 * 取源码名（`Holder$Base`）时库明明预编译过也查不到，报
 * 「library was compiled without this instantiation」
 * 故此处对「已解析的类」同样取 `resolved->symname` */
/* 泛型实例的**嵌套深度**：`Box<Box<…<s32>>>` 每层都会让 codegen 的实例名
 * mangle 增长（每层 ~4+ 字节），而 codegen 的 mangling 缓冲是 256 字节 ⇒
 * ≥64 层时不同实例名被**截断成同一个**，内置汇编器报出误导性的
 * `elf assemble failed: duplicate symbol '…Box$Box…'`；在语义
 * 阶段给出明确上限（48 层，留 25% 余量） */
#define MC_GENERIC_NEST_MAX 48

static int generic_nest_depth(const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY || !t->generics) return 1;
    int best = 0;
    for (const struct mc_node *a = t->generics->params; a; a = a->next) {
        int d = generic_nest_depth(((const struct mc_param *)a)->type);
        if (d > best) best = d;
    }
    return best + 1;
}

/* home = 产出「外层实例」的库规范路径：嵌套实参的实例键规则取决于它**在产出库里是本地实例
 * 还是依赖库实例**（生产侧 mangle_ident_into 分别拼源码名 / 完整符号名）；同一库判定用
 * 外部类的 `base.src_file`（lib.c 把它设为库规范路径） */
static void mangle_inst_key(const struct mc_type *t, char *buf, int n, int depth, const char *home)
{
    if (!t) { snprintf(buf, n, "void"); return; }
    if (t->tkind == MT_PRIMARY) {
        /* 嵌套在实参里的「**依赖库**已预编译实例」：生产侧直接用它的完整符号名（不再拼实参） */
        if (depth > 0 && t->generics && t->resolved && t->resolved->base.is_external &&
            !t->resolved->generics && t->resolved->symname &&
            (!home || !t->resolved->base.src_file ||
             strcmp(t->resolved->base.src_file, home) != 0)) {
            snprintf(buf, n, "%s", t->resolved->symname);
            return;
        }
        /* 类实参用**限定身份**（与生产侧 mangle_ident_into 一致）；泛型实例本身仍用源码名，
         * 其类型实参在下面递归处理 */
        const char *base = (!t->generics && t->resolved && t->resolved->symname)
                         ? t->resolved->symname
                         : (t->name ? t->name : "?");
        snprintf(buf, n, "%s", base);
        if (t->generics)
            for (const struct mc_node *a = t->generics->params; a; a = a->next) {
                char tmp[256];
                mangle_inst_key(((const struct mc_param *)a)->type, tmp, sizeof tmp, depth + 1, home);
                strncat(buf, "$", (size_t)n - strlen(buf) - 1);
                strncat(buf, tmp, (size_t)n - strlen(buf) - 1);
            }
    } else {
        char tmp[256];
        mangle_inst_key(t->elem, tmp, sizeof tmp, depth + 1, home);
        const char *pfx = t->tkind == MT_ARRAY ? "A" : (t->tkind == MT_PTR ? "P" : "R");
        snprintf(buf, n, "%s", pfx);
        strncat(buf, tmp, (size_t)n - strlen(buf) - 1);
    }
}


/* ---------- 重载签名 ----------
 * sig_text 是成员的**规范化签名键**：无参 = "$0"；按形参顺序拼接 "$<type_key>"
 * type_key 只含符号安全字符（字母/数字/_/$）：基础类型与类型参数名用源码名，
 * 类用 resolved 身份 symname（与 codegen 的符号一致），泛型实例 = 基名$实参（与
 * mangle_inst_key 同风格），数组/指针/引用加 A/P/R 前缀，可变参数加 V 前缀（T... 与 T[]
 * 是不同签名）；final 不进签名（final T& 与 T& 是同一签名）
 * 槽键 = 方法名 + sig_text；override 的槽键 = 接口方法名 + sig_text（设计 §1.3） */
static size_t sig_append(char *buf, size_t cap, size_t used, const char *s)
{
    if (used >= cap) return cap;
    int w = snprintf(buf + used, cap - used, "%s", s);
    if (w < 0) return cap;
    size_t nu = used + (size_t)w;
    return nu < cap ? nu : cap;
}

/* 签名里的**类型身份键**（设计 §10.3，只用于 sig_text，不动 mangle_inst_key）：
 *  - 基础类型 / 类型参数名：源码名
 *  - 类：resolved 的 symname（无则源码名）
 *  - 泛型实例：类身份 + "$" + 每个实参的身份键（不同 namespace 的同名泛型类需要区分）
 *  - 外部**已预编译实例**（resolved 是外部实例类、其 symname 已含实参）：直接用 symname
 *  - 数组/指针/引用：A/P/R 前缀 */
static void type_key_into(const struct mc_type *t, char *buf, size_t n)
{
    if (!t) { snprintf(buf, n, "void"); return; }
    if (t->tkind == MT_PRIMARY) {
        if (t->generics && t->resolved && t->resolved->base.is_external &&
            !t->resolved->generics && t->resolved->symname) {
            snprintf(buf, n, "%s", t->resolved->symname);
            return;
        }
        const char *base = (t->resolved && t->resolved->symname) ? t->resolved->symname
                                                                 : (t->name ? t->name : "?");
        if (n == 0) return;
        snprintf(buf, n, "%s", base);
        if (t->generics) {
            size_t used = strlen(buf);
            for (const struct mc_node *a = t->generics->params; a; a = a->next) {
                char tmp[512];
                type_key_into(((const struct mc_param *)a)->type, tmp, sizeof tmp);
                if (used + 2 >= n) break;
                buf[used++] = '$';
                buf[used] = '\0';
                used = sig_append(buf, n, used, tmp);
            }
        }
        return;
    }
    char inner[512];
    type_key_into(t->elem, inner, sizeof inner);
    const char *pfx = t->tkind == MT_ARRAY ? "A" : (t->tkind == MT_PTR ? "P" : "R");
    if (n == 0) return;
    snprintf(buf, n, "%s", pfx);
    if (strlen(buf) + 1 < n) strncat(buf, inner, n - strlen(buf) - 1);
}

static char *sig_key_of_params(const struct mc_node *params)
{
    int np = 0;
    for (const struct mc_node *p = params; p; p = p->next) np++;
    if (np == 0) return strdup("$0");
    char buf[4096];
    size_t used = 0;
    buf[0] = '\0';
    for (const struct mc_node *p = params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        char key[512], piece[520];
        type_key_into(pa->type, key, sizeof key);
        snprintf(piece, sizeof piece, "$%s%s", pa->varargs ? "V" : "", key);
        used = sig_append(buf, sizeof buf, used, piece);
    }
    return strdup(buf);
}

/* 成员的签名字段（METHOD/CONSTRUCTOR/DESTRUCTOR/OVERRIDE；ITERATION 用固定槽键） */
static const char *member_sig_text(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->sig_text;
    if (m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR || m->kind == MCN_DESTRUCTOR)
        return ((const struct mc_member *)m)->sig_text;
    /* iteration 的槽键是固定协议键 __iteration$0：签名文本按 "$0" 参与候选去重
     * （父接口链上重复声明的 iteration 要被视为同一槽；sig_key_eq 不再把 NULL 当通配） */
    if (m->kind == MCN_ITERATION) {
        const struct mc_member *im = (const struct mc_member *)m;
        return im->sig_text ? im->sig_text : "$0";
    }
    return NULL;
}

/* 签名键比较（设计 §10.1）：**不再**把 NULL 当通配 —— 全量预扫描之后任何签名比较的两侧
 * 都应有 sig_text；缺签名（外部 ABI 1 元数据/内部缺陷）视为「不同签名」，不再静默放行 */
static int sig_key_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    return strcmp(a, b) == 0;
}

/* 槽键（分配；调用方 free）；sig_text 为 NULL 时退化为旧的名字级键（过渡期） */
static char *member_slot_key(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_ITERATION) return strdup("__iteration$0");
    const char *name;
    if (m->kind == MCN_OVERRIDE) name = ((const struct mc_override *)m)->iface_method;
    else if (m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR || m->kind == MCN_DESTRUCTOR)
        name = ((const struct mc_member *)m)->name;
    else return NULL;
    if (!name) return NULL;
    const char *sig = member_sig_text(m);
    if (!sig) return strdup(name);
    size_t n = strlen(name) + strlen(sig) + 1;
    char *r = (char *)malloc(n);
    if (!r) return NULL;
    snprintf(r, n, "%s%s", name, sig);
    return r;
}

/* 类成员访问器：MCN_OVERRIDE 是独立结构体（mc_override），与 mc_member 布局不同 */
static const char *cls_member_name(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->name;
    /* 枚举常量同样不以 mc_member 开头，强转会读到垃圾指针 */
    if (m->kind == MCN_ENUM_CONST) return ((const struct mc_enum_const *)m)->name;
    /* iteration 没有名字（`type` 是元素类型）→ 固定协议名 `__iteration` */
    if (m->kind == MCN_ITERATION) return "__iteration";
    return ((const struct mc_member *)m)->name;
}
static const char *cls_member_iface_method(const struct mc_node *m)
{
    return (m && m->kind == MCN_OVERRIDE) ? ((const struct mc_override *)m)->iface_method : NULL;
}
static struct mc_type *cls_member_type(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->type;
    /* iteration 的 `type` 是**元素类型**，调用结果类型是它的数组
     * 缓存到节点的 `iter_ret` 上，保证两种取用方看到同一个类型对象（结构比较用） */
    if (m->kind == MCN_ITERATION) {
        struct mc_member *mm = (struct mc_member *)m;
        if (!mm->iter_ret) {
            struct mc_type *arr = (struct mc_type *)calloc(1, sizeof *arr);
            arr->base.kind = MCN_TYPE;
            arr->tkind = MT_ARRAY;
            arr->elem = mm->type;
            mm->iter_ret = arr;
        }
        return mm->iter_ret;
    }
    return ((const struct mc_member *)m)->type;
}
static struct mc_node *cls_member_params(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->params;
    return ((const struct mc_member *)m)->params;
}
static int cls_member_is_method(const struct mc_node *m)
{
    /* iteration 在语义层以固定名 `__iteration` 参与调用解析：
     * `foreach` 的归一化会合成 `coll.__iteration()`，虚表槽也用它 */
    return m && (m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE || m->kind == MCN_ITERATION);
}

/* 成员函数体：MCN_OVERRIDE 是独立结构体（mc_override），不能按 mc_member 读取 */
static const struct mc_node *cls_member_body(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->body;
    return ((const struct mc_member *)m)->body;
}

/* 类成员对**当前文件**的可见性（规范 6.2，与顶层声明同表）：
 * 声明方取**声明该成员的类**的 pkg / ns / 文件（`self`=同文件、无修饰符=同 package、
 * `private`=同 namespace、`public`=任意）
 * `override` 按规范 7.5「继承接口方法的权限级别」(接口方法隐式 public) 处理 */
static int member_visible_from(struct mc_sema *s, const struct mc_class *c, const struct mc_node *m)
{
    enum mc_access a = MA_NONE;
    if (m->kind == MCN_OVERRIDE) a = MA_PUBLIC;   /* 规范 7.5：override 继承接口方法的权限（隐式 public） */
    else if (m->kind == MCN_FIELD || m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR ||
             m->kind == MCN_DESTRUCTOR || m->kind == MCN_TRANSFORM || m->kind == MCN_FROM)
        a = ((const struct mc_member *)m)->access;
    /* `iteration` 是**语言级协议**：`foreach` 由编译器在**调用方文件**里
     * 归一成 `__iteration()` 调用，所以它像 `override` 一样**隐式 public** ——
     * 非 public 时集合在别的文件里无法 `foreach`（`method '__iteration' of class 'IntList'
     * is not accessible from this file`） */
    else if (m->kind == MCN_ITERATION) a = MA_PUBLIC;
    /* 规范 7.5：接口方法**隐式 public**（实现方通过 override 继承该权限） */
    if (c->ckind == MCK_INTERFACE && m->kind != MCN_CONSTRUCTOR) a = MA_PUBLIC;
    const char *file = c->decl_file ? c->decl_file : c->base.src_file;
    return access_visible_from(a, c->decl_pkg, c->decl_ns, file, s->uctx);
}

/* 成员存在但不可访问时的诊断后缀：按**成员自己**的修饰符说明原因
 * 复用 vis_hint 会出错 —— 它按**顶层符号名**查，成员名可能撞上无关的顶层声明而给出错误提示 */
static const char *member_vis_hint(struct mc_sema *s, const struct mc_class *c, const char *name)
{
    static char buf[400];
    for (const struct mc_class *k = c;
         k; k = class_parent_view(s, k)) {
        for (const struct mc_node *m = k->members; m; m = m->next) {
            if (m->kind != MCN_FIELD && m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE &&
                m->kind != MCN_CONSTRUCTOR) continue;
            const char *mn = cls_member_name(m);
            if (!mn || strcmp(mn, name) != 0) continue;
            enum mc_access a = (m->kind == MCN_OVERRIDE) ? MA_PUBLIC : ((const struct mc_member *)m)->access;
            const char *file = k->decl_file ? k->decl_file : k->base.src_file;
            const struct unit_ctx *u = s->uctx;
            if (a == MA_SELF)
                snprintf(buf, sizeof buf, " ('%s' is 'self' (file-private) and declared in %s — 规范 6.2)",
                         name, file ? file : "another file");
            else if (a == MA_PRIVATE)
                snprintf(buf, sizeof buf, " ('%s' is 'private' to namespace '%s' — 规范 6.2)",
                         name, k->decl_ns ? k->decl_ns : "?");
            else
                snprintf(buf, sizeof buf,
                         " ('%s' has no access modifier (same-package only): the class is in package '%s', "
                         "this file's package is '%s'; mark the member 'public' — 规范 6.2)",
                         name, k->decl_pkg ? k->decl_pkg : "<none>",
                         (u && u->pkg) ? u->pkg : "<none>");
            return buf;
        }
    }
    return "";
}

/* 查找类成员（字段/方法/override 实现）
 * `override Iface::m fn() {}` 的成员只匹配 FIELD/METHOD 时**完全查不到** →
 * 调用 `obj.fn()` 报 "class has no method 'fn'"
 * 成员级访问修饰符（规范 6.2）生效：不可见的成员如同不存在，并由 `*hidden` 告知调用方
 * （报「存在但不可访问」，非「没有该成员」） */
static struct mc_node *find_class_member_d(struct mc_sema *s, const struct mc_class *c,
                                           const char *name, int *hidden, int iface_depth);
static struct mc_node *find_class_member(struct mc_sema *s, const struct mc_class *c,
                                         const char *name, int *hidden)
{
    return find_class_member_d(s, c, name, hidden, 0);
}

static struct mc_node *find_class_member_d(struct mc_sema *s, const struct mc_class *c,
                                           const char *name, int *hidden, int iface_depth)
{
    if (hidden) *hidden = 0;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        /* 静态方法不属于实例成员集合：只经类名 `C.m(...)` 解析（继承也不传递） */
        if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static) continue;
        if (m->kind == MCN_FIELD || m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE ||
            m->kind == MCN_ITERATION) {
            const char *mn = cls_member_name(m);
            int hit = (mn && strcmp(mn, name) == 0);
            /* iteration 的调用名固定为 `__iteration`（内部协议名，不对用户暴露） */
            if (!hit && m->kind == MCN_ITERATION && strcmp(name, "__iteration") == 0) hit = 1;
            if (!hit) {
                const char *im = cls_member_iface_method(m);   /* 也允许按接口方法名调用 */
                hit = (im && strcmp(im, name) == 0);
            }
            if (!hit) continue;
            if (!member_visible_from(s, c, m)) { if (hidden) *hidden = 1; return NULL; }
            return (struct mc_node *)m;
        }
    }
    if (c->parent) {
        struct mc_class *base = class_parent_view(s, c);
        if (base) return find_class_member_d(s, base, name, hidden, iface_depth);
    }
    /* 接口多继承（规范 7.2）：父接口存在 implements 列表里；深度上限同时兜住环状继承 */
    if (c->ckind == MCK_INTERFACE && iface_depth < 16) {
        for (const struct mc_node *im = c->implements; im; im = im->next) {
            struct mc_class *pc = class_of_iface_ref(s, im);
            if (!pc) continue;
            struct mc_node *hit = find_class_member_d(s, pc, name, hidden, iface_depth + 1);
            if (hit) return hit;
        }
    }
    return NULL;
}

/* 接收者类型的类：`T extends X` 时按**上界** X 解析（规范 9.2，只支持单上界）
 * 无上界的类型参数返回 NULL，调用方照旧报「非类」 */
static struct mc_class *recv_class_of_type(struct mc_sema *s, const struct mc_type *t)
{
    /* 类身份优先：泛型类的实例上下文由 sema 合成、不在符号表里，只能经 resolved 找到 */
    if (t && t->tkind == MT_PRIMARY && t->resolved) return (struct mc_class *)t->resolved;
    struct mc_sym *cs = class_sym_of_type(s, t);
    if (cs) return (struct mc_class *)cs->node;
    if (!t || t->tkind != MT_PRIMARY || !t->name) return NULL;
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (!pa->name || strcmp(pa->name, t->name) != 0) continue;
        if (!pa->has_bound || !pa->type) return NULL;     /* 无上界 → 成员不可访问 */
        struct mc_sym *bs = class_sym_of_type(s, pa->type);
        return bs ? (struct mc_class *)bs->node : NULL;
    }
    return NULL;
}

/* 接收者是**类型参数**但没上界时的诊断后缀（规范 9.2：访问成员需要 `extends`） */
static const char *type_param_hint(struct mc_sema *s, const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY || !t->name) return "";
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (pa->name && strcmp(pa->name, t->name) == 0)
            return " (type parameter has no constraint; add 'require X' to access members, 规范 9.2)";
    }
    return "";
}

/* ---------- 泛型要求（`require A & B`） ---------- */

/* 类型参数 t 的要求类（按声明顺序；基础类型要求没有成员可访问，跳过）；返回个数 */
static int type_param_bound_classes(struct mc_sema *s, const struct mc_type *t,
                                    struct mc_class **out, int max)
{
    int n = 0;
    if (!t || t->tkind != MT_PRIMARY || !t->name) return 0;
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (!pa->name || strcmp(pa->name, t->name) != 0) continue;
        for (const struct mc_node *b = pa->bounds; b; b = b->next) {
            struct mc_sym *cs = class_sym_of_type(s, (const struct mc_type *)b);
            if (!cs || cs->kind != SYM_CLASS) continue;
            if (n < max) out[n] = (struct mc_class *)cs->node;
            n++;
        }
        return n;
    }
    return 0;
}

/* 要求列表的显示文本（诊断用）：`A & B & s32` */
static void type_param_bounds_into(struct mc_sema *s, const struct mc_param *pa,
                                   char *buf, size_t n)
{
    (void)s;
    size_t pos = 0;
    if (n) buf[0] = 0;
    for (const struct mc_node *b = pa->bounds; b; b = b->next) {
        const struct mc_type *bt = (const struct mc_type *)b;
        if (!bt->name || pos + 1 >= n) continue;
        int w = snprintf(buf + pos, n - pos, "%s%s", pos ? " & " : "", bt->name);
        if (w > 0) pos += (size_t)w;
    }
}

/* 类型参数接收者的成员 owner：遍历**全部**要求类型
 * 唯一 owner 返回它；多个 owner 置 *ambiguous（调用方报歧义）
 * 没有任何要求声明该成员 → 回落 recv_class_of_type（沿用既有诊断路径）
 * 非类型参数接收者的行为完全不变 */
static struct mc_class *recv_member_owner(struct mc_sema *s, const struct mc_type *t,
                                          const char *name, int *ambiguous)
{
    if (ambiguous) *ambiguous = 0;
    if (!t || t->tkind != MT_PRIMARY || !t->name) return recv_class_of_type(s, t);
    struct mc_class *bcls[16];
    int nb = type_param_bound_classes(s, t, bcls, 16);
    if (nb <= 0) return recv_class_of_type(s, t);
    struct mc_class *owner = NULL;
    int nown = 0;
    for (int i = 0; i < nb; i++) {
        int hidden = 0;
        if (!find_class_member(s, bcls[i], name, &hidden)) continue;
        if (owner == bcls[i]) continue;
        owner = bcls[i];
        nown++;
    }
    if (nown > 1) { if (ambiguous) *ambiguous = 1; return NULL; }
    if (owner) return owner;
    return recv_class_of_type(s, t);
}

/* 多 owner 歧义诊断：列出声明该成员的要求类型 */
static void type_param_ambiguous_err(struct mc_sema *s, mc_src_loc loc, const char *name,
                                     const struct mc_type *t)
{
    char cand[400];
    size_t pos = 0;
    cand[0] = 0;
    struct mc_class *bcls[16];
    int nb = type_param_bound_classes(s, t, bcls, 16);
    for (int i = 0; i < nb; i++) {
        int hidden = 0;
        if (!find_class_member(s, bcls[i], name, &hidden)) continue;
        int w = snprintf(cand + pos, sizeof cand - pos, "%s'%s'", pos ? ", " : "", bcls[i]->name);
        if (w > 0) pos += (size_t)w;
    }
    sema_err(s, loc,
             "member '%s' is declared by more than one requirement of '%s' (%s); "
             "add an explicit cast or narrow the requirement", name,
             t->name ? t->name : "?", cand);
}

/* 两个要求类型是否同一名义类型（基础类型按名字；类/接口按解析后的类身份） */
static int bound_nominal_same(struct mc_sema *s, const struct mc_type *a, const struct mc_type *b)
{
    if (!a || !b || !a->name || !b->name) return 0;
    if (is_basic_name(a->name) || is_basic_name(b->name))
        return strcmp(a->name, b->name) == 0;
    struct mc_sym *as = class_sym_of_type(s, a);
    struct mc_sym *bs = class_sym_of_type(s, b);
    if (as && bs) return as == bs;
    return strcmp(a->name, b->name) == 0;
}

static int bound_is_iface(struct mc_sema *s, const struct mc_type *t)
{
    if (!t || !t->name || is_basic_name(t->name)) return 0;
    struct mc_sym *cs = class_sym_of_type(s, t);
    return cs && cs->kind == SYM_CLASS && ((const struct mc_class *)cs->node)->ckind == MCK_INTERFACE;
}

/* 由**类型节点**解析类符号（`ns::Type` 限定优先）
 * 凡是从「某个类型」出发去找类的场合都走这里：类名的**身份**是源码名（find_mc_class 按名查找），
 * 而 `beta::Box` 这类限定类型在引用文件里可能并未把 Box 变成非限定可见名 */
static struct mc_sym *class_sym_of_type(struct mc_sema *s, const struct mc_type *t)
{
    while (t && (t->tkind == MT_REF || t->tkind == MT_PTR || t->tkind == MT_ARRAY) && t->elem) t = t->elem;
    if (!t || t->tkind != MT_PRIMARY || !t->name || is_basic_name(t->name)) return NULL;
    /* **解析结果优先**（类身份）：同名类在不同 namespace 共存时，按源码名查找会取到另一个
     * `super`/成员链/参数类型等都靠这里定类，故先看 resolved */
    if (t->resolved) {
        for (struct mc_sym *y = s->global->syms; y; y = y->next)
            if (y->kind == SYM_CLASS && y->node == (const struct mc_node *)t->resolved) return y;
        return NULL;
    }
    struct mc_sym *y;
    if (t->ns_qual) {
        int nv = 0;
        y = find_sym_qual(s, t->ns_qual, t->name, &nv);
    } else {
        y = find_sym(s->global, t->name);
    }
    return (y && y->kind == SYM_CLASS) ? y : NULL;
}

/* `Color.Red` / `ns::Color.Red`：成员访问的对象是**类名本身**（枚举常量）→ 返回该枚举类；NULL
 * 与 codegen 的 enum_prefix 对应：两侧不一致会静默生成错误的码生 */
static struct mc_class *enum_prefix_class(struct mc_sema *s, struct mc_node *obj)
{
    struct mc_sym *cs = NULL;
    if (!obj) return NULL;
    if (obj->kind == MCN_IDENT) {
        cs = find_sym(s->cur, ((struct mc_ident *)obj)->name);
    } else if (obj->kind == MCN_NS_MEMBER) {
        struct mc_memberx *nsm = (struct mc_memberx *)obj;
        const char *qns = ns_qual_of(nsm->obj);
        int nv = 0;
        if (qns) cs = find_sym_qual(s, qns, nsm->name, &nv);
    }
    if (cs && cs->kind == SYM_CLASS) {
        struct mc_class *c = (struct mc_class *)cs->node;
        if (c->ckind == MCK_ENUM) return c;
    }
    return NULL;
}

/* ---------- 所有权 / 借用 ---------- */

/* 是否为所有权类型（普通 class，非 copy class / 基础类型 / 指针 / 引用 / 数组） */
static int is_owning_type(struct mc_sema *s, const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY) return 0;
    if (is_basic_name(t->name)) return 0;
    struct mc_sym *cs = class_sym_of_type(s, t);
    if (cs) {
        struct mc_class *c = (struct mc_class *)cs->node;
        /* 枚举常量是模块级单例（编译期发射的静态对象），枚举值**不拥有**、不析构 */
        if (c->ckind == MCK_ENUM) return 0;
        return !c->is_copy;
    }
    return 0;
}

/* ---------- 枚举类（规范 7.4） ---------- */

/* 在枚举类里查找常量；返回常量节点 */
static struct mc_enum_const *find_enum_const_owner(struct mc_sema *s, struct mc_class *c, const char *name, struct mc_class **owner)
{
    if (owner) *owner = NULL;
    /* 规范 7.4：`extends` 只能是枚举类且子类自动继承父类成员 → 沿 extends 链查找
     * owner 返回声明该常量的枚举类：码生要用它发射 .LEN_<声明类>_<常量> 单例 */
    for (struct mc_class *k = c; k; k = class_parent_view(s, k)) {
        for (const struct mc_node *m = k->members; m; m = m->next)
            if (m->kind == MCN_ENUM_CONST && strcmp(((const struct mc_enum_const *)m)->name, name) == 0) {
                if (owner) *owner = k;
                return (struct mc_enum_const *)m;
            }
    }
    return NULL;
}

/* 常量表达式的整数值（仅支持整数/字符字面量与一元负号 + 简单算术） */
static int const_int_value(struct mc_node *n, long long *out)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_INT_LIT: *out = ((struct mc_int_lit *)n)->value; return 1;
        case MCN_CHAR_LIT: {
            const char *t = ((struct mc_ident *)n)->name;   /* 字符字面量文本（含引号） */
            if (!t || !t[0]) return 0;
            if (t[1] == '\\' && t[2]) {
                char e = t[2];
                *out = (e == 'n') ? '\n' : (e == 't') ? '\t' : (e == 'r') ? '\r' : (e == '0') ? 0 : e;
            } else *out = (unsigned char)t[1];
            return 1;
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            long long v;
            if (u->op == OP_MINUS && const_int_value(u->operand, &v)) { *out = -v; return 1; }
            if (u->op == OP_PLUS && const_int_value(u->operand, &v)) { *out = v; return 1; }
            return 0;
        }
        case MCN_BINARY: {
            struct mc_binary *b = (struct mc_binary *)n;
            long long x, y;
            if (!const_int_value(b->l, &x) || !const_int_value(b->r, &y)) return 0;
            switch (b->op) {
                case OP_PLUS: *out = x + y; return 1;
                case OP_MINUS: *out = x - y; return 1;
                case OP_STAR: *out = x * y; return 1;
                case OP_SLASH: if (y) { *out = x / y; return 1; } return 0;
                case OP_PERCENT: if (y) { *out = x % y; return 1; } return 0;
                case OP_SHL: *out = x << y; return 1;
                case OP_SHR: *out = x >> y; return 1;
                case OP_AMP: *out = x & y; return 1;
                case OP_PIPE: *out = x | y; return 1;
                case OP_CARET: *out = x ^ y; return 1;
                default: return 0;
            }
        }
        default: return 0;
    }
}

/* 关联数据常量 `Name(args)` 的实参是**编译期常量字面量**：码生会在程序启动时
 * （`_start` 调 `main` 之前，见 `__enum_init`）用这些实参调用枚举构造器来初始化单例，
 * 因此不依赖运行期求值 */
static int enum_data_arg_ok(struct mc_node *a)
{
    if (!a) return 0;
    switch (a->kind) {
        case MCN_INT_LIT: case MCN_FLOAT_LIT: case MCN_CHAR_LIT:
        case MCN_STRING_LIT: case MCN_BOOL_LIT: case MCN_NULL_LIT: return 1;
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)a;
            return (u->op == OP_MINUS || u->op == OP_PLUS) && enum_data_arg_ok(u->operand);
        }
        default: return 0;
    }
}

/* 枚举关联数据实参的**字面量类型**（供与构造器形参比较）；不支持/不关心的返回 NULL */
static struct mc_type *enum_lit_type(struct mc_node *a)
{
    if (!a) return NULL;
    switch (a->kind) {
        case MCN_INT_LIT: return mk_primary("s32");
        case MCN_FLOAT_LIT: return mk_primary("f64");
        case MCN_CHAR_LIT: return mk_primary("char");
        case MCN_BOOL_LIT: return mk_primary("bool");
        case MCN_STRING_LIT: {
            struct mc_type *a2 = (struct mc_type *)calloc(1, sizeof *a2);
            a2->tkind = MT_ARRAY;
            a2->elem = mk_primary("char");
            return a2;
        }
        case MCN_UNARY: return enum_lit_type(((struct mc_unary *)a)->operand);
        default: return NULL;
    }
}

/* 枚举类预处理：解析常量的值（显式或自动递增），并合成 `self s32 __value;`
 * 与 `transform s32 { return this.__value; }`，于是 `s32 x = Color.Red;` 走既有的
 * transform 机制即可（无需在码生里为枚举特判转换） */
static void prepare_enum(struct mc_sema *s, struct mc_class *c)
{
    long long next = 0;
    int has_value = 0;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_ENUM_CONST) continue;
        struct mc_enum_const *ec = (struct mc_enum_const *)m;
        if (ec->is_data) {
            /* 关联数据常量：实参数量与类型按该枚举的构造器校验；实参须为编译期常量 */
            struct mc_node *cparams = NULL;
            for (const struct mc_node *mm = c->members; mm; mm = mm->next)
                if (mm->kind == MCN_CONSTRUCTOR) { cparams = ((struct mc_member *)mm)->params; break; }
            int given = 0, want = 0;
            for (struct mc_node *q = ec->value; q; q = q->next) given++;
            for (const struct mc_node *q = cparams; q; q = q->next) want++;
            if (given != want)
                sema_err(s, ec->base.loc, "enum constant '%s' takes %d associated value(s), %d given",
                         ec->name, want, given);
            for (struct mc_node *q = ec->value; q; q = q->next)
                if (!enum_data_arg_ok(q))
                    sema_err(s, q->loc,
                             "enum constant '%s' associated data must be compile-time literals", ec->name);
            /* **实参类型**校验：只查数量时 `A("str")` 给 `E(s32)` 的构造器能静默通过，
             * 运行期把字符串指针截断成 s32 */
            if (given == want) {
                struct mc_node *q = ec->value;
                const struct mc_node *p2 = cparams;
                for (; q && p2; q = q->next, p2 = p2->next) {
                    struct mc_type *pt = ((struct mc_param *)p2)->type;
                    struct mc_type *at = enum_lit_type((struct mc_node *)q);
                    if (pt && at && !type_compatible(s, pt, at))
                        sema_err(s, q->loc,
                                 "enum constant '%s' associated data types do not match the enum constructor "
                                 "(argument type '%s' vs parameter type '%s')",
                                 ec->name, type_str(at), type_str(pt));
                }
            }
            /* 关联数据常量同样占一个**序值**（Java 语义：每个常量都有序号）；规范 §7.4 未规定该细节，
             * 这里与纯值常量保持一致：无显式值时取 next 并推进 —— 数据常量不写 `__value`
             * 也不推进计数器时，后面的纯值常量会少占一个号 */
            ec->ival = next;
            has_value = 1;
            next = ec->ival + 1;
            continue;
        }
        long long v;
        if (ec->value && const_int_value(ec->value, &v)) {
            ec->ival = v;
            has_value = 1;
        } else if (ec->value) {
            sema_err(s, ec->value->loc, "enum constant '%s' initializer is not a constant expression", ec->name);
            continue;
        } else {
            if (!has_value) { ec->ival = next; has_value = 1; }
            else ec->ival = next;
        }
        next = ec->ival + 1;
    }
    /* 合成 __value 字段与 transform（`s32 x = Color.Red` 走 transform）
     * **继承父枚举时不再合成 __value**：父枚举已有同名字段（`build_class_layout` 会把基类字段并进
     * 子类布局），重复合成会让子类多出一个同名字段、`this.__value` 解析到错误的偏移
     * 子类仍需自己的 `transform`（码生按**引用类**发射 `<类>___transform`，见 find_transform_to） */
    struct mc_class *pcv = class_parent_view(s, c);
    int inherits_value = pcv && pcv->ckind == MCK_ENUM;
    if (!inherits_value) {
        struct mc_member *vf = (struct mc_member *)mk_node(MCN_FIELD);
        vf->name = (char *)"__value";
        vf->access = MA_PRIVATE;
        vf->type = mk_primary("s32");
        vf->base.next = c->members;
        c->members = (struct mc_node *)vf;
    }

    struct mc_member *tf = (struct mc_member *)mk_node(MCN_TRANSFORM);
    tf->access = MA_PUBLIC;
    tf->type = mk_primary("s32");
    /* 体内：return this.__value; */
    struct mc_memberx *mem = (struct mc_memberx *)mk_node(MCN_MEMBER);
    struct mc_node *thisn = mk_node(MCN_THIS);
    mem->obj = thisn;
    mem->name = (char *)"__value";
    struct mc_return *ret = (struct mc_return *)mk_node(MCN_RETURN);
    ret->value = (struct mc_node *)mem;
    tf->body = (struct mc_node *)ret;
    tf->base.next = c->members;
    c->members = (struct mc_node *)tf;
}

/* 标记一个变量为已移动（仅当它是所有权类型变量）；借用期间移动报错 */
static void mark_moved(struct mc_sema *s, struct mc_node *n)
{
    if (n && n->kind == MCN_IDENT) {
        struct mc_ident *id = (struct mc_ident *)n;
        struct mc_sym *sym = find_sym(s->cur, id->name);
        /* 调用点（move_place 的 MCN_IDENT 分支）已先对 VS_BORROWED_* 报错并 return，
         * 故这里只剩「活着 ⇒ 标记已移动」一种情形 */
        if (sym && sym->kind == SYM_VAR && sym->state == VS_ALIVE)
            sym->state = VS_MOVED;
    }
}

/* 检查读取一个变量（rvalue）：已移动 / 未初始化则报错 */
static void check_read(struct mc_sema *s, struct mc_node *n)
{
    if (n && n->kind == MCN_IDENT) {
        struct mc_ident *id = (struct mc_ident *)n;
        struct mc_sym *sym = find_sym(s->cur, id->name);
        if (sym && sym->kind == SYM_VAR) {
            sym->used = 1;
            if (sym->state == VS_MOVED) sema_err(s, n->loc, "use of moved value '%s'", id->name);
            else if (sym->state == VS_UNINIT)
                sema_err(s, n->loc, "use of possibly-uninitialized value '%s'", id->name);
            sema_add_ref_name_typed(s, id->name, n->loc, sym->decl_loc,
                                    (s->uctx && s->uctx->file) ? s->uctx->file : NULL,
                                    sym->is_param ? "param" : "var", sym->type);
        }
    }
}

/* 作用域退出：恢复本作用域创建的借用 */
static void scope_leave(struct mc_sema *s, struct mc_scope *scope)
{
    if (g_warnings)
        for (struct mc_sym *y = scope->syms; y; y = y->next)
            if (y->kind == SYM_VAR && !y->is_param && !y->is_iter && !y->used && y->name &&
                y->name[0] != '_')
                sema_warn(s, y->decl_loc, "unused variable '%s'", y->name);
    for (struct mc_borrow *b = scope->borrows; b; b = b->next)
        if (b->target) b->target->state = b->prev;
    s->cur = scope->parent;
}

/* 标记借用：冲突检查 + 加入作用域借用链；成功返回该借用记录（调用方可据以随后恢复） */
static struct mc_borrow *mark_borrow(struct mc_sema *s, struct mc_node *idnode, int is_final)
{
    struct mc_ident *id = (struct mc_ident *)idnode;
    struct mc_sym *target = find_sym(s->cur, id->name);
    if (target && target->kind == SYM_VAR) {
        if (target->state == VS_MOVED)
            sema_err(s, idnode->loc, "cannot borrow moved value '%s'", id->name);
        else if (target->state == VS_BORROWED_MUT)
            sema_err(s, idnode->loc, "cannot borrow '%s': already mutably borrowed", id->name);
        else if (!is_final && target->state == VS_BORROWED_IMMUT)
            sema_err(s, idnode->loc, "cannot mutably borrow '%s': already immutably borrowed", id->name);
        else {
            struct mc_borrow *b = (struct mc_borrow *)calloc(1, sizeof *b);
            b->target = target; b->prev = target->state;
            b->next = s->cur->borrows; s->cur->borrows = b;
            target->state = is_final ? VS_BORROWED_IMMUT : VS_BORROWED_MUT;
            return b;
        }
    }
    return NULL;
}

/* 恢复一个借用记录（还原目标状态并从借用链移除） */
static void unborrow(struct mc_sema *s, struct mc_borrow *b)
{
    if (!b) return;
    if (b->target) b->target->state = b->prev;
    struct mc_borrow **pp = &s->cur->borrows;
    while (*pp && *pp != b) pp = &(*pp)->next;
    if (*pp) *pp = b->next;
    free(b);
}

/* ---------- place（可被移出所有权的位置）分析 ----------
 * 设计思想（Rust 式）：按值使用一个 place（变量 / 字段 / 元素）即把所有权**移出**该位置
 * 只借用需要显式写 `&`（引用类型 `T&`）；移出后该位置不得再被读取，除非重新赋值 */

/* place 的根节点（沿 成员/下标 链上溯）：MCN_IDENT / MCN_THIS / NULL（临时值等非 place 根） */
static struct mc_node *place_root(struct mc_node *n)
{
    for (;;) {
        if (!n) return NULL;
        if (n->kind == MCN_IDENT || n->kind == MCN_THIS) return n;
        if (n->kind == MCN_MEMBER) { n = ((struct mc_memberx *)n)->obj; continue; }
        if (n->kind == MCN_INDEX)  { n = ((struct mc_index *)n)->obj; continue; }
        return NULL;
    }
}

/* place 的静态路径 ("w.inner.f" / "this.value" / "es[0]"）
 * 根是标识符或 this，下标是整数字面量；返回 0（调用方退化为保守处理） */
static int place_path(struct mc_node *n, char *buf, size_t cap)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_IDENT:
            snprintf(buf, cap, "%s", ((struct mc_ident *)n)->name);
            return 1;
        case MCN_THIS:
            snprintf(buf, cap, "this");
            return 1;
        case MCN_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            char inner[160];
            if (!place_path(m->obj, inner, sizeof inner)) return 0;
            snprintf(buf, cap, "%s.%s", inner, m->name);
            return 1;
        }
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            char inner[160];
            if (!x->idx || x->idx->kind != MCN_INT_LIT) return 0;
            if (!place_path(x->obj, inner, sizeof inner)) return 0;
            snprintf(buf, cap, "%s[%ld]", inner, (long)((struct mc_int_lit *)x->idx)->value);
            return 1;
        }
        default:
            return 0;
    }
}

/* p 是否为 q 的前缀（按 `.`/`[` 分量边界） */
static int path_prefix(const char *p, const char *q)
{
    size_t n = strlen(p);
    if (strncmp(p, q, n) != 0) return 0;
    return q[n] == '\0' || q[n] == '.' || q[n] == '[';
}

/* 该路径是否已被 move 出（自身、其祖先或其后代被移出都算） */
static int path_moved(struct mc_sema *s, const char *path)
{
    if (!path || !*path) return 0;
    for (struct mc_moved *m = s->moved; m; m = m->next)
        if (path_prefix(m->path, path) || path_prefix(path, m->path)) return 1;
    return 0;
}

/* 记录一个已 move 出的 place 路径 */
static void add_moved_path(struct mc_sema *s, const char *path)
{
    struct mc_moved *m = (struct mc_moved *)calloc(1, sizeof *m);
    m->path = strdup(path);
    m->next = s->moved;
    s->moved = m;
}

/* 清除 path 及其子路径的 move 标记（该位置被重新赋值/重新初始化） */
static void clear_moved_subtree(struct mc_sema *s, const char *path)
{
    if (!path || !*path) return;
    struct mc_moved **pp = &s->moved;
    while (*pp) {
        if (path_prefix(path, (*pp)->path)) {
            struct mc_moved *dead = *pp;
            *pp = dead->next;
            free(dead->path); free(dead);
        } else pp = &(*pp)->next;
    }
}

/* 该路径本身是否已被 move 出（读取检查用：前缀情形由基表达式的递归读取检查负责，避免重复报错） */
static int path_moved_exact(struct mc_sema *s, const char *path)
{
    if (!path || !*path) return 0;
    for (struct mc_moved *m = s->moved; m; m = m->next)
        if (strcmp(m->path, path) == 0) return 1;
    return 0;
}

/* 读取一个 place 前的检查：该位置已 move 出则报错（成员/下标读取路径） */
static void check_place_read(struct mc_sema *s, struct mc_node *n, mc_src_loc loc)
{
    char path[256];
    if (place_path(n, path, sizeof path) && path_moved_exact(s, path))
        sema_err(s, loc, "use of moved value '%s'", path);
}

/* 数组变量的「拥有」有两层含义（与码生一致）：
 *  - 块所有权（`arr_own`）：数组块由本变量释放（`new T[e]` 堆块；定长栈数组不 __free 但其元素随本变量释放）
 *  - 元素所有权（`owns`）：元素为拥有类时逐元素释放，用于「能否移出元素」判断
 * 借用视图（数组形参 / 字段 / 字符串字面量 / 下标）两者都不拥有 */
static int init_owns_array(struct mc_sema *s, const struct mc_type *t, const struct mc_node *init)
{
    if (!t || t->tkind != MT_ARRAY || !t->elem) return 0;
    if (!is_owning_type(s, t->elem)) return 0;
    if (!init) return 0;
    if (init->kind == MCN_NEW) return 1;
    if (init->kind == MCN_IDENT) {
        struct mc_sym *src = find_sym(s->cur, ((struct mc_ident *)init)->name);
        return src && src->kind == SYM_VAR && src->owns;
    }
    return 0;
}

/* 初始化表达式是否让数组变量**拥有数组块**（与码生的 is_arr_owned/arr_stack_owned 判定一致） */
static int init_owns_array_block(struct mc_sema *s, const struct mc_type *t, struct mc_node *init)
{
    if (!t || t->tkind != MT_ARRAY || !init) return 0;
    if (init->kind == MCN_NEW) return 1;                       /* new T[...]（堆运行时数组 / 定长栈数组） */
    if (init->kind == MCN_IDENT) {                             /* 从拥有块的数组 move */
        struct mc_sym *src = find_sym(s->cur, ((struct mc_ident *)init)->name);
        return src && src->kind == SYM_VAR && src->arr_own;
    }
    if (init->kind == MCN_CALL) {                              /* 调用返回堆运行时数组（见 ast.c 分析） */
        const struct mc_node *fb = NULL;
        struct mc_call *c = (struct mc_call *)init;
        if (c->fn->kind == MCN_IDENT) {
            const char *nm = ((struct mc_ident *)c->fn)->name;
            for (const struct mc_node *n = s->root; n; n = n->next) {
                if (n->kind == MCN_METHOD && strcmp(((const struct mc_member *)n)->name, nm) == 0) { fb = n; break; }
                if (n->kind == MCN_CLASS)
                    for (const struct mc_node *m = ((struct mc_class *)n)->members; m; m = m->next)
                        if (m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE) {
                            const char *mn = (m->kind == MCN_OVERRIDE)
                                             ? ((const struct mc_override *)m)->name
                                             : ((const struct mc_member *)m)->name;
                            if (mn && strcmp(mn, nm) == 0) { fb = m; break; }
                        }
                if (fb) break;
            }
        }
        return fb ? mc_fn_returns_owned_array(s->root, fb) : 0;
    }
    return 0;   /* 字段/下标/字面量/三元…：借用视图或不确定 → 不拥有 */
}

/* 数组块所有权移交（`s32[] b = a;` / `b = a;`）：只有**拥有块**的变量才移交（源随之失效）
 * 数组形参 / 字段 / 字面量 / 下标是借用视图，不发生移交（保持「共享数组」模式） */
/* 函数体里所有 return 是否都返回**逐元素写满的数组字面量**（new T[]{...} / null）
 * 供「初始化式给出的拥有类数组是否可能有未写元素槽」判定用（只认字面量） */
static int body_returns_literal_arrays(const struct mc_node *body)
{
    if (!body) return 1;
    for (const struct mc_node *n = body; n; n = n->next) {
        switch (n->kind) {
            case MCN_RETURN: {
                const struct mc_return *r = (const struct mc_return *)n;
                if (!r->value) return 0;
                if (r->value->kind == MCN_NULL_LIT) break;
                if (r->value->kind != MCN_NEW || !((const struct mc_new *)r->value)->lit) return 0;
                break;
            }
            case MCN_BLOCK: if (!body_returns_literal_arrays(((const struct mc_block *)n)->body)) return 0; break;
            case MCN_IF: {
                const struct mc_if *i = (const struct mc_if *)n;
                if (!body_returns_literal_arrays(i->then_body)) return 0;
                if (!body_returns_literal_arrays(i->else_body)) return 0;
                break;
            }
            case MCN_WHILE: if (!body_returns_literal_arrays(((const struct mc_while *)n)->body)) return 0; break;
            case MCN_FOR: if (!body_returns_literal_arrays(((const struct mc_for *)n)->body)) return 0; break;
            case MCN_FOREACH: if (!body_returns_literal_arrays(((const struct mc_foreach *)n)->body)) return 0; break;
            case MCN_SWITCH: if (!body_returns_literal_arrays(((const struct mc_switch *)n)->cases)) return 0; break;
            case MCN_CASE: if (!body_returns_literal_arrays(((const struct mc_case *)n)->body)) return 0; break;
            case MCN_TRY: {
                const struct mc_try *t = (const struct mc_try *)n;
                if (!body_returns_literal_arrays(t->body)) return 0;
                if (!body_returns_literal_arrays(t->catches)) return 0;
                if (!body_returns_literal_arrays(t->finally_body)) return 0;
                break;
            }
            case MCN_CATCH: if (!body_returns_literal_arrays(((const struct mc_catch *)n)->body)) return 0; break;
            default: break;
        }
    }
    return 1;
}

/* 初始化式是否给出「元素全部显式写满」的拥有类数组：new T[]{...} 字面量、被调函数只返回
 * 这类字面量、或两侧都满足的三元；这类数组没有「未写元素槽」⇒ 不置 elems_uninit */
static int init_is_full_owning_array(struct mc_sema *s, const struct mc_node *init)
{
    if (!init) return 0;
    if (init->kind == MCN_NEW) return ((const struct mc_new *)init)->lit ? 1 : 0;
    if (init->kind == MCN_TERNARY) {
        const struct mc_ternary *t = (const struct mc_ternary *)init;
        return init_is_full_owning_array(s, t->a) && init_is_full_owning_array(s, t->b);
    }
    if (init->kind == MCN_CALL) {
        const struct mc_call *c = (const struct mc_call *)init;
        if (!c->fn || c->fn->kind != MCN_IDENT) return 0;
        const char *nm = ((const struct mc_ident *)c->fn)->name;
        for (const struct mc_node *n = s->root; n; n = n->next) {
            if (n->kind == MCN_METHOD && ((const struct mc_member *)n)->name &&
                strcmp(((const struct mc_member *)n)->name, nm) == 0)
                return body_returns_literal_arrays(((const struct mc_member *)n)->body);
            if (n->kind != MCN_CLASS) continue;
            for (const struct mc_node *m = ((const struct mc_class *)n)->members; m; m = m->next) {
                if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE) continue;
                const char *mn = (m->kind == MCN_OVERRIDE) ? ((const struct mc_override *)m)->name
                                                          : ((const struct mc_member *)m)->name;
                if (!mn || strcmp(mn, nm) != 0) continue;
                const struct mc_node *fbody = (m->kind == MCN_OVERRIDE)
                    ? ((const struct mc_override *)m)->body : ((const struct mc_member *)m)->body;
                return body_returns_literal_arrays(fbody);
            }
        }
        return 0;
    }
    return 0;
}

static void move_array_if_owned(struct mc_sema *s, struct mc_node *src)
{
    if (!src || src->kind != MCN_IDENT) return;
    struct mc_ident *id = (struct mc_ident *)src;
    struct mc_sym *sym = find_sym(s->cur, id->name);
    if (!sym || sym->kind != SYM_VAR || !sym->arr_own) return;
    if (sym->state == VS_MOVED) { sema_err(s, src->loc, "use of moved value '%s'", id->name); return; }
    if (sym->state == VS_BORROWED_MUT || sym->state == VS_BORROWED_IMMUT) {
        sema_err(s, src->loc, "cannot move '%s' while borrowed", id->name);
        return;
    }
    sym->state = VS_MOVED;   /* 块所有权已移交 → 源不可再用（码生会置 0 其槽位） */
}

/* 数组变量声明/赋值的所有权记账 */
static void note_array_ownership(struct mc_sema *s, struct mc_sym *dst, const struct mc_type *t, struct mc_node *init)
{
    if (dst) {
        dst->arr_own = init_owns_array_block(s, t, init);
        dst->owns = init_owns_array(s, t, init);
    }
    move_array_if_owned(s, init);
}

/* 在「按值取用」的语境里，右侧表达式是否向接收方**交出所有权**（与码生 is_owned_cls / needs_dtor 判定一致）：
 *  - `new` / 调用结果：新对象 / 被调方按值返回（调用方接管）→ 交出
 *  - 成员 / 下标（place）：移出该位置 → 交出
 *  - 变量：仅当该变量自己拥有对象（`owns`）→ 交出（借用内容/别名 → 不交出）
 *  - 三元：两个分支都交出才算交出；显式转换：随其操作数；`&expr` / 其它：借用 → 不交出 */
/* 表达式**确定非类值**（标量/数组/字面量/数值运算…）；用于在显式转换处区分
 * 「`from` 构造出的新对象」（`(A)5`）与「类之间的地址重解释」（`(A)obj`，借用语义）：
 * 只知道是标量时才把转换结果当成新对象；未知形态返回 0（保守按类/借用处理） */
static int expr_definitely_non_class(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_INT_LIT: case MCN_FLOAT_LIT: case MCN_CHAR_LIT: case MCN_STRING_LIT:
        case MCN_BOOL_LIT: case MCN_NULL_LIT: case MCN_BINARY: case MCN_UNARY:
            return 1;
        case MCN_IDENT: {
            struct mc_sym *sym = find_sym(s->cur, ((struct mc_ident *)n)->name);
            if (!sym || sym->kind != SYM_VAR || !sym->type) return 0;
            if (sym->type->tkind != MT_PRIMARY) return 1;          /* 数组/指针/引用 */
            return is_basic_name(sym->type->name);
        }
        case MCN_CAST: {
            const struct mc_type *t = ((struct mc_cast *)n)->type;
            if (!t) return 0;
            if (t->tkind != MT_PRIMARY) return 1;
            return is_basic_name(t->name);
        }
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            return expr_definitely_non_class(s, t->a) && expr_definitely_non_class(s, t->b);
        }
        default: return 0;   /* 调用 / 成员 / 下标：可能是类对象 → 保守 */
    }
}

static int expr_yields_ownership(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_NEW: case MCN_CALL: case MCN_MEMBER: case MCN_INDEX: return 1;
        case MCN_IDENT: {
            struct mc_sym *sym = find_sym(s->cur, ((struct mc_ident *)n)->name);
            return sym && sym->kind == SYM_VAR && sym->owns;
        }
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            return expr_yields_ownership(s, t->a) && expr_yields_ownership(s, t->b);
        }
        case MCN_CAST: {
            const struct mc_cast *c = (const struct mc_cast *)n;
            if (c->type && c->type->tkind == MT_PRIMARY && c->type->name &&
                !is_basic_name(c->type->name) &&
                expr_definitely_non_class(s, c->operand))
                return 1;            /* `(A)5` 走 `from`：新构造的拥有对象 */
            return expr_yields_ownership(s, c->operand);
        }
        default: return 0;   /* 字面量 / `&expr` / 运算结果 … */
    }
}

/* 赋值目标 `recv.<字段>` 解析出的字段节点与所属类（recv 为 `this` 或一个变量；其它形状返回 NULL）
 * 只做查表，不重复检查表达式（避免重复诊断/副作用） */
static struct mc_node *assign_target_field(struct mc_sema *s, struct mc_memberx *lm, struct mc_class **owner)
{
    *owner = NULL;
    if (!lm || !lm->name || !lm->obj) return NULL;
    struct mc_class *cls = NULL;
    if (lm->obj->kind == MCN_THIS) cls = s->cur_class;
    else if (lm->obj->kind == MCN_IDENT) {
        struct mc_sym *vs = find_sym(s->cur, ((struct mc_ident *)lm->obj)->name);
        if (vs && vs->kind == SYM_VAR && vs->type) {
            struct mc_sym *cs = class_sym_of_type(s, vs->type);
            if (cs) cls = (struct mc_class *)cs->node;
        }
    }
    if (!cls) return NULL;
    int hid = 0;
    struct mc_node *f = find_class_member(s, cls, lm->name, &hid);
    if (!f || f->kind != MCN_FIELD) return NULL;
    *owner = cls;
    return f;
}

/* 函数体里所有 return 是否都是同一个 `this.<字段>`（保守：出现任何别的形状都判否） */
static int returns_all_this_field(const struct mc_node *body, const char **fname)
{
    for (const struct mc_node *n = body; n; n = n->next) {
        if (n->kind == MCN_RETURN) {
            const struct mc_return *r = (const struct mc_return *)n;
            if (!r->value || r->value->kind != MCN_MEMBER) return 0;
            const struct mc_memberx *mm = (const struct mc_memberx *)r->value;
            if (!mm->obj || mm->obj->kind != MCN_THIS || !mm->name) return 0;
            if (!*fname) *fname = mm->name;
            else if (strcmp(*fname, mm->name) != 0) return 0;
            continue;
        }
        if (n->kind == MCN_BLOCK) {
            if (!returns_all_this_field(((const struct mc_block *)n)->body, fname)) return 0;
            continue;
        }
        if (n->kind == MCN_IF) {
            const struct mc_if *i = (const struct mc_if *)n;
            if (!returns_all_this_field(i->then_body, fname)) return 0;
            if (!returns_all_this_field(i->else_body, fname)) return 0;
            continue;
        }
    }
    return 1;
}

/* 规范 10.2：`final T&` 是**只读借用**；判定「方法是否可能修改接收者」——保守策略：
 * 对 `this.<字段>` 赋值/复合赋值/自增自减、对 `this` 调方法（递归看被调方法体，深度 4 上限）、
 * 把 `this` 当实参传出；`cls` 用于在分析方法体时解析 `this.m()` */
static int body_mutates_this(struct mc_sema *s, const struct mc_class *cls, const struct mc_node *body, int depth);
static int expr_mutates_this(struct mc_sema *s, const struct mc_class *cls, const struct mc_node *n, int depth)
{
    if (!n || depth > 4) return 0;
    switch (n->kind) {
        case MCN_ASSIGN: {
            struct mc_assign *a = (struct mc_assign *)n;
            if (a->l && a->l->kind == MCN_MEMBER && ((struct mc_memberx *)a->l)->obj &&
                ((struct mc_memberx *)a->l)->obj->kind == MCN_THIS) return 1;   /* `this.x = ...` */
            return expr_mutates_this(s, cls, a->r, depth + 1);
        }
        case MCN_UNARY: case MCN_POSTFIX: {
            struct mc_unary *u = (struct mc_unary *)n;
            if ((u->op == OP_INC || u->op == OP_DEC) && u->operand && u->operand->kind == MCN_MEMBER &&
                ((struct mc_memberx *)u->operand)->obj &&
                ((struct mc_memberx *)u->operand)->obj->kind == MCN_THIS) return 1;
            return expr_mutates_this(s, cls, u->operand, depth + 1);
        }
        case MCN_CALL: {
            struct mc_call *c = (struct mc_call *)n;
            if (c->fn && c->fn->kind == MCN_MEMBER) {
                struct mc_memberx *mm = (struct mc_memberx *)c->fn;
                if (mm->obj && mm->obj->kind == MCN_THIS) {
                    if (!cls) return 1;
                    int hid = 0;
                    struct mc_node *dm = find_class_member(s, (struct mc_class *)cls, mm->name, &hid);
                    if (!dm || (dm->kind != MCN_METHOD && dm->kind != MCN_OVERRIDE)) return 1;   /* 解析不到 → 保守 */
                    const struct mc_node *dbody = cls_member_body(dm);
                    if (body_mutates_this(s, cls, dbody, depth + 1)) return 1;
                }
            }
            for (const struct mc_node *a = c->args; a; a = a->next) {
                if (a->kind == MCN_THIS) return 1;   /* `f(this)` 可能被改 */
                if (expr_mutates_this(s, cls, a, depth + 1)) return 1;
            }
            return 0;
        }
        case MCN_MEMBER: return expr_mutates_this(s, cls, ((struct mc_memberx *)n)->obj, depth + 1);
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            return expr_mutates_this(s, cls, x->obj, depth + 1) || expr_mutates_this(s, cls, x->idx, depth + 1);
        }
        case MCN_BINARY: {
            struct mc_binary *b = (struct mc_binary *)n;
            return expr_mutates_this(s, cls, b->l, depth + 1) || expr_mutates_this(s, cls, b->r, depth + 1);
        }
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            return expr_mutates_this(s, cls, t->a, depth + 1) || expr_mutates_this(s, cls, t->b, depth + 1);
        }
        case MCN_CAST: return expr_mutates_this(s, cls, ((struct mc_cast *)n)->operand, depth + 1);
        case MCN_NEW: {
            struct mc_new *nn = (struct mc_new *)n;
            for (const struct mc_node *a = nn->args; a; a = a->next)
                if (expr_mutates_this(s, cls, a, depth + 1)) return 1;
            return 0;
        }
        default: return 0;
    }
}

static int body_mutates_this(struct mc_sema *s, const struct mc_class *cls, const struct mc_node *body, int depth)
{
    if (depth > 4) return 0;
    for (const struct mc_node *n = body; n; n = n->next) {
        switch (n->kind) {
            case MCN_ASSIGN: if (expr_mutates_this(s, cls, n, depth)) return 1; break;
            case MCN_EXPR_STMT: if (expr_mutates_this(s, cls, ((struct mc_stmtexpr *)n)->expr, depth)) return 1; break;
            case MCN_RETURN: if (expr_mutates_this(s, cls, ((struct mc_return *)n)->value, depth)) return 1; break;
            case MCN_THROW: if (expr_mutates_this(s, cls, ((struct mc_throw *)n)->value, depth)) return 1; break;
            case MCN_BLOCK: if (body_mutates_this(s, cls, ((struct mc_block *)n)->body, depth + 1)) return 1; break;
            case MCN_IF: {
                struct mc_if *i = (struct mc_if *)n;
                if (expr_mutates_this(s, cls, i->cond, depth)) return 1;
                if (body_mutates_this(s, cls, i->then_body, depth + 1)) return 1;
                if (body_mutates_this(s, cls, i->else_body, depth + 1)) return 1;
                break;
            }
            case MCN_WHILE: {
                struct mc_while *w = (struct mc_while *)n;
                if (expr_mutates_this(s, cls, w->cond, depth)) return 1;
                if (body_mutates_this(s, cls, w->body, depth + 1)) return 1;
                break;
            }
            case MCN_FOR: {
                struct mc_for *fr = (struct mc_for *)n;
                if (expr_mutates_this(s, cls, fr->init, depth)) return 1;
                if (expr_mutates_this(s, cls, fr->cond, depth)) return 1;
                if (expr_mutates_this(s, cls, fr->step, depth)) return 1;
                if (body_mutates_this(s, cls, fr->body, depth + 1)) return 1;
                break;
            }
            case MCN_FOREACH: {
                struct mc_foreach *fe = (struct mc_foreach *)n;
                if (expr_mutates_this(s, cls, fe->col, depth)) return 1;
                if (body_mutates_this(s, cls, fe->body, depth + 1)) return 1;
                break;
            }
            case MCN_SWITCH: if (body_mutates_this(s, cls, ((struct mc_switch *)n)->cases, depth + 1)) return 1; break;
            case MCN_CASE: if (body_mutates_this(s, cls, ((struct mc_case *)n)->body, depth + 1)) return 1; break;
            case MCN_TRY: {
                struct mc_try *t = (struct mc_try *)n;
                if (body_mutates_this(s, cls, t->body, depth + 1)) return 1;
                if (body_mutates_this(s, cls, t->catches, depth + 1)) return 1;
                if (body_mutates_this(s, cls, t->finally_body, depth + 1)) return 1;
                break;
            }
            case MCN_CATCH: if (body_mutates_this(s, cls, ((struct mc_catch *)n)->body, depth + 1)) return 1; break;
            default: break;
        }
    }
    return 0;
}

/* 无函数体（外部类方法）→ 保守认为会修改接收者 */
static int fn_mutates_this(struct mc_sema *s, const struct mc_class *cls, const struct mc_node *fn, int depth)
{
    if (!fn || (fn->kind != MCN_METHOD && fn->kind != MCN_OVERRIDE)) return 1;
    const struct mc_node *body = cls_member_body(fn);
    if (!body) return 1;
    return body_mutates_this(s, cls, body, depth);
}

/* 被调方法是否**消费了接收者的某个拥有字段**（所有 return 都是 `this.<字段>`，且字段是拥有类型）：
 * 这种 getter 会把字段 move 出去（codegen 清掩码 + 清槽）→ 调用后读该字段是 use-after-move
 * 只看**本编译单元能看到函数体**的方法（外部类成员无 body → 判否，不误报） */
static int fn_consumes_this_field(struct mc_sema *s, struct mc_class *cls, const struct mc_node *mb,
                                  char *out, size_t cap)
{
    if (!cls || !mb || !cls_member_is_method(mb)) return 0;
    /* iteration 是**借用视图**协议（返回内部数组视图，不拷贝、不移出）：调用后字段仍可用
     * foreach (... in box) 归一出的 box.__iteration() 会把 box.items 误标 moved */
    if (mb->kind == MCN_ITERATION) return 0;
    const struct mc_node *body = cls_member_body(mb);
    if (!body) return 0;
    const char *fname = NULL;
    if (!returns_all_this_field(body, &fname) || !fname || !*fname) return 0;
    int hidden = 0;
    struct mc_node *fm = find_class_member(s, cls, fname, &hidden);
    if (!fm || fm->kind != MCN_FIELD) return 0;
    struct mc_type *ft = cls_member_type(fm);
    if (!ft) return 0;
    struct mc_sym *fs = class_sym_of_type(s, ft);
    struct mc_class *fc = fs ? (struct mc_class *)fs->node : NULL;
    int owning = (ft->tkind == MT_ARRAY) ||
                 (fc && fc->ckind != MCK_ENUM && !fc->is_copy);
    if (!owning) return 0;
    snprintf(out, cap, "%s", fname);
    return 1;
}

/* 按值使用一个 place → 所有权移出（调用点 / 初始化 / 赋值 / 返回 共用）
 *  - 变量：标记已移动；未初始化 / 借用内容（不拥有） / 借用中 → 报错
 *  - 成员链：记录路径（本函数内不得再读取）；根为 `this` → 允许（取得该字段的所有权）
 *  - 下标：字面量下标按 "arr[N]" 记账；动态下标无法静态区分 → 保守地把根变量整体标记为已移动
 *  - 三元 / 显式转换：递归到其分支/操作数（两侧都可能被移出）
 *  - 非 place（`new` / 调用结果 / 字面量 / `&expr`）：临时值或借用，无需记账 */
static void move_place(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return;
    if (n->kind == MCN_TERNARY) {
        struct mc_ternary *t = (struct mc_ternary *)n;
        move_place(s, t->a);
        move_place(s, t->b);
        return;
    }
    if (n->kind == MCN_CAST) { move_place(s, ((struct mc_cast *)n)->operand); return; }
    if (n->kind == MCN_IDENT) {
        struct mc_ident *id = (struct mc_ident *)n;
        if (id->bare_field) {
            sema_err(s, n->loc, "moving a field requires 'this.%s' (裸字段名只用于读取)", id->name);
            return;
        }
        struct mc_sym *sym = find_sym(s->cur, id->name);
        if (sym && sym->kind == SYM_VAR) {
            /* 未初始化由 check_read 报出（求值总在 move_place 之前） */
            if (sym->state == VS_BORROWED_MUT || sym->state == VS_BORROWED_IMMUT) {
                sema_err(s, n->loc, "cannot move '%s' while borrowed", id->name);
                return;
            }
            if (sym->state == VS_MOVED) {
                sema_err(s, n->loc, "use of moved value '%s'", id->name);
                return;
            }
            /* 非拥有（foreach / catch 变量、引用变量、非所有权来源初始化）→ 借用内容，不可移出
             * 未初始化情形已由 check_read 报错，不重复报 */
            if (sym->state != VS_UNINIT && !expr_yields_ownership(s, n)) {
                /* 枚举值是模块级静态单例（不拥有、不析构）；按值交给拥有型目标会让目标在作用域
                 * 结束时 `__free` 静态数据，故报错并提示改用引用绑定 */
                const struct mc_type *et = sym->type;
                struct mc_sym *ecs = et ? class_sym_of_type(s, et) : NULL;
                if (ecs && ecs->node && ((const struct mc_class *)ecs->node)->ckind == MCK_ENUM)
                    sema_err(s, n->loc, "cannot move enum value '%s' into an owning target: enum values are "
                                        "module-level singletons; bind them with a reference "
                                        "('Iface& r = e;') instead", id->name);
                else
                    sema_err(s, n->loc, "cannot move out of borrowed content '%s'", id->name);
                return;
            }
        }
        mark_moved(s, n);
        return;
    }
    if (n->kind == MCN_THIS || n->kind == MCN_SUPER) {
        sema_err(s, n->loc, "cannot move '%s': it is borrowed (return a reference '&' or a copy)",
                 n->kind == MCN_THIS ? "this" : "super");
        return;
    }
    if (n->kind != MCN_MEMBER && n->kind != MCN_INDEX) return;   /* 临时值 / 借用：无需记账 */
    struct mc_node *root = place_root(n);
    char path[256];
    int have_path = place_path(n, path, sizeof path);
    if (root && root->kind == MCN_THIS) {
        /* 从 `this` 的字段取得所有权（按值返回/传参 = 取走该字段）：允许，但本函数内不得再读取 */
        if (have_path) {
            if (path_moved(s, path)) { sema_err(s, n->loc, "use of moved value '%s'", path); return; }
            add_moved_path(s, path);
        }
        return;
    }
    struct mc_sym *sym = NULL;
    if (root && root->kind == MCN_IDENT)
        sym = find_sym(s->cur, ((struct mc_ident *)root)->name);
    if (sym && sym->kind == SYM_VAR) {
        const char *rn = ((struct mc_ident *)root)->name;
        /* 从借用内容（不拥有的变量）移出字段/元素 → 报错 */
        if (!sym->owns) {
            sema_err(s, n->loc, "cannot move out of borrowed content '%s'", rn);
            return;
        }
        if (sym->state == VS_BORROWED_MUT || sym->state == VS_BORROWED_IMMUT) {
            sema_err(s, n->loc, "cannot move '%s' while borrowed", rn);
            return;
        }
        if (sym->state == VS_MOVED) {
            sema_err(s, n->loc, "use of moved value '%s'", rn);
            return;
        }
    }
    if (n->kind == MCN_INDEX && !have_path) {
        if (sym && sym->kind == SYM_VAR) sym->state = VS_MOVED;   /* 动态下标：保守整变量失效 */
        return;
    }
    if (have_path) {
        if (path_moved(s, path)) { sema_err(s, n->loc, "use of moved value '%s'", path); return; }
        add_moved_path(s, path);
    }
}

/* 集合表达式是否是**临时数组值**（foreach 自动按值消费）
 * 只认「值本身是临时量」的形态：new 的任意数组形态（字面量 / 运行时长度 / 定长栈）、
 * 返回堆数组的调用、两侧都是临时量的三元、临时量的显式转换
 * **局部变量除外**：它是 place，要消费需显式写 move（保持借用视图语义） */
static int expr_is_temp_array(struct mc_sema *s, const struct mc_node *e)
{
    if (!e) return 0;
    switch (e->kind) {
        case MCN_NEW: {
            const struct mc_new *x = (const struct mc_new *)e;
            const struct mc_type *t = (const struct mc_type *)x->type;
            return t && t->tkind == MT_ARRAY;
        }
        case MCN_CALL: return mc_expr_is_fresh_heap_array(s->root, s->cur_body, e, 4);
        case MCN_TERNARY: {
            const struct mc_ternary *t = (const struct mc_ternary *)e;
            return expr_is_temp_array(s, t->a) && expr_is_temp_array(s, t->b);
        }
        case MCN_CAST: return expr_is_temp_array(s, ((const struct mc_cast *)e)->operand);
        default: return 0;
    }
}

/* `foreach (T x in move <place>)` 的消费：把数组 **place** 标记为已移出
 * 与 move_place 的「元素所有权」语义不同：这里消费的是整个数组值（块 + 元素），
 * 所以标量元素数组也能 move；但**借用视图**（数组形参 / 字段视图 / 字符串字面量视图）
 * 不拥有存储，消费它会让循环结束时释放别人的块 ⇒ 报借用内容不可移出
 * 字段（this.f / obj.f）与下标走 move_place 的路径记账（循环后读取报 use of moved value） */
static void move_array_place(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return;
    if (n->kind == MCN_CAST) { move_array_place(s, ((struct mc_cast *)n)->operand); return; }
    if (n->kind == MCN_IDENT) {
        struct mc_ident *id = (struct mc_ident *)n;
        if (id->bare_field) {
            sema_err(s, n->loc, "moving a field requires 'this.%s' (裸字段名只用于读取)", id->name);
            return;
        }
        struct mc_sym *sym = find_sym(s->cur, id->name);
        if (!sym || sym->kind != SYM_VAR) return;
        if (sym->state == VS_BORROWED_MUT || sym->state == VS_BORROWED_IMMUT) {
            sema_err(s, n->loc, "cannot move '%s' while borrowed", id->name);
            return;
        }
        if (sym->state == VS_MOVED) {
            sema_err(s, n->loc, "use of moved value '%s'", id->name);
            return;
        }
        if (!sym->arr_own) {
            sema_err(s, n->loc,
                     "cannot move array view '%s' by value: its storage is borrowed "
                     "(foreach without 'move' keeps the borrowed view)", id->name);
            return;
        }
        sym->state = VS_MOVED;
        return;
    }
    if (n->kind == MCN_MEMBER || n->kind == MCN_INDEX) { move_place(s, n); return; }
}

/* ---------- 前向声明 ---------- */
/* 拥有临时对象的**数组/类字段**不适于在原地继续用：临时对象在成员读取后即被销毁，
 * 它的数组缓冲 / 子对象随之释放 → 后续下标、嵌套访问或按值取出都读到已释放内存
 * （`h.get().buf[0]` 返回 239 而非 7；带析构函数时析构会先改写缓冲）
 * 与「临时数组不作为数组形参」同类：先绑定到变量（`Res r = h.get(); r.buf[0]`） */
static int temp_own_field_dangles(struct mc_sema *s, const struct mc_node *obj,
                                 const struct mc_type *ft, int recv_owning)
{
    if (!recv_owning || !ft) return 0;
    if (obj->kind != MCN_CALL && obj->kind != MCN_NEW) return 0;
    /* 数组字段：码生已把临时拥有对象的生命周期延长到块作用域结束→ 视图不再悬空 */
    if (ft->tkind == MT_ARRAY) return 0;
    if (ft->tkind != MT_PRIMARY) return 0;
    struct mc_sym *fcs = class_sym_of_type(s, ft);
    if (!fcs) return 0;
    return ((struct mc_class *)fcs->node)->ckind != MCK_ENUM;   /* 枚举是标量语义，安全 */
}


static struct mc_type *check_expr(struct mc_sema *s, struct mc_node *n);
static void check_stmt(struct mc_sema *s, struct mc_node *n);
static struct mc_type *check_expr_inner(struct mc_sema *s, struct mc_node *n);

/* 类的实际对齐值（自然对齐 8 与 #align / 字段 #align / 父类对齐取大）
 * 堆分配器只保证 16 字节对齐：new 的对象对齐超过 16 时报错 */
static int sema_class_align_rec(const struct mc_class *c, int depth)
{
    if (!c || depth > 32) return 8;
    int a = 8;
    if (c->attr_align > a) a = c->attr_align;
    if (c->ext_align > a) a = c->ext_align;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_FIELD) continue;
        const struct mc_member *f = (const struct mc_member *)m;
        if (f->attr_align > a) a = f->attr_align;
    }
    const struct mc_class *p = (const struct mc_class *)c->parent_resolved;
    if (p && p != c) {
        int pa = sema_class_align_rec(p, depth + 1);
        if (pa > a) a = pa;
    }
    return a;
}
static void check_stmt_inner(struct mc_sema *s, struct mc_node *n);
/* 递归深度上限（同 parser）：超限报错而非爆栈 */
#define MC_SEMA_MAX_DEPTH 4096
static void check_stmt_list(struct mc_sema *s, struct mc_node *stmts);
static int stmt_terminates(const struct mc_node *n);
/* 构造器的 super 规则（§7.10）：在字段初始化式**插入之前**调用 ——
 * 合成 `this.<字段> = <初值>;` 会前插到 `super(...)` 之前，若此时才查
 * 「super 是否为第一条语句」，插入的 store 会被当成首句 ⇒ 误报
 * （`class D extends Base { self s32 f = 1; D() { super(3); } }` 会被错误拒绝） */
static void check_ctor_super(struct mc_sema *s, struct mc_class *c, struct mc_member *ctor);
static void check_func_body(struct mc_sema *s, struct mc_node *params,
                            struct mc_node *body, struct mc_type *ret, mc_src_loc loc);

/* 检查赋值左侧（lvalue）：不检查 moved（允许移动后重新赋值）；重新赋值即重新初始化，取消 move 标记 */
static struct mc_type *check_lvalue_inner(struct mc_sema *s, struct mc_node *n);
static struct mc_type *check_lvalue(struct mc_sema *s, struct mc_node *n)
{
    struct mc_type *t = check_lvalue_inner(s, n);
    if (type_any_volatile(t)) s->uses_volatile = 1;
    return t;
}
static struct mc_type *check_lvalue_inner(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return NULL;
    switch (n->kind) {
        case MCN_IDENT: {
            struct mc_ident *id = (struct mc_ident *)n;
            s->ambiguous = 0;
            struct mc_sym *sym = find_sym(s->cur, id->name);
            if (!sym && s->ambiguous) {
                sema_err(s, n->loc, "ambiguous name '%s' (imported from more than one namespace)", id->name);
                return NULL;
            }
            /* 与读取路径同判据：命中**来自全局作用域**（本 namespace 成员 / import /
             * 文件局部声明）时，同类同名字段优先；写裸字段名会落到 import 上并报出
             * 误导性的 "'f' is not assignable"，正确诊断是「需写 this.f」
             * 局部变量 / 形参在块作用域 ⇒ 优先 */
            int from_global = (s->global && sym && find_sym(s->global, id->name) == sym);
            if (!sym || from_global) {
                if (s->cur_class && !s->in_static) {
                    int hid = 0;
                    struct mc_node *fm = find_class_member(s, s->cur_class, id->name, &hid);
                    if (fm && fm->kind == MCN_FIELD) {
                        sema_err(s, n->loc, "assigning a field requires 'this.%s' (规范 7.7 用 this 访问成员)",
                                 id->name);
                        return NULL;
                    }
                }
                if (!sym) {
                    if (s->in_static && s->cur_class) {
                        int hid = 0;
                        struct mc_node *fm = find_class_member(s, s->cur_class, id->name, &hid);
                        if (fm && fm->kind == MCN_FIELD) {
                            sema_err(s, n->loc, "instance field '%s' of class '%s' is not available in a "
                                                "static method; access it through an object",
                                     id->name, s->cur_class->name ? s->cur_class->name : "?");
                            return NULL;
                        }
                    }
                    if (vis_hidden(s, id->name))
                        sema_err(s, n->loc, "identifier '%s' is not visible in this file%s",
                                 id->name, vis_hint(s, id->name));
                    else
                        sema_err(s, n->loc, "undefined identifier '%s'%s", id->name, name_hint(s, id->name));
                    return NULL;
                }
            }
            if (sym->kind != SYM_VAR) { sema_err(s, n->loc, "'%s' is not assignable", id->name); return NULL; }
            if (sym->node && sym->node->kind == MCN_GLOBAL) id->resolved_global = sym->node;
            /* readonly：对象只读；全局只读对象的存储在只读段，本地引用型变量只限制对象不改绑定 */
            if (sym->type && type_any_readonly(sym->type)) {
                int is_global = sym->node && sym->node->kind == MCN_GLOBAL;
                int ref_like = (sym->type->tkind == MT_ARRAY || sym->type->tkind == MT_PTR ||
                                sym->type->tkind == MT_REF);
                if (!ref_like && sym->type->tkind == MT_PRIMARY && sym->type->name &&
                    !is_basic_name(sym->type->name)) {
                    struct mc_sym *cs = class_sym_of_type(s, sym->type);
                    if (cs && cs->kind == SYM_CLASS) {
                        const struct mc_class *cc = (const struct mc_class *)cs->node;
                        ref_like = cc->ckind != MCK_ENUM && !cc->is_copy;
                    }
                }
                if (is_global || !ref_like) {
                    sema_err(s, n->loc, "cannot assign to 'readonly' value '%s' (its object is read-only)", id->name);
                    return NULL;
                }
            }
            if (sym->node && sym->node->kind == MCN_GLOBAL && sym->type) {
                if (sym->type->tkind == MT_ARRAY) {
                    sema_err(s, n->loc, "cannot assign to a global array object '%s' (assign its elements instead)", id->name);
                    return NULL;
                }
                if (sym->type->tkind == MT_PRIMARY && sym->type->name && !is_basic_name(sym->type->name)) {
                    struct mc_sym *cs = class_sym_of_type(s, sym->type);
                    if (cs && cs->kind == SYM_CLASS && ((const struct mc_class *)cs->node)->is_copy) {
                        sema_err(s, n->loc, "cannot assign to a global copy class object '%s' (assign its fields instead)", id->name);
                        return NULL;
                    }
                }
            }
            /* 规范 3.7：`final` 变量一旦赋值不可再修改（含复合赋值与自增自减，它们都走 check_lvalue） */
            if (sym->is_final) {
                sema_err(s, n->loc, "cannot assign to 'final' variable '%s' "
                                    "(drop 'final' or assign at its declaration — 规范 3.7)", id->name);
                return NULL;
            }
            if (sym->state == VS_BORROWED_MUT || sym->state == VS_BORROWED_IMMUT)
                sema_err(s, n->loc, "cannot assign to '%s' while borrowed", id->name);
            if (sym->state == VS_MOVED || sym->state == VS_UNINIT) sym->state = VS_ALIVE;   /* 赋值 = 初始化 */
            clear_moved_subtree(s, id->name);                       /* 该变量之下的 place 全部重新初始化 */
            sema_add_ref_name_typed(s, id->name, n->loc, sym->decl_loc,
                                    (s->uctx && s->uctx->file) ? s->uctx->file : NULL,
                                    sym->is_param ? "param" : "var", sym->type);
            return sym->type;
        }
        case MCN_NS_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            const char *qns = ns_qual_of(m->obj);
            int nv = 0;
            s->ambiguous = 0;
            struct mc_sym *sym = qns ? find_sym_qual(s, qns, m->name, &nv) : NULL;
            if (!sym) {
                sema_err(s, n->loc, "undefined namespace member '%s::%s'%s",
                         qns ? qns : "?", m->name, nv ? vis_hint(s, m->name) : "");
                return NULL;
            }
            if (sym->kind != SYM_VAR) {
                sema_err(s, n->loc, "'%s::%s' is not assignable", qns, m->name);
                return NULL;
            }
            if (sym->node && sym->node->kind == MCN_GLOBAL) m->resolved_global = sym->node;
            if (sym->type && type_any_readonly(sym->type)) {
                int is_global = sym->node && sym->node->kind == MCN_GLOBAL;
                int ref_like = (sym->type->tkind == MT_ARRAY || sym->type->tkind == MT_PTR ||
                                sym->type->tkind == MT_REF);
                if (!ref_like && sym->type->tkind == MT_PRIMARY && sym->type->name &&
                    !is_basic_name(sym->type->name)) {
                    struct mc_sym *cs = class_sym_of_type(s, sym->type);
                    if (cs && cs->kind == SYM_CLASS) {
                        const struct mc_class *cc = (const struct mc_class *)cs->node;
                        ref_like = cc->ckind != MCK_ENUM && !cc->is_copy;
                    }
                }
                if (is_global || !ref_like) {
                    sema_err(s, n->loc, "cannot assign to 'readonly' value '%s::%s' (its object is read-only)", qns, m->name);
                    return NULL;
                }
            }
            if (sym->is_final) {
                sema_err(s, n->loc, "cannot assign to 'final' variable '%s::%s' "
                                    "(drop 'final' or assign at its declaration — 规范 3.7)", qns, m->name);
                return NULL;
            }
            if (sym->node && sym->node->kind == MCN_GLOBAL && sym->type) {
                if (sym->type->tkind == MT_ARRAY) {
                    sema_err(s, n->loc, "cannot assign to a global array object '%s::%s' (assign its elements instead)", qns, m->name);
                    return NULL;
                }
                if (sym->type->tkind == MT_PRIMARY && sym->type->name && !is_basic_name(sym->type->name)) {
                    struct mc_sym *cs = class_sym_of_type(s, sym->type);
                    if (cs && cs->kind == SYM_CLASS && ((const struct mc_class *)cs->node)->is_copy) {
                        sema_err(s, n->loc, "cannot assign to a global copy class object '%s::%s' (assign its fields instead)", qns, m->name);
                        return NULL;
                    }
                }
            }
            if (sym->state == VS_MOVED || sym->state == VS_UNINIT) sym->state = VS_ALIVE;
            return sym->type;
        }
        case MCN_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            /* `Color.Red` / `ns::Color.Red`：成员访问的对象为**枚举类名**，非值（规范 7.4） */
            {
                struct mc_class *ec = enum_prefix_class(s, m->obj);
                if (ec) {
                    struct mc_enum_const *kc = find_enum_const_owner(s, ec, m->name, NULL);
                    if (!kc) {
                        sema_err(s, n->loc, "enum '%s' has no constant '%s'%s", ec->name, m->name,
                                 enum_const_typo_hint(s, ec, m->name));
                        return NULL;
                    }
                    kc->used = 1;
                    /* 常量被访问 ⇒ 枚举类本身也算「被使用」（只访问常量的枚举会被误报 unused） */
                    for (struct mc_sym *y = s->global ? s->global->syms : NULL; y; y = y->next)
                        if (y->kind == SYM_CLASS && y->node == (const struct mc_node *)ec) {
                            y->used = 1;
                            break;
                        }
                    sema_add_ref_name(s, m->name, m->name_loc, kc->base.loc,
                                      ec->base.src_file, "enumConstant");
                    return mk_primary(ec->name);          /* 常量的类型就是该枚举 */
                }
            }
            struct mc_type *ot = check_expr(s, m->obj);
            if (!ot) return NULL;
            struct mc_type *tt = ref_target(ot);
            if (tt->tkind != MT_PRIMARY) { sema_err(s, n->loc, "member access on non-class"); return NULL; }
            if (is_error_type(s, tt)) return NULL;   /* 类型本身未解析：已报过，不再补噪音 */
            int amb_m = 0;
            struct mc_class *cls = recv_member_owner(s, tt, m->name, &amb_m);
            if (amb_m) { type_param_ambiguous_err(s, m->name_loc, m->name, tt); return NULL; }
            if (!cls) {
                /* 与类型解析路径一致：给「不可见 / 文件局部 / 作用域不对」补一句可操作提示 */
                const char *h = (tt->name && !is_basic_name(tt->name)) ? name_hint(s, tt->name) : "";
                sema_err(s, n->loc, "'%s' is not a class%s%s", type_str(ot), type_param_hint(s, tt), h);
                return NULL;
            }
            int hidden = 0;
            struct mc_node *mb = find_class_member(s, cls, m->name, &hidden);
            if (!mb) {
                if (hidden) sema_err(s, n->loc, "member '%s' of class '%s' is not accessible from this file%s",
                                     m->name, cls->name, member_vis_hint(s, cls, m->name));
                else sema_err(s, n->loc, "class '%s' has no member '%s'%s%s", cls->name, m->name,
                              parent_ambiguity_hint(cls), member_typo_hint(s, cls, m->name));
                return NULL;
            }
            { char path[256];                                       /* 重新赋值该字段 = 重新初始化 */
              if (place_path(n, path, sizeof path)) clear_moved_subtree(s, path); }
            if (cls_member_is_method(mb))
                sema_err(s, n->loc, "class '%s' has no field '%s'%s", cls->name, m->name,
                         parent_ambiguity_hint(cls));
            /* 泛型实例的字段类型要做**类型参数替换**（`Pair<s32, s32> p; p.a = 5` 的目标类型是 s32） */
            {
                struct mc_type *ft = cls_member_type(mb);
                if (ft && cls->generics && tt->generics)
                    ft = subst_type(ft, cls->generics->params, tt->generics->params);
                if (temp_own_field_dangles(s, m->obj, ft, is_owning_type(s, tt)))
                    sema_err(s, n->loc, "%s field '%s' of a temporary object would dangle "
                                        "(the temporary is destroyed right after this read); "
                                        "bind it to a variable first",
                             ft->tkind == MT_ARRAY ? "array" : "class", m->name);
                sema_add_ref_name_typed(s, m->name, m->name_loc, mb->loc, cls->base.src_file, "field", ft);
                if (mb->kind == MCN_FIELD) ((struct mc_member *)mb)->used = 1;
                {
                    int obj_ro = type_any_readonly(ot);
                    int field_ro = type_any_readonly(ft);
                    if (obj_ro) {
                        sema_err(s, n->loc, "cannot assign to a field of a 'readonly' value");
                        return NULL;
                    }
                    if (field_ro) {
                        struct mc_class *fowner = NULL;
                        struct mc_node *fnode = assign_target_field(s, m, &fowner);
                        (void)fnode;
                        int init_in_ctor = fowner && fowner == s->cur_class && s->in_ctor &&
                                           m->obj && m->obj->kind == MCN_THIS;
                        if (!init_in_ctor) {
                            sema_err(s, n->loc, "cannot assign to 'readonly' field '%s' (only its declaring class constructor may initialize it)", m->name);
                            return NULL;
                        }
                    }
                    if (obj_ro || field_ro || type_any_volatile(ot) || type_any_volatile(ft))
                        return type_qual_view_force(ft, obj_ro || field_ro,
                                                   type_any_volatile(ot) || type_any_volatile(ft));
                }
                return ft;
            }
        }
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            struct mc_type *ot = check_expr(s, x->obj);
            check_expr(s, x->idx);
            if (!ot) return NULL;
            if (ot->tkind == MT_PTR) {
                if (type_any_readonly(ot) || type_any_readonly(ot->elem)) {
                    sema_err(s, n->loc, "cannot assign to an element of a 'readonly' value");
                    return NULL;
                }
                if (type_any_volatile(ot) || type_any_volatile(ot->elem))
                    return type_vol_view_force(ot->elem);
                return ot->elem;   /* `p[i] = v`（规范 3.3 C 语义） */
            }
            if (ot->tkind != MT_ARRAY) { sema_err(s, n->loc, "indexing a non-array"); return NULL; }
            if (type_any_readonly(ot) || type_any_readonly(ot->elem)) {
                sema_err(s, n->loc, "cannot assign to an element of a 'readonly' value");
                return NULL;
            }
            { char path[256];                                       /* 重新赋值该元素 = 重新初始化 */
              if (place_path(n, path, sizeof path)) clear_moved_subtree(s, path); }
            /* 写元素 ⇒ 记下该下标已被写（字面量下标记入位图，读取处据此精确报警）
             * 非字面量下标（或 >= 64）无法精确跟踪 ⇒ 清「可能存在未写元素」标记
             * （保守：循环里 `a[i] = …` 之后不再对同数组报警，避免误伤合法用法） */
            if (x->obj && x->obj->kind == MCN_IDENT) {
                struct mc_sym *bs = find_sym(s->cur, ((struct mc_ident *)x->obj)->name);
                if (bs && bs->kind == SYM_VAR && bs->elems_uninit) {
                    if (x->idx && x->idx->kind == MCN_INT_LIT) {
                        long iv = (long)((struct mc_int_lit *)x->idx)->value;
                        if (iv >= 0 && iv < 64) bs->elems_written |= (1ull << iv);
                        else bs->elems_uninit = 0;
                    } else {
                        bs->elems_uninit = 0;
                    }
                }
            }
            if (type_any_volatile(ot) || type_any_volatile(ot->elem))
                return type_vol_view_force(ot->elem);
            return ot->elem;
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            if (u->op == OP_STAR) {          /* `*p = v`：通过裸指针写回 */
                struct mc_type *pt = check_expr(s, u->operand);
                if (pt && pt->tkind == MT_PTR) {
                    /* 普通类值在表示上就是对象指针：`*p = v` 会覆盖对象首字（虚表指针），
                     * 非有意义的「写回」；基础类型/枚举/数组元素的 `*p = v` 保持 C 语义 */
                    const struct mc_type *e = pt->elem;
                    struct mc_sym *cs = (e && e->tkind == MT_PRIMARY) ? class_sym_of_type(s, e) : NULL;
                    if (cs && cs->kind == SYM_CLASS) {
                        struct mc_class *cc = (struct mc_class *)cs->node;
                        if (cc->ckind != MCK_ENUM && !cc->is_copy) {
                            sema_err(s, n->loc,
                                     "cannot assign a managed class value through '%s*' "
                                     "(it would overwrite the object header); bind a reference "
                                     "'%s& r = *p' and assign its fields", type_str(e), type_str(e));
                            return NULL;
                        }
                    }
                    if (type_any_readonly(pt) || type_any_readonly(e)) {
                        sema_err(s, n->loc, "cannot assign through a 'readonly' pointer");
                        return NULL;
                    }
                    if (type_any_volatile(pt) || type_any_volatile(e))
                        return type_vol_view_force(pt->elem);
                    return pt->elem;
                }
                sema_err(s, n->loc, "cannot assign through non-pointer");
                return NULL;
            }
            sema_err(s, n->loc, "expression is not assignable");
            return NULL;
        }
        default:
            sema_err(s, n->loc, "expression is not assignable");
            return NULL;
    }
}

/* ---------- 类型解析 ---------- */

/* 名字是否为当前类的泛型类型参数 */
static int is_type_param(struct mc_sema *s, const char *name)
{
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        if (pa->name && strcmp(pa->name, name) == 0) { pa->used = 1; return 1; }
    }
    return 0;
}

/* 记录泛型类型参数引用（--refs-json 的 typeParam 类型；LSP hover/重命名用）
 * 同时把参数标记为已使用（--warnings 未使用类型参数） */
static int type_param_ref(struct mc_sema *s, const struct mc_type *t)
{
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        if (pa->name && t->name && strcmp(pa->name, t->name) == 0) {
            /* 类型参数声明文件 = 类声明所在文件（参数节点自身不带 src_file）
             * LSP 重命名要据此把声明与使用处一起改 */
            const char *decl_file = (s->cur_class && s->cur_class->base.src_file)
                                  ? s->cur_class->base.src_file
                                  : ((s->uctx && s->uctx->file) ? s->uctx->file : NULL);
            pa->used = 1;
            sema_add_ref_name(s, t->name, t->base.loc, p->loc, decl_file, "typeParam");
            return 1;
        }
    }
    return 0;
}

/* 整数类型的取值范围（常量初值/赋值/返回值的越界检查）
 * 只覆盖可精确表示的宽度；64 位类型不在此列（字面量本身就是 long long） */
static int int_type_bounds(const char *name, long long *lo, long long *hi)
{
    if (!name) return 0;
    struct { const char *n; long long lo, hi; } t[] = {
        {"u8", 0, 255}, {"s8", -128, 127},
        {"u16", 0, 65535}, {"s16", -32768, 32767},
        {"u32", 0, 4294967295LL}, {"s32", -2147483648LL, 2147483647LL},
        {"char", 0, 255},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (strcmp(t[i].n, name) == 0) { *lo = t[i].lo; *hi = t[i].hi; return 1; }
    return 0;
}

/* 常量整数表达式折叠（`+ - *` 与一元正负号）：成功返回 1；溢出/不可折叠返回 0
 * 仅用于 `--warnings` 的「常量表达式溢出」检查，不影响求值语义 */
static int const_fold_int_expr(struct mc_node *n, long long *out)
{
    if (!n) return 0;
    if (n->kind == MCN_INT_LIT) { *out = ((struct mc_int_lit *)n)->value; return 1; }
    if (n->kind == MCN_UNARY) {
        struct mc_unary *u = (struct mc_unary *)n;
        long long v;
        if ((u->op == OP_MINUS || u->op == OP_PLUS) && const_fold_int_expr(u->operand, &v)) {
            *out = (u->op == OP_MINUS) ? -v : v;
            return 1;
        }
        return 0;
    }
    if (n->kind != MCN_BINARY) return 0;
    struct mc_binary *b = (struct mc_binary *)n;
    if (b->op != OP_PLUS && b->op != OP_MINUS && b->op != OP_STAR) return 0;
    long long a, c;
    if (!const_fold_int_expr(b->l, &a) || !const_fold_int_expr(b->r, &c)) return 0;
    long long v;
    if (__builtin_add_overflow(a, c, &v)) return 0;
    if (b->op == OP_MINUS) {
        if (__builtin_sub_overflow(a, c, &v)) return 0;
    } else if (b->op == OP_STAR) {
        if (__builtin_mul_overflow(a, c, &v)) return 0;
    }
    *out = v;
    return 1;
}

/* 隐式转换的常量越界：`u8 b = 300;` / `s32 x = 2147483648;` 按模截断时
 * 运行期得到 44 / -2147483648；显式转换 `(u8)300` 仍允许（有意截断） */
/* 只认「字面量 + 一元正负号」形式：折叠后的复杂常量里可能含未定义运算
 * （如 `1 << (0-1)`、`INT_MIN / -1`），对它们的越界判定会与既有诊断重复 */
static int const_literal_int(struct mc_node *n, long long *out)
{
    if (!n) return 0;
    if (n->kind == MCN_INT_LIT) { *out = ((struct mc_int_lit *)n)->value; return 1; }
    if (n->kind == MCN_CHAR_LIT) {
        const char *t = ((struct mc_ident *)n)->name;
        if (!t || !t[0]) return 0;
        if (t[1] == '\\' && t[2]) {
            char e = t[2];
            *out = (e == 'n') ? '\n' : (e == 't') ? '\t' : (e == 'r') ? '\r' : (e == '0') ? 0 : e;
        } else *out = (unsigned char)t[1];
        return 1;
    }
    if (n->kind == MCN_UNARY) {
        struct mc_unary *u = (struct mc_unary *)n;
        long long v = 0;
        if (u->op == OP_MINUS && const_literal_int(u->operand, &v)) { *out = -v; return 1; }
        if (u->op == OP_PLUS && const_literal_int(u->operand, &v)) { *out = v; return 1; }
    }
    return 0;
}

static void check_const_fits(struct mc_sema *s, const struct mc_type *dst,
                             struct mc_node *rhs, const char *what)
{
    if (!dst || !rhs) return;
    if (dst->tkind != MT_PRIMARY) return;
    long long lo = 0, hi = 0;
    if (!int_type_bounds(dst->name, &lo, &hi)) return;
    long long v = 0;
    if (!const_literal_int(rhs, &v)) return;
    if (v < lo || v > hi)
        sema_warn(s, rhs->loc,
                  "%s: constant %lld does not fit in '%s' (range %lld..%lld); "
                  "the value is truncated to the low bits (规范未定义，实现行为)",
                  what, v, dst->name, lo, hi);
}

static void resolve_type(struct mc_sema *s, struct mc_type *t)
{
    if (!t) return;
    if (type_any_volatile(t)) s->uses_volatile = 1;
    if (t->tkind == MT_PRIMARY) {
        if (type_param_ref(s, t)) return;        /* 泛型参数：有效（并记录引用） */
        if (!is_basic_name(t->name)) {
            struct mc_sym *cs = NULL;
            if (t->ns_qual) {
                /* 限定类型名 `ns::Type`（规范 4.2/8）：命名空间须可见（自身/已 import） */
                int nv = 0;
                s->ambiguous = 0;
                cs = find_sym_qual(s, t->ns_qual, t->name, &nv);
                if (!cs) {
                    if (nv)
                        sema_err(s, t->base.loc, "type '%s::%s' is not accessible from this file%s",
                                 t->ns_qual, t->name, vis_hint(s, t->name));
                    else
                        sema_err(s, t->base.loc, "unknown type '%s::%s' "
                                                 "(namespace '%s' must be this file's namespace or imported)",
                                 t->ns_qual, t->name, t->ns_qual);
                    return;
                }
            } else {
                s->ambiguous = 0;
                cs = find_sym(s->global, t->name);
                if (!cs && s->ambiguous) {
                    sema_err(s, t->base.loc, "ambiguous type name '%s' (imported from more than one namespace)",
                             t->name);
                    return;
                }
            }
            /* 盖章：这个类型指向的**类声明**（codegen 用它取代「按源码名猜测」，见 ast.h）
             * 泛型用法也盖章，但 codegen 的 class_type_name 对泛型仍走 mangle_type（键=name+实参） */
            if (cs && cs->kind == SYM_CLASS) {
                t->resolved = (const struct mc_class *)cs->node;
                cs->used = 1;   /* 未使用类警告用（--warnings）：类型出现即算使用 */
                const struct mc_class *rc = (const struct mc_class *)cs->node;
                const char *rkind = (rc->ckind == MCK_INTERFACE) ? "interface"
                                  : (rc->ckind == MCK_ENUM) ? "enum" : "class";
                sema_add_ref_name(s, t->name, t->base.loc, rc->base.loc, rc->base.src_file, rkind);
            }
            if (!cs || cs->kind != SYM_CLASS) {
                if (cs || vis_hidden(s, t->name))
                    sema_err(s, t->base.loc, "type '%s' is not visible in this file%s",
                             t->name, vis_hint(s, t->name));
                else
                    sema_err(s, t->base.loc, "unknown type '%s'%s", t->name, name_hint(s, t->name));
            }
            else if (!t->generics && ((struct mc_class *)cs->node)->generics) {
                /* **缺类型实参**的泛型类：`G g;` / `G f;` / `G p;` 会被静默接受，
                 * 而 `T` 在此时完全未绑定（布局/签名无定义）；与「泛型枚举」「泛型基类」
                 * 同一原则：未定义语义 ⇒ 明确拒绝
                 * （`new G(...)` 的目标类型也走这里，故要求写 `new G<...>(...)`） */
                sema_err(s, t->base.loc,
                         "generic class '%s' requires type arguments (write '%s<...>')",
                         t->name, t->name);
            }
            else if (t->generics) {
                /* 泛型使用：验证类型参数数量匹配 */
                int want = 0, got = 0;
                struct mc_class *gc = (struct mc_class *)cs->node;
                if (gc->generics) for (struct mc_node *p = gc->generics->params; p; p = p->next) want++;
                for (struct mc_node *a = t->generics->params; a; a = a->next) { got++; resolve_type(s, ((struct mc_param *)a)->type); }
                /* 库里的泛型**类**（非接口）：元数据只有布局与签名，**没有方法体** ⇒ 消费侧
                 * 不做本地特化（特化出来的类方法体是空的，链接期 undefined symbol，或更糟：
                 * 静默生成错代码）；复用库里**已预编译**的实例（`instance Holder<s32>;`）
                 * 接口是例外：接口没有方法体，消费侧按 `implements I<s32>` 本地特化
                 * ⇒ 走下面原来的逻辑
                 *
                 * 判据在 arity 之外单独看：补上 gparams 后 `want == got` 会绕过 arity 检查，
                 * 「库里没预编译 Holder<f64>」因此被静默接受 */
                if (gc->base.is_external && gc->ckind != MCK_INTERFACE && gc->generics) {
                    if (want != got)
                        sema_err(s, t->base.loc, "generic type '%s' expects %d type argument(s), got %d",
                                 t->name, want, got);
                    else {
                        /* 先看库里是否**已预编译**该实例化：元数据里有 `cls …Holder$s32`
                         * （字段类型已按实参替换），直接取用即可，无需库带泛型源码 */
                        char ikey[512];
                        mangle_inst_key(t, ikey, sizeof ikey, 0, gc->base.src_file);
                        struct mc_class *inst = find_class_by_name(s, ikey);
                        if (!inst && gc->symname) {
                            /* 裸名键歧义（两个库导出同名泛型类）⇒ 模板符号名 + 实参身份的键唯一 */
                            char qkey[1024];
                            snprintf(qkey, sizeof qkey, "%s", gc->symname);
                            for (const struct mc_node *a = t->generics->params; a; a = a->next) {
                                char tmp[256];
                                mangle_inst_key(((const struct mc_param *)a)->type, tmp, sizeof tmp, 1,
                                                gc->base.src_file);
                                strncat(qkey, "$", sizeof qkey - strlen(qkey) - 1);
                                strncat(qkey, tmp, sizeof qkey - strlen(qkey) - 1);
                            }
                            inst = find_class_by_symname(s, qkey);
                        }
                        if (inst) { t->resolved = inst; return; }
                        sema_err(s, t->base.loc,
                                 "library metadata has generic class '%s' but no precompiled instance for these "
                                 "type arguments; instantiate it inside the library (e.g. 'instance %s<...>;') "
                                 "or compile the library source together with this unit",
                                 t->name, t->name);
                    }
                    return;
                }
                if (want != got) {
                    /* 元数据**也**记泛型类的参数表（codegen `gparams`），
                     * 所以 want 对库类同样可靠 ⇒ 实参个数本身错了就照实报 arity
                     * 只有「个数对、但库里没预编译这个实例」才归为「库没这个实例化」 */
                    if (gc->base.is_external) {
                        /* 先看库里是否**已预编译**该实例化：元数据里有 `cls …Holder$As32`
                         * （字段类型已按实参替换），直接取用即可，无需库带泛型源码 */
                        char ikey[512];
                        mangle_inst_key(t, ikey, sizeof ikey, 0, gc->base.src_file);
                        struct mc_class *inst = find_class_by_name(s, ikey);
                        if (!inst && gc->symname) {
                            /* 裸名键歧义（两个库导出同名泛型类）⇒ 模板符号名 + 实参身份的键唯一 */
                            char qkey[1024];
                            snprintf(qkey, sizeof qkey, "%s", gc->symname);
                            for (const struct mc_node *a = t->generics->params; a; a = a->next) {
                                char tmp[256];
                                mangle_inst_key(((const struct mc_param *)a)->type, tmp, sizeof tmp, 1,
                                                gc->base.src_file);
                                strncat(qkey, "$", sizeof qkey - strlen(qkey) - 1);
                                strncat(qkey, tmp, sizeof qkey - strlen(qkey) - 1);
                            }
                            inst = find_class_by_symname(s, qkey);
                        }
                        if (inst) { t->resolved = inst; return; }
                    }
                    if (gc->base.is_external && !gc->generics)
                        /* 老库连 gparams 都没有 ⇒ 元数据里查不到参数表，
                         * 保留原来那条消息（它已经把「两条出路」说清楚了） */
                        sema_err(s, t->base.loc,
                                 "cannot instantiate generic class '%s' from library metadata: the library was "
                                 "compiled without this instantiation, and its type parameters are not recorded; "
                                 "compile the library source instead (pass the .mor as an input, or make the "
                                 "source newer than the installed .lib so source priority applies)",
                                 t->name);
                    else if (gc->base.is_external)
                        /* 新库：参数表在元数据里、实参个数也对，只是库里确实没预编译这个实例 */
                        sema_err(s, t->base.loc,
                                 "library metadata has generic class '%s' but no precompiled instance for these "
                                 "type arguments; instantiate it inside the library (e.g. 'instance %s<...>;') "
                                 "or compile the library source together with this unit",
                                 t->name, t->name);
                    else {
                        sema_err(s, t->base.loc, "generic type '%s' expects %d type argument(s), got %d",
                                 t->name, want, got);
                        /* 规范 9.2：「暂只支持**单上界**」；麻烦在于 `T extends A, B`
                         * 在语法上**与两个类型参数完全同形**（`T` 带上界 A、`B` 无上界），
                         * 因此只能在实参个数不匹配时把声明参数列表摊开、并对
                         * 「前一个有上界、后一个没有」这一常见误写给出明确提示 */
                        if (gc->generics) {
                            char desc[400]; desc[0] = 0;
                            int prior_bound = 0, trailing_unbound = 0;
                            for (const struct mc_node *p = gc->generics->params; p; p = p->next) {
                                const struct mc_param *gp = (const struct mc_param *)p;
                                size_t l = strlen(desc);
                                snprintf(desc + l, sizeof desc - l, "%s'%s'%s", l ? ", " : "",
                                         gp->name ? gp->name : "?",
                                         gp->has_bound ? " (has a bound)" : "");
                                if (gp->has_bound) prior_bound = 1;
                                else if (!p->next) trailing_unbound = prior_bound;
                            }
                            sema_err(s, t->base.loc, "note: '%s' declares type parameter(s) %s",
                                     t->name, desc);
                            if (trailing_unbound)
                                sema_err(s, t->base.loc,
                                         "note: multi-bound 'T extends A, B' is not supported (规范 9.2 supports a "
                                         "single upper bound); the trailing name was parsed as a separate type "
                                         "parameter — declare a single bound");
                        }
                    }
                }
                if (want == got) {
                    int nest = generic_nest_depth(t);
                    if (nest > MC_GENERIC_NEST_MAX && !s->generic_nest_reported) {
                        s->generic_nest_reported = 1;
                        sema_err(s, t->base.loc,
                                 "generic type nesting is too deep (%d levels; limit %d — codegen 的实例名"
                                 " mangling 缓冲为固定大小，过深会被截断成重复符号)",
                                 nest, MC_GENERIC_NEST_MAX);
                    }
                }
                /* 规范 10.4 + 泛型：`copy class P<T> { T v; }` 用**所有权类**实例化时，
                 * 声明期检查只看到语法类型 `T`（非所有权类）⇒ `P<Foo>` 静默通过，
                 * 而复制类按值赋值/传参就是浅拷贝一个拥有资源的对象（违反 §10.4）
                 * 在特化处按**替换后的字段类型**再查一遍 */
                if (gc->is_copy && gc->generics && want == got) {
                    for (const struct mc_node *m = gc->members; m; m = m->next) {
                        if (m->kind != MCN_FIELD) continue;
                        const struct mc_member *fm = (const struct mc_member *)m;
                        if (!fm->type || !fm->name) continue;
                        struct mc_type *ft = subst_type(fm->type, gc->generics->params, t->generics->params);
                        if (ft && is_owning_type(s, ft))
                            sema_err(s, t->base.loc,
                                     "copy class instance '%s'<...> cannot have owning class field '%s' of type '%s' "
                                     "(the type parameter was substituted at this instantiation; 规范 10.4)",
                                     t->name, fm->name, type_str(ft));
                    }
                }
                /* 规范 9.2：类型参数的上界（`T extends 父类/接口`）在**实例化处**校验
                 * `has_bound` 只用于「泛型体内部能否通过上界访问成员」，此处补实参校验
                 * ⇒ `Holder<Plain>`（Plain 未实现 Named）报错 */
                if (want == got && gc->generics) {
                    struct mc_node *bp = gc->generics->params;
                    struct mc_node *ba = t->generics->params;
                    for (; bp && ba; bp = bp->next, ba = ba->next) {
                        struct mc_param *pp = (struct mc_param *)bp;
                        const struct mc_type *at = ((const struct mc_param *)ba)->type;
                        if (!at || !at->name) continue;
                        /* 逐个要求检查 —— 类 = 同类/子类；接口 = 实现
                         * 基础类型 = **同名精确**（整数之间的隐式宽化不算满足约束） */
                        for (const struct mc_node *bb = pp->bounds; bb; bb = bb->next) {
                            const struct mc_type *bt = (const struct mc_type *)bb;
                            if (!bt->name) continue;
                            int ok;
                            if (is_basic_name(bt->name)) {
                                ok = at->tkind == MT_PRIMARY && at->name &&
                                     strcmp(at->name, bt->name) == 0;
                            } else {
                                struct mc_sym *bcs = class_sym_of_type(s, bt);
                                struct mc_class *bc = (bcs && bcs->kind == SYM_CLASS)
                                                        ? (struct mc_class *)bcs->node : NULL;
                                ok = strcmp(at->name, bt->name) == 0 ||
                                     is_subclass(s, at->name, bt->name) ||
                                     (bc && bc->ckind == MCK_INTERFACE &&
                                      implements_interface(s, at->name, bt->name));
                            }
                            if (!ok)
                                sema_err(s, t->base.loc,
                                         "type argument '%s' for type parameter '%s' does not satisfy "
                                         "its requirement '%s'",
                                         at->name, pp->name ? pp->name : "?", bt->name);
                        }
                    }
                }
            }
        }
    } else {
        resolve_type(s, t->elem);
    }
}

/* 限定名 `ns::name` 里的命名空间段：`ns::f` 的限定表达式是一个标识符
 * 多段（`a.b::c`）时取**末段**为命名空间名——命名空间的身份就是它自己的名字，包路径由 import
 * 建立；取错时不会静默成功（find_sym_qual 要求该命名空间对本文件可见） */
/* 限定段：`ns` / `a.b::X` 的 `a.b` 链；返回静态环形缓冲 */
static const char *ns_qual_of(const struct mc_node *obj)
{
    static char bufs[4][512];
    static int bi = 0;
    if (!obj) return NULL;
    if (obj->kind == MCN_IDENT) return ((const struct mc_ident *)obj)->name;
    if (obj->kind != MCN_MEMBER && obj->kind != MCN_NS_MEMBER) return NULL;
    const struct mc_node *segs[32];
    int n = 0;
    for (const struct mc_node *x = obj; x && n < 32; ) {
        if (x->kind == MCN_IDENT) { segs[n++] = x; x = NULL; }
        else if (x->kind == MCN_MEMBER || x->kind == MCN_NS_MEMBER) {
            segs[n++] = x;
            x = ((const struct mc_memberx *)x)->obj;
        } else return NULL;
    }
    if (n == 1) return ((const struct mc_ident *)segs[0])->name;
    char *b = bufs[bi++ & 3];
    size_t pos = 0; b[0] = 0;
    for (int i = n - 1; i >= 0; i--) {
        const char *nm = segs[i]->kind == MCN_IDENT
                       ? ((const struct mc_ident *)segs[i])->name
                       : ((const struct mc_memberx *)segs[i])->name;
        if (!nm) return NULL;
        int w = snprintf(b + pos, sizeof bufs[0] - pos, "%s%s", pos ? "." : "", nm);
        if (w < 0 || (size_t)w >= sizeof bufs[0] - pos) return NULL;
        pos += (size_t)w;
    }
    return b;
}

/* 类名引用表达式（静态方法调用与静态方法值访问共用）：`C` / `ns::C` / `ns.C`
 * 局部变量 / 形参 / 全局值优先：`C` 命中非类符号时返回 NULL（按普通作用域规则）
 * out_sym 非 NULL 时带回解析到的类符号（调用方盖章 used / 引用 / 码生） */
static struct mc_class *class_ref_of_expr(struct mc_sema *s, const struct mc_node *e,
                                          int qual_scope, struct mc_sym **out_sym)
{
    if (out_sym) *out_sym = NULL;
    if (!e) return NULL;
    if (e->kind == MCN_IDENT) {
        /* qual_scope：`::` 限定路径按命名空间解析，忽略局部值遮蔽；点号路径局部值优先 */
        struct mc_sym *y = find_sym(qual_scope ? s->global : s->cur,
                                    ((const struct mc_ident *)e)->name);
        if (y && y->kind == SYM_CLASS) {
            if (out_sym) *out_sym = y;
            return (struct mc_class *)y->node;
        }
        return NULL;
    }
    if (e->kind == MCN_NS_MEMBER) {
        struct mc_memberx *m = (struct mc_memberx *)e;
        const char *qns = ns_qual_of(m->obj);
        int nv = 0;
        if (!qns || !m->name) return NULL;
        s->ambiguous = 0;
        struct mc_sym *y = find_sym_qual(s, qns, m->name, &nv);
        if (y && y->kind == SYM_CLASS) {
            if (out_sym) *out_sym = y;
            return (struct mc_class *)y->node;
        }
        return NULL;
    }
    if (e->kind == MCN_MEMBER) {
        /* `ns.C` 点号限定：根标识符不是任何值绑定（与 `ns.f(...)` 的判定一致） */
        struct mc_memberx *m = (struct mc_memberx *)e;
        const struct mc_node *root = m->obj;
        while (root && root->kind == MCN_MEMBER) root = ((const struct mc_memberx *)root)->obj;
        if (!root || root->kind != MCN_IDENT) return NULL;
        if (!qual_scope && find_sym(s->cur, ((const struct mc_ident *)root)->name)) return NULL;
        const char *qns = ns_qual_of(m->obj);
        int nv = 0;
        if (!qns || !m->name) return NULL;
        s->ambiguous = 0;
        struct mc_sym *y = find_sym_qual(s, qns, m->name, &nv);
        if (y && y->kind == SYM_CLASS) {
            if (out_sym) *out_sym = y;
            return (struct mc_class *)y->node;
        }
        return NULL;
    }
    return NULL;
}

/* 类自己声明的静态方法（按名，忽略可见性；诊断提示用） */
static const struct mc_member *find_static_method_raw(const struct mc_class *c, const char *name)
{
    if (!c || !name) return NULL;
    for (const struct mc_node *m = c->members; m; m = m->next)
        if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static &&
            ((const struct mc_member *)m)->name &&
            strcmp(((const struct mc_member *)m)->name, name) == 0)
            return (const struct mc_member *)m;
    return NULL;
}

/* 父类链上声明的静态方法（v1 不继承：只用于给 `Sub.m()` / `obj.m()` 提示正确的类名） */
static const struct mc_member *find_static_ancestor(struct mc_sema *s, const struct mc_class *c,
                                                    const char *name, const struct mc_class **owner)
{
    if (owner) *owner = NULL;
    for (const struct mc_class *k = class_parent_view(s, c); k; k = class_parent_view(s, k)) {
        const struct mc_member *sm = find_static_method_raw(k, name);
        if (sm) {
            if (owner) *owner = k;
            return sm;
        }
    }
    return NULL;
}

/* 类（含继承链）里是否有名为 name 的实例成员（字段 / 方法 / override / iteration） */
static int class_has_instance_member(struct mc_sema *s, const struct mc_class *c, const char *name)
{
    if (!c || !name) return 0;
    for (const struct mc_class *k = c; k; k = class_parent_view(s, k)) {
        for (const struct mc_node *m = k->members; m; m = m->next) {
            if (m->kind == MCN_METHOD) {
                const struct mc_member *mm = (const struct mc_member *)m;
                if (!mm->is_static && mm->name && strcmp(mm->name, name) == 0) return 1;
            } else if (m->kind == MCN_FIELD) {
                const struct mc_member *mm = (const struct mc_member *)m;
                if (mm->name && strcmp(mm->name, name) == 0) return 1;
            } else if (m->kind == MCN_OVERRIDE) {
                const struct mc_override *ov = (const struct mc_override *)m;
                if ((ov->name && strcmp(ov->name, name) == 0) ||
                    (ov->iface_method && strcmp(ov->iface_method, name) == 0)) return 1;
            } else if (m->kind == MCN_ITERATION) {
                if (strcmp(name, "__iteration") == 0) return 1;
            }
        }
    }
    return 0;
}

/* ---------- 实参检查 ---------- */
/* pre != NULL 时：实参类型已在重载解析里**求值过一次**（多候选路径），这里直接用
 * pre[i]（可能为 NULL，表示该实参已报错），不再重复 check_expr
 * 借用标记 / 所有权移动 / 临时数组检查的顺序与单候选路径完全一致 */
static void check_call_args_impl(struct mc_sema *s, struct mc_node *params,
                                 struct mc_node *args, mc_src_loc loc,
                                 const struct mc_node *gparams, const struct mc_node *gargs,
                                 const struct mc_type *pre[], int npre)
{
    int np = 0, na = 0;
    struct mc_param *vparam = NULL;
    for (struct mc_node *p = params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        if (pa->varargs) vparam = pa;   /* 变参（规范 6.4）：最后一个形参 */
        np++;
    }
    for (struct mc_node *a = args; a; a = a->next) na++;
    if (na > 32) {
        /* codegen 的实参数组容量是 32（MC_MAX_ARGS）：超出时**静默截断** → 调用到错的实参组合 */
        sema_err(s, loc, "too many arguments (%d > 32)", na);
        return;
    }
    if (vparam) {
        if (na < np - 1) {
            sema_err(s, loc, "function expects at least %d argument(s), got %d", np - 1, na);
            return;
        }
    } else if (np != na) {
        sema_err(s, loc, "function expects %d argument(s), got %d", np, na);
        return;
    }
    struct mc_node *p = params, *a = args;
    struct mc_borrow *temp[16]; int nt = 0;
    for (int ai = 0; p && a && !((struct mc_param *)p)->varargs; p = p->next, a = a->next, ai++) {
        struct mc_param *pa = (struct mc_param *)p;
        struct mc_type *pt = pa->type;
        if (gparams && gargs) pt = subst_type(pt, gparams, gargs);
        struct mc_type *at = (pre && ai < npre) ? (struct mc_type *)pre[ai] : check_expr(s, a);
        /* 规范 3.3/10.2 的示例把 place 直接传给引用形参（`read(v)`）→ 隐式建立借用
         * 显式 `&v` 也照旧接受（下面的临时借用分支） */
        int implicit_ref = 0;
        if (pt && pt->tkind == MT_REF && at && at->tkind != MT_REF &&
            (a->kind == MCN_IDENT || a->kind == MCN_THIS) &&
            type_compatible(s, ref_target(pt), at)) {
            implicit_ref = 1;
            if (a->kind == MCN_IDENT) {   /* `this` 不记借用（接收者自身） */
                struct mc_borrow *b = mark_borrow(s, a, pa->is_final);
                if (b && nt < 16) temp[nt++] = b;
            }
        }
        if (at && !implicit_ref && !type_compatible(s, pt, at))
            sema_err(s, a->loc, "argument type mismatch: expected '%s', got '%s'",
                     type_str(pt), type_str(at));
        else if (at && !implicit_ref && pt)
            check_const_fits(s, pt, a, "argument");   /* 实参常量窄化越界（与赋值/返回同类提示） */
        /* 显式 `&var` 实参传给引用形参：临时借用（调用结束恢复） */
        if (a->kind == MCN_UNARY) {
            struct mc_unary *au = (struct mc_unary *)a;
            if (au->op == OP_AMP && au->operand->kind == MCN_IDENT && nt < 16) {
                /* `final T&` 形参是不可变借用（规范 10.2：可多份并存）→ 借用记录按形参 finality 建 */
                struct mc_borrow *b = mark_borrow(s, au->operand, pa->is_final);
                if (b) temp[nt++] = b;
            }
        }
        /* 数组形参是**借用视图**（规范第 10 章：数组是值、`T[]*` 才是裸指针）：把 `new T[n]` / 返回堆数组的
         * 调用这类**直接临时量**传进去，临时量无人释放（泄漏），且被调方留存视图即悬空 → 编译期拒绝
         * **具名局部变量不算临时量**：变量自己持有块并在作用域退出时释放，传进去的是它的视图
         * 放宽：`MCN_CALL`（返回堆数组的调用）与 `MCN_NEW`（运行时长度堆数组）直接作实参**允许**——
         * codegen 在调用返回后释放该临时块（`emit_free_temp_array`，含拥有类元素逐个释放），
         * 常见写法 `println(substring(s, 1, 3))` 不再需要先绑定；其它临时形态（三元/下标等）仍拒绝 */
        if (pt && pt->tkind == MT_ARRAY && a->kind != MCN_IDENT &&
            a->kind != MCN_CALL && a->kind != MCN_NEW &&
            mc_expr_is_fresh_heap_array(s->root, s->cur_body, a, 4))
            sema_err(s, a->loc,
                     "temporary array cannot be passed to an array parameter (array parameters are borrowed views); "
                     "bind it to a variable first");
        /* 形参为所有权类型且实参为 place → 所有权移出（变量/成员/下标，见 move_place） */
        if (is_owning_type(s, pt))
            move_place(s, a);
    }
    /* 变参尾部实参：逐个按元素类型检查（打包成 `T[]`）；拥有类元素所有权移交数组
     *
     * **转发的特例**：尾部恰有 1 个实参、其类型是 `T[]` 且与变参元素类型 `T` 相同时，
     * 视为「把已有的 `T[]` 整体转发给变参」—— 常见写法
     *
     *     void logAll(s32... xs) { }
     *     s32  sum(s32... xs)  { return forward(xs); }   // 把 xs 再传出去
     *
     * 语义等价于 `f(xs[0], xs[1], …)`（codegen 直接把这个数组当作已打包结果，不再二次打包）
     * 只允许**元素类型完全相同**；`s32[]` 传给 `s64...` 这类仍需显式逐元素转换 */
    if (vparam) {
        struct mc_type *et = vparam->type;
        if (gparams && gargs) et = subst_type(et, gparams, gargs);
        struct mc_node *ta = args;
        for (int i = 0; i < np - 1 && ta; i++) ta = ta->next;
        int ti = np - 1;                 /* 尾部第一个实参在 pre[] 里的下标 */
        int tail = 0;
        for (struct mc_node *q = ta; q; q = q->next) tail++;
        /* 转发形态：唯一尾部实参且静态类型就是 `T[]` */
        int forwarding = 0;
        if (tail == 1 && ta && et) {
            struct mc_type *at = (pre && ti < npre) ? (struct mc_type *)pre[ti] : check_expr(s, ta);
            if (at && at->tkind == MT_ARRAY && at->elem && type_eq(at->elem, et)) forwarding = 1;
            else if (at && et && !type_compatible(s, et, at))
                sema_err(s, ta->loc, "varargs element type mismatch: expected '%s', got '%s'",
                         type_str(et), type_str(at));
            else if (at && et)
                check_const_fits(s, et, ta, "varargs element");
            /* 转发的源数组是**借用视图**：所有权留在调用方，不 move */
            if (!forwarding && et && is_owning_type(s, et)) move_place(s, ta);
        } else {
            for (; ta; ta = ta->next, ti++) {
                struct mc_type *at = (pre && ti < npre) ? (struct mc_type *)pre[ti] : check_expr(s, ta);
                if (at && et && !type_compatible(s, et, at))
                    sema_err(s, ta->loc, "varargs element type mismatch: expected '%s', got '%s'",
                             type_str(et), type_str(at));
                else if (at && et)
                    check_const_fits(s, et, ta, "varargs element");
                if (et && is_owning_type(s, et)) move_place(s, ta);
            }
        }
    }
    /* 调用结束：恢复引用实参的临时借用；**逆序**恢复：同一目标可有多个借用，
     * 借用的 prev 形成栈，按后进先出还原（恢复成中间状态 → 借用状态泄漏，
     * 之后对同一个变量的合法调用会被误报「already immutably borrowed」） */
    for (int i = nt - 1; i >= 0; i--) unborrow(s, temp[i]);
}

/* 单候选路径的入口：实参逐个 check_expr（既有行为，零漂移） */
static void check_call_args(struct mc_sema *s, struct mc_node *params,
                            struct mc_node *args, mc_src_loc loc,
                            const struct mc_node *gparams, const struct mc_node *gargs)
{
    check_call_args_impl(s, params, args, loc, gparams, gargs, NULL, 0);
}

/* 语句链里查找 `super(...)` 调用（skip_first 时跳过第一条语句）
 * 函数/构造器体是 MCN_BLOCK（内含语句链），非语句链本身 */
static struct mc_call *scan_super_call(struct mc_node *st, int skip_first)
{
    if (skip_first && st) st = st->next;
    for (; st; st = st->next) {
        if (st->kind == MCN_EXPR_STMT) {
            struct mc_stmtexpr *e = (struct mc_stmtexpr *)st;
            if (e->expr && e->expr->kind == MCN_CALL && ((struct mc_call *)e->expr)->fn->kind == MCN_SUPER)
                return (struct mc_call *)e->expr;
        } else if (st->kind == MCN_BLOCK) {
            struct mc_call *inner = scan_super_call(((struct mc_block *)st)->body, 0);
            if (inner) return inner;
        }
    }
    return NULL;
}

/* 构造器体**第一条语句**是否为 `super(args);`（规范 7.10 要求它是第一条语句）
 * 只看第一条语句本身，整链搜索会把「后面某条是 super」误判为已满足 */
static struct mc_call *ctor_first_super(struct mc_node *body)
{
    struct mc_node *b = (body && body->kind == MCN_BLOCK) ? ((struct mc_block *)body)->body : body;
    if (!b || b->kind != MCN_EXPR_STMT) return NULL;
    struct mc_stmtexpr *e = (struct mc_stmtexpr *)b;
    if (e->expr && e->expr->kind == MCN_CALL && ((struct mc_call *)e->expr)->fn->kind == MCN_SUPER)
        return (struct mc_call *)e->expr;
    return NULL;
}

/* 在构造器体中查找**非第一条**的 super(...) 调用（用于报错） */
static struct mc_call *ctor_late_super(struct mc_node *body)
{
    struct mc_node *b = (body && body->kind == MCN_BLOCK) ? ((struct mc_block *)body)->body : body;
    return scan_super_call(b, 1);
}

/* ---------- 重载解析 ---------- */

#define SEMA_MAX_CANDS 64
#define SEMA_MAX_CALL_ARGS 32

/* 类型**身份**比较（精确期用）：比 type_eq 多一条「类 resolved 指针相同」
 * （不同 namespace 的同名类是两个不同的类型）；泛型实参递归按身份比 */
static int type_identical(const struct mc_type *a, const struct mc_type *b)
{
    if (!a || !b) return 0;
    if (a->tkind != b->tkind) return 0;
    if (a->tkind == MT_PRIMARY) {
        int same_class = 0;
        if (a->resolved && b->resolved) {
            const struct mc_class *ra = class_identity(a->resolved);
            const struct mc_class *rb = class_identity(b->resolved);
            if (ra != rb) return 0;
            same_class = 1;   /* 同一类：实例上下文的发射名与源码名不参与比较 */
        }
        if (!same_class && (!a->name || !b->name || strcmp(a->name, b->name) != 0)) return 0;
        int na = 0, nb = 0;
        if (a->generics) for (const struct mc_node *p = a->generics->params; p; p = p->next) na++;
        if (b->generics) for (const struct mc_node *p = b->generics->params; p; p = p->next) nb++;
        if (na != nb) return 0;
        const struct mc_node *pa = a->generics ? a->generics->params : NULL;
        const struct mc_node *pb = b->generics ? b->generics->params : NULL;
        for (; pa && pb; pa = pa->next, pb = pb->next)
            if (!type_identical(((const struct mc_param *)pa)->type, ((const struct mc_param *)pb)->type))
                return 0;
        return 1;
    }
    return type_identical(a->elem, b->elem);
}

/* ---------- 泛型函数/方法：按需单态化 ----------
 * 声明本身只校验类型参数表（约束/重名/形态），函数体在**实例化**时按替换后的类型
 * 完整检查一遍：T 因此有具体宽度/所有权/成员，调用点也按具体类型解析
 * 实例键 = 声明身份 + 实参类型键；同一实例只生成一份（递归泛型调用复用同一节点） */

/* 类型参数表里是否声明了 name */
static const struct mc_param *generic_param_named(const struct mc_node *gparams, const char *name)
{
    if (!name) return NULL;
    for (const struct mc_node *p = gparams; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (pa->name && strcmp(pa->name, name) == 0) return pa;
    }
    return NULL;
}

/* 函数/方法声明是否带类型参数表 */
static int is_generic_fn(const struct mc_member *m)
{
    return m && m->base.kind == MCN_METHOD && m->generics && m->generics->params;
}

/* 类型里是否出现**当前上下文**的类型参数（泛型类方法体里的 T）：这类实参不能
 * 交给泛型函数单态化（外层类型尚未确定），明确报错，不生成半特化实例 */
static int type_has_active_type_param(struct mc_sema *s, const struct mc_type *t)
{
    if (!t) return 0;
    if (t->tkind == MT_PRIMARY) {
        if (is_type_param(s, t->name)) return 1;
        if (t->generics)
            for (const struct mc_node *a = t->generics->params; a; a = a->next)
                if (type_has_active_type_param(s, ((const struct mc_param *)a)->type)) return 1;
        return 0;
    }
    return type_has_active_type_param(s, t->elem);
}

/* 类型参数表长度 */
static int generic_params_count(const struct mc_node *gparams)
{
    int n = 0;
    for (const struct mc_node *p = gparams; p; p = p->next) n++;
    return n;
}

/* turbofish 显式类型实参：解析成具体类型并取个数
 * 返回 -1 = 已报错（未知类型 / 当前上下文的类型参数），0 = 未写显式实参，n = 个数
 * 未知类型由 resolve_type 报；上下文类型参数不能做实参与推断路径同一口径 */
static int resolve_explicit_type_args(struct mc_sema *s, const struct mc_generics *targs,
                                      mc_src_loc loc, const struct mc_type *out[SEMA_MAX_CALL_ARGS])
{
    if (!targs) return 0;
    int n = 0;
    for (const struct mc_node *p = targs->params; p; p = p->next) {
        if (p->kind != MCN_PARAM) continue;
        struct mc_type *at = ((const struct mc_param *)p)->type;
        if (at) resolve_type(s, at);
        if (is_error_type(s, at)) return -1;
        if (type_has_active_type_param(s, at)) {
            sema_err(s, at ? at->base.loc : loc,
                     "type argument '%s' refers to a type parameter of the enclosing context "
                     "(the enclosing type parameter is not concrete yet)", type_str(at));
            return -1;
        }
        if (n < SEMA_MAX_CALL_ARGS) out[n] = at;
        n++;
    }
    return n;
}

/* 要求类型是否被实参满足（与泛型类实例化处同一口径）：
 * 基础类型 = 同名精确；类 = 同类/子类；接口 = 实现 */
static int type_arg_satisfies(struct mc_sema *s, const struct mc_type *at, const struct mc_type *bt)
{
    if (!at || !at->name || !bt || !bt->name) return 1;
    if (is_basic_name(bt->name))
        return at->tkind == MT_PRIMARY && at->name && strcmp(at->name, bt->name) == 0;
    struct mc_sym *bcs = class_sym_of_type(s, bt);
    struct mc_class *bc = (bcs && bcs->kind == SYM_CLASS) ? (struct mc_class *)bcs->node : NULL;
    return strcmp(at->name, bt->name) == 0 ||
           is_subclass(s, at->name, bt->name) ||
           (bc && bc->ckind == MCK_INTERFACE && implements_interface(s, at->name, bt->name));
}

/* 推断出的实参逐个校验 require 约束（诊断落在调用点） */
static int check_type_arg_bounds(struct mc_sema *s, const struct mc_node *gparams,
                                 const struct sig_env *binds, mc_src_loc loc,
                                 const char *fn_name)
{
    int bad = 0;
    for (const struct mc_node *p = gparams; p; p = p->next) {
        const struct mc_param *pp = (const struct mc_param *)p;
        const struct mc_type *at = env_lookup(binds, pp->name);
        if (!at || !at->name) continue;
        for (const struct mc_node *bb = pp->bounds; bb; bb = bb->next) {
            const struct mc_type *bt = (const struct mc_type *)bb;
            if (!bt->name) continue;
            if (!type_arg_satisfies(s, at, bt)) {
                bad++;
                sema_err(s, loc,
                         "type argument '%s' for type parameter '%s' of function '%s' does not satisfy "
                         "its requirement '%s'",
                         type_str(at), pp->name ? pp->name : "?", fn_name ? fn_name : "?",
                         type_str(bt));
            }
        }
    }
    return bad;
}

/* 把推断结果登记进绑定环境；同一参数两次推出不同类型 → 冲突 */
static int generic_bind(struct sig_env *b, const char *name, const struct mc_type *at)
{
    if (!name || !at || b->n >= SEMA_MAX_ENV) return 1;
    const struct mc_type *old = env_lookup(b, name);
    if (old) return type_identical(old, at) ? 1 : 0;
    b->name[b->n] = name;
    b->val[b->n] = at;
    b->n++;
    return 1;
}

/* 形参与实参的类型统一：只看类型参数的位置（T / T[] / Pair<T>），
 * 返回 1 = 无冲突；0 = 同一 T 推出两个不同实参 */
static int infer_unify(struct mc_sema *s, const struct mc_node *gparams,
                       const struct mc_type *pt, const struct mc_type *at,
                       struct sig_env *binds)
{
    if (!pt || !at) return 1;
    if (pt->tkind == MT_PRIMARY && generic_param_named(gparams, pt->name)) {
        if (at->tkind == MT_PRIMARY && at->name && strcmp(at->name, "null") == 0)
            return 1;   /* null 推不出类型：留给「无法推断」诊断 */
        return generic_bind(binds, pt->name, at);
    }
    if (pt->tkind == MT_PRIMARY && at->tkind == MT_PRIMARY) {
        if (!pt->generics || !at->generics) return 1;
        const struct mc_node *pa = pt->generics->params;
        const struct mc_node *aa = at->generics->params;
        for (; pa && aa; pa = pa->next, aa = aa->next)
            if (!infer_unify(s, gparams, ((const struct mc_param *)pa)->type,
                             ((const struct mc_param *)aa)->type, binds))
                return 0;
        return 1;
    }
    if (pt->tkind == at->tkind)
        return infer_unify(s, gparams, pt->elem, at->elem, binds);
    /* 数组形参接受指针实参（ABI 同为首地址） */
    if ((pt->tkind == MT_ARRAY && at->tkind == MT_PTR) ||
        (pt->tkind == MT_PTR && at->tkind == MT_ARRAY))
        return infer_unify(s, gparams, pt->elem, at->elem, binds);
    return 1;
}

/* 由形参表 + 实参静态类型推断类型实参；返回 1 = 每个类型参数都有唯一实参
 * 0 = 缺推断或冲突（report 时已报诊断）；at[] 可为 NULL（已报错的实参） */
static int infer_generic_args(struct mc_sema *s, const struct mc_member *decl,
                              const struct mc_node *params, const struct mc_node *args,
                              const struct mc_type *const *at, int na,
                              struct sig_env *binds, mc_src_loc loc, int report)
{
    const struct mc_node *gparams = decl->generics ? decl->generics->params : NULL;
    memset(binds, 0, sizeof *binds);
    int i = 0, conflict = 0, nullarg = 0;
    const struct mc_node *p = params;
    const struct mc_node *a = args;
    for (; p && i < na; p = p->next, a = a ? a->next : NULL, i++) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (pa->varargs) {
            /* 变参：尾部每个实参都参与元素类型的推断；唯一尾实参是数组时按整体转发 */
            int tail = na - i;
            if (tail == 1 && at[i] && at[i]->tkind == MT_ARRAY)
                infer_unify(s, gparams, pa->type, at[i]->elem, binds);
            else
                for (int k = i; k < na; k++)
                    if (!infer_unify(s, gparams, pa->type, at[k], binds)) conflict = 1;
            i = na;
            break;
        }
        if (at[i] && at[i]->tkind == MT_PRIMARY && at[i]->name &&
            strcmp(at[i]->name, "null") == 0)
            nullarg = 1;
        if (!infer_unify(s, gparams, pa->type, at[i], binds)) conflict = 1;
    }
    (void)a;
    int missing = 0;
    for (const struct mc_node *g = gparams; g; g = g->next) {
        const struct mc_param *gp = (const struct mc_param *)g;
        if (!env_lookup(binds, gp->name)) missing = 1;
    }
    if (report) {
        if (conflict)
            sema_err(s, loc, "conflicting type arguments inferred for generic function '%s'",
                     decl->name ? decl->name : "?");
        else if (missing)
            for (const struct mc_node *g = gparams; g; g = g->next) {
                const struct mc_param *gp = (const struct mc_param *)g;
                if (env_lookup(binds, gp->name)) continue;
                sema_err(s, loc,
                         "cannot infer type argument for '%s' in call to generic function '%s'%s",
                         gp->name ? gp->name : "?", decl->name ? decl->name : "?",
                         nullarg ? " (the argument is 'null')" : "");
            }
    }
    return !conflict && !missing;
}

/* 选中的泛型函数/方法：推断 → 约束校验 → 单态化实例 → 实例形参表
 * at[] 是**已求值一次**的实参静态类型（multi 路径复用 call_choice.pre） */
static struct mc_member *instantiate_selected_generic(struct mc_sema *s, const struct mc_member *decl,
                                                      struct mc_class *owner,
                                                      const struct mc_node *params,
                                                      struct mc_node *args, mc_src_loc loc,
                                                      const struct mc_type **at, int na,
                                                      const struct mc_type *const *xt, int xn,
                                                      int report)
{
    const struct mc_node *gparams = decl->generics ? decl->generics->params : NULL;
    if (!gparams) {
        if (report && xn > 0)
            sema_err(s, loc, "'%s' is not a generic function (remove the type arguments)",
                     decl->name ? decl->name : "?");
        return NULL;
    }
    struct sig_env binds;
    if (xn > 0) {
        /* turbofish：显式实参优先，不再推断；个数必须在进入实例化前对上，
         * 不匹配时类型参数错位绑定 */
        int want = generic_params_count(gparams);
        if (want != xn) {
            if (report)
                sema_err(s, loc, "generic function '%s' expects %d type argument(s), got %d",
                         decl->name ? decl->name : "?", want, xn);
            return NULL;
        }
        memset(&binds, 0, sizeof binds);
        int i = 0;
        for (const struct mc_node *p = gparams; p && i < xn && binds.n < SEMA_MAX_ENV;
             p = p->next, i++) {
            const struct mc_param *pp = (const struct mc_param *)p;
            if (!pp->name || !xt[i]) continue;
            binds.name[binds.n] = pp->name;
            binds.val[binds.n] = xt[i];
            binds.n++;
        }
    } else if (!infer_generic_args(s, decl, params, args, at, na, &binds, loc, report)) {
        return NULL;
    }
    /* 外层类型参数不能作为实参（泛型类方法体里的 T）：模板的延迟实例化未支持 */
    for (const struct mc_node *p = gparams; p; p = p->next) {
        const struct mc_param *pp = (const struct mc_param *)p;
        if (type_has_active_type_param(s, env_lookup(&binds, pp->name))) {
            sema_err(s, loc, "generic function '%s' cannot be instantiated with a type parameter here "
                             "(the enclosing type parameter is not concrete yet)",
                     decl->name ? decl->name : "?");
            return NULL;
        }
    }
    if (check_type_arg_bounds(s, gparams, &binds, loc, decl->name) > 0) return NULL;
    return instantiate_generic_fn(s, decl, owner, &binds, loc);
}

/* 求值实参类型（多候选路径已求值过，复用 pre 避免二次求值） */
static int eval_call_types(struct mc_sema *s, struct mc_node *args,
                           const struct mc_type **pre, int npre,
                           const struct mc_type **at, mc_src_loc loc)
{
    int na = args_count(args);
    if (na > SEMA_MAX_CALL_ARGS) {
        sema_err(s, loc, "too many arguments (%d > %d)", na, SEMA_MAX_CALL_ARGS);
        return -1;
    }
    int i = 0;
    for (struct mc_node *a = args; a && i < na; a = a->next, i++) {
        if (pre && i < npre) at[i] = pre[i];
        else at[i] = check_expr(s, a);
    }
    return na;
}

/* 深拷贝一个函数/方法声明，并替换类型参数 */
static struct mc_member *clone_fn_decl(const struct mc_member *src,
                                       const struct mc_node *gparams,
                                       const struct mc_node *gargs)
{
    struct mc_member *d = (struct mc_member *)calloc(1, sizeof *d);
    if (!d) return NULL;
    d->base.kind = MCN_METHOD;
    d->base.loc = src->base.loc;
    d->base.src_file = src->base.src_file;
    d->base.unit_id = src->base.unit_id;
    d->access = src->access;
    d->is_final = src->is_final;
    d->is_abstract = src->is_abstract;
    d->abstract_explicit = src->abstract_explicit;
    d->name = src->name ? strdup(src->name) : NULL;
    d->sig_text = src->sig_text ? strdup(src->sig_text) : NULL;
    d->decl_pkg = src->decl_pkg;
    d->decl_ns = src->decl_ns;
    d->attr_section_name = src->attr_section_name ? strdup(src->attr_section_name) : NULL;
    d->attr_align = src->attr_align;
    d->type = mc_clone_type(src->type, gparams, gargs);
    d->params = mc_clone_list(src->params, gparams, gargs);
    d->body = mc_clone_list(src->body, gparams, gargs);
    d->generics = NULL;
    d->is_generic_inst = 1;
    d->used = 1;
    return d;
}

/* 实例键：声明身份 + 实参类型键（与签名键同一套 mangle，保证符号安全） */
static void fn_inst_key_into(char *buf, size_t n, const struct mc_member *decl,
                             const struct mc_class *owner, const struct mc_node *gparams,
                             const struct sig_env *binds)
{
    size_t used = 0;
    buf[0] = '\0';
    const char *base = owner ? (owner->symname ? owner->symname : owner->name)
                             : (decl->symname ? decl->symname : decl->name);
    used = (size_t)snprintf(buf, n, "%s.%s%s", base ? base : "?",
                            decl->name ? decl->name : "?",
                            decl->sig_text ? decl->sig_text : "");
    for (const struct mc_node *p = gparams; p && used + 2 < n; p = p->next) {
        const struct mc_param *pp = (const struct mc_param *)p;
        char t[512];
        type_key_into(env_lookup(binds, pp->name), t, sizeof t);
        buf[used++] = '|';
        buf[used] = '\0';
        used = sig_append(buf, n, used, t);
    }
}

/* 在实例表里查（NULL = 新建） */
static struct fn_inst *find_fn_inst(struct mc_sema *s, const char *key)
{
    for (struct fn_inst *f = s->fn_insts; f; f = f->next)
        if (f->key && strcmp(f->key, key) == 0) return f;
    return NULL;
}

/* 按需生成一个泛型函数/方法的单态化实例并检查其函数体
 * 先登记再检查：递归泛型调用（f<T> 体内再调 f<T>）因此复用同一节点 */
static struct mc_member *instantiate_generic_fn(struct mc_sema *s, const struct mc_member *decl,
                                                struct mc_class *owner,
                                                const struct sig_env *binds, mc_src_loc loc)
{
    const struct mc_node *gparams = decl->generics ? decl->generics->params : NULL;
    char key[2048];
    fn_inst_key_into(key, sizeof key, decl, owner, gparams, binds);
    struct fn_inst *hit = find_fn_inst(s, key);
    if (hit) return hit->inst;
    if (s->fn_inst_count >= 512) {
        sema_err(s, loc, "too many generic function instantiations (limit 512)");
        return NULL;
    }
    if (s->fn_inst_depth >= 64) {
        sema_err(s, loc, "generic function instantiation nesting is too deep (limit 64)");
        return NULL;
    }
    /* 实参表：gparams 顺序 + 推断结果 */
    struct mc_node *gargs = NULL, **tail = &gargs;
    for (const struct mc_node *p = gparams; p; p = p->next) {
        const struct mc_param *pp = (const struct mc_param *)p;
        struct mc_param *ap = (struct mc_param *)calloc(1, sizeof *ap);
        if (!ap) break;
        ap->base.kind = MCN_PARAM;
        ap->name = pp->name ? strdup(pp->name) : NULL;
        ap->type = (struct mc_type *)env_lookup(binds, pp->name);
        *tail = (struct mc_node *)ap;
        tail = &ap->base.next;
    }
    struct mc_member *inst = clone_fn_decl(decl, gparams, gargs);
    if (!inst) return NULL;
    inst->base.loc = loc;   /* 诊断指向调用点（声明处已由模板检查覆盖） */
    /* 发射符号：顶层 = 声明符号 + $实参；方法 = 方法名 + $实参（gen_func 拼类前缀/签名） */
    char suffix[1024];
    suffix[0] = '\0';
    size_t su = 0;
    for (const struct mc_node *p = gparams; p && su + 2 < sizeof suffix; p = p->next) {
        const struct mc_param *pp = (const struct mc_param *)p;
        char t[512];
        type_key_into(env_lookup(binds, pp->name), t, sizeof t);
        suffix[su++] = '$';
        suffix[su] = '\0';
        su = sig_append(suffix, sizeof suffix, su, t);
    }
    if (owner) {
        char nm[1024];
        snprintf(nm, sizeof nm, "%s%s", decl->name ? decl->name : "?", suffix);
        free(inst->name);
        inst->name = strdup(nm);
        inst->symname = NULL;
    } else {
        char nm[2048];
        snprintf(nm, sizeof nm, "%s%s", decl->symname ? decl->symname : decl->name, suffix);
        inst->symname = strdup(nm);
    }
    /* 登记（先于函数体检查） */
    struct fn_inst *rec = (struct fn_inst *)calloc(1, sizeof *rec);
    if (!rec) return NULL;
    rec->key = strdup(key);
    rec->inst = inst;
    rec->owner = owner;
    rec->next = s->fn_insts;
    s->fn_insts = rec;
    s->fn_inst_count++;
    if (owner) {
        /* 方法实例挂到声明类的成员链尾部：codegen 的类方法循环按普通方法发射 */
        struct mc_node **mt = &owner->members;
        while (*mt) mt = &(*mt)->next;
        *mt = (struct mc_node *)inst;
    } else {
        /* 顶层实例挂到 AST 根尾部：codegen 的顶层函数循环发射 */
        struct mc_node *r = (struct mc_node *)s->root;
        if (!r) return inst;
        while (r->next) r = r->next;
        r->next = (struct mc_node *)inst;
    }
    /* 函数体按替换后的具体类型完整检查 */
    struct mc_class *saved_cls = s->cur_class;
    struct unit_ctx *saved_u = s->uctx;
    struct mc_node *saved_tp = s->type_params;
    s->cur_class = owner;
    s->type_params = NULL;
    s->uctx = unit_get(s, (const struct mc_node *)decl, 0);
    s->fn_inst_depth++;
    int saved_quiet_warn = g_in_fn_inst;
    g_in_fn_inst = 1;
    const char *saved_edge_name = s->inst_caller_name;
    s->inst_caller_name = decl->name;   /* 调用边按声明名（见 check_func） */
    check_func(s, inst);
    s->inst_caller_name = saved_edge_name;
    g_in_fn_inst = saved_quiet_warn;
    s->fn_inst_depth--;
    s->uctx = saved_u;
    s->cur_class = saved_cls;
    s->type_params = saved_tp;
    return inst;
}


/* ---------- 泛型类实例上下文（泛型方法实例的声明类） ----------
 * 泛型类的泛型方法在**已具体化**的接收者上调用时，方法体按
 * 「类参数 → 接收者实参」「方法参数 → 调用点实参」双重替换后单态化
 * 类参数的替换需要一个成员类型已经具体的类上下文：每个 (类, 实参) 建一份实例克隆
 * （与 codegen 的特化类共用 ast.c 的克隆/命名规则），方法的替换与检查都在它上面做
 * 克隆保留泛型方法模板的 body：方法实例从模板克隆而来，体内对 this 的成员访问
 * 因此看到的是替换后的类型；实例挂在克隆的成员链上（is_generic_inst），
 * codegen 特化该类时按发射名取走（mc_sema_attach_class_insts） */
struct class_view_ent {
    char *name;                 /* 特化类的发射名（symname） */
    struct mc_class *view;
    struct class_view_ent *next;
};
static struct class_view_ent *g_class_views = NULL;

/* 克隆成员补回声明成员的文件信息：实例的诊断与调用边要指向源码位置
 * （克隆本身不复制 base.src_file：codegen 的发射端点沿用宿主类） */
static void view_restore_src_files(struct mc_class *view, const struct mc_class *decl)
{
    const struct mc_node *a = decl->members;
    struct mc_node *b = view->members;
    for (; a && b; a = a->next, b = b->next)
        if (a->kind == b->kind) b->src_file = a->src_file;
}

static struct mc_class *class_view_of(struct mc_sema *s, struct mc_class *decl,
                                      const struct mc_node *gargs)
{
    char *name = mc_ast_class_inst_name(s->root, decl->symname ? decl->symname : decl->name, gargs);
    if (!name) return NULL;
    for (struct class_view_ent *e = g_class_views; e; e = e->next)
        if (e->name && strcmp(e->name, name) == 0) { free(name); return e->view; }
    struct mc_class *view = mc_clone_class_inst(s->root, decl, gargs);
    if (!view) { free(name); return NULL; }
    view_restore_src_files(view, decl);
    struct class_view_ent *e = (struct class_view_ent *)calloc(1, sizeof *e);
    if (!e) { free(name); return view; }
    e->name = name;
    e->view = view;
    e->next = g_class_views;
    g_class_views = e;
    return view;
}

/* 父类检查视图：`Child<T> extends Base<U>` 里子类的成员检查要看替换后的父成员类型
 * （`T`/s32/Box<T> 都按子类上下文），故按 parent_generics 取 Base 的实例克隆
 * 非泛型父类直接返回声明；视图自身的泛型父类递归按同样规则建（parent_generics 已在克隆时替换） */
static struct mc_class *class_parent_view(struct mc_sema *s, const struct mc_class *c)
{
    if (!c || !c->parent) return NULL;
    struct mc_class *p = class_parent(s, c);
    if (!p) return NULL;
    if (!c->parent_generics) return p;
    if (c->parent_view) return c->parent_view;
    struct mc_class *v = class_view_of(s, p, c->parent_generics->params);
    if (!v) return p;
    ((struct mc_class *)c)->parent_view = v;
    return v;
}

/* 接收者类型在父链上的**具体化视图**：want 是父链上某个泛型类（或其检查视图），
 * 按接收者实参替换后的实例视图（inherit 的泛型方法用 `Child<s32>` 调的 `Base<T>.pick`）
 * 父链各级视图的实参都以最外层声明类的类型参数表达，用一次替换即可具体化 */
static struct mc_class *receiver_ancestor_view(struct mc_sema *s, const struct mc_type *recv,
                                               const struct mc_class *want)
{
    if (!recv || recv->tkind != MT_PRIMARY || !recv->resolved) return NULL;
    struct mc_class *rd = (struct mc_class *)recv->resolved;
    const struct mc_node *rparams = NULL, *rargs = NULL;
    if (rd->inst_of) {
        rparams = rd->inst_of->generics ? rd->inst_of->generics->params : NULL;
        rargs = rd->inst_args;
    } else {
        rparams = rd->generics ? rd->generics->params : NULL;
        rargs = recv->generics ? recv->generics->params : NULL;
    }
    const struct mc_class *want_id = want;
    while (want_id && want_id->inst_of) want_id = want_id->inst_of;
    struct mc_class *cur = rd;
    for (int depth = 0; cur && depth < 64; depth++) {
        struct mc_class *pv = class_parent_view(s, cur);
        if (!pv) return NULL;
        const struct mc_class *pid = pv;
        while (pid && pid->inst_of) pid = pid->inst_of;
        if (pid == want_id) {
            const struct mc_class *wdecl = pv->inst_of ? pv->inst_of : pv;
            if (!wdecl->generics) return (struct mc_class *)wdecl;
            struct mc_node *sub = pv->inst_args ? mc_clone_list(pv->inst_args, rparams, rargs) : NULL;
            return class_view_of(s, (struct mc_class *)wdecl, sub);
        }
        cur = pv;
    }
    return NULL;
}

/* 实例上下文里与被选中的声明成员同名同签名的模板（类参数已替换） */
static struct mc_member *class_view_method(struct mc_class *view, const struct mc_member *decl)
{
    if (!view || !decl || !decl->name) return NULL;
    const char *sig = member_sig_text((const struct mc_node *)decl);
    for (const struct mc_node *m = view->members; m; m = m->next) {
        if (m->kind != MCN_METHOD) continue;
        const struct mc_member *mm = (const struct mc_member *)m;
        if (!mm->name || strcmp(mm->name, decl->name) != 0) continue;
        if (!sig_key_eq(member_sig_text(m), sig)) continue;
        return (struct mc_member *)m;
    }
    return NULL;
}

/* 接收者是否已具体化：类实参存在且不含当前上下文仍在生效的类型参数
 * （泛型基类不支持继承，声明类与接收者类不同只剩异常形态 → 同样按未具体化处理） */
static int receiver_is_instantiated(struct mc_sema *s, const struct mc_class *decl,
                                    const struct mc_class *recv_cls, const struct mc_node *gargs)
{
    if (recv_cls != decl) return 0;
    if (!gargs) return 0;
    for (const struct mc_node *a = gargs; a; a = a->next) {
        const struct mc_param *pa = (const struct mc_param *)a;
        if (!pa->type) return 0;
        if (type_has_active_type_param(s, pa->type)) return 0;
    }
    return 1;
}

/* 两个类型实参表是否同一组（实例上下文与特化类的配对判据） */
static int inst_args_same(const struct mc_node *a, const struct mc_node *b)
{
    for (; a && b; a = a->next, b = b->next) {
        const struct mc_param *pa = (const struct mc_param *)a;
        const struct mc_param *pb = (const struct mc_param *)b;
        if (!type_identical(pa->type, pb->type)) return 0;
    }
    return a == NULL && b == NULL;
}

/* codegen：特化类建好后取走实例上下文里的泛型方法实例（符号 = 特化类名 + 方法名 + 方法实参）
 * 配对按「声明类 + 类型实参」，非名字：名字 mangle 依赖同名泛型类的判定，
 * 裁剪后的 AST 与 sema 看到的一样也不必重新对齐
 * 浅拷贝成员节点：视图的成员链保持完整（同一实例只在它的特化类里发射一次） */
void mc_sema_attach_class_insts(struct mc_class *spec, const struct mc_class *decl)
{
    if (!spec || !decl) return;
    for (struct class_view_ent *e = g_class_views; e; e = e->next) {
        struct mc_class *v = e->view;
        if (!v || v->inst_of != decl) continue;
        if (!inst_args_same(v->inst_args, spec->inst_args)) continue;
        struct mc_node **tail = &spec->members;
        while (*tail) tail = &(*tail)->next;
        for (const struct mc_node *m = v->members; m; m = m->next) {
            if (m->kind != MCN_METHOD) continue;
            const struct mc_member *mm = (const struct mc_member *)m;
            if (!mm->is_generic_inst) continue;
            struct mc_member *d = (struct mc_member *)calloc(1, sizeof *d);
            if (!d) return;
            *d = *mm;
            d->base.kind = MCN_METHOD;
            d->base.next = NULL;
            *tail = (struct mc_node *)d;
            tail = &d->base.next;
        }
        return;
    }
}
/* 一个候选的匹配信息：形参/返回类型已按接收者（或接口链）的实参替换（实参校验用），
 * 但 sig_text/槽键始终用**声明**类型（设计 §2/§10.5） */
struct overload_cand {
    const struct mc_node *m;
    const struct mc_class *owner;
    int varargs;
    int np;
    struct mc_type *pt[SEMA_MAX_SIG_PARAMS];   /* 定参类型；变参位置放**元素类型** */
    unsigned char is_final[SEMA_MAX_SIG_PARAMS];   /* `final T&`：借用标记要用 */
    struct mc_type *ret;                       /* 替换后的返回类型（ITERATION = 元素数组） */
    int is_generic;                            /* 泛型函数/方法模板：实参按推断绑定，参与泛型阶段 */
    const struct mc_node *gparams;             /* is_generic 时的类型参数表 */
};

/* 解析结果：单候选路径 multi=0（实参还没求值）；多候选路径 multi=1，pre[] 是**已求值一次**的
 * 实参类型；params 是选中成员的**替换后**形参表（统一供 check_call_args 校验，设计 §10.5），
 * ret 是替换后的返回类型 */
struct call_choice {
    const struct mc_node *member;
    const struct mc_class *owner;
    int multi;
    const struct mc_type *pre[SEMA_MAX_CALL_ARGS];
    int npre;
    int args_evaluated;    /* 失败时：实参是否已求值过（避免调用方二次求值） */
    struct mc_node *params;
    struct mc_type *ret;
};

static int args_count(const struct mc_node *args)
{
    int n = 0;
    for (const struct mc_node *a = args; a; a = a->next) n++;
    return n;
}

/* 由「泛型参数表 + 实参表」构造替换环境（类接收者的 T→s32；接口接收者同理）
 * 无泛型时返回空环境（env_subst_type 见空环境直接返回原类型） */
static struct sig_env env_for_receiver(const struct mc_node *gparams, const struct mc_node *gargs)
{
    struct sig_env e = {0};
    for (; gparams && gargs && e.n < SEMA_MAX_ENV; gparams = gparams->next, gargs = gargs->next) {
        const struct mc_param *pp = (const struct mc_param *)gparams;
        const struct mc_param *ap = (const struct mc_param *)gargs;
        if (!pp->name || !ap->type) continue;
        e.name[e.n] = pp->name;
        e.val[e.n] = ap->type;
        e.n++;
    }
    return e;
}

/* 由选中候选构造**替换后**的形参表（供 check_call_args 校验；不共享原成员节点） */
static struct mc_node *cand_params_alloc(const struct overload_cand *cd)
{
    struct mc_node *head = NULL, **tail = &head;
    for (int i = 0; i < cd->np && i < SEMA_MAX_SIG_PARAMS; i++) {
        struct mc_param *p = (struct mc_param *)calloc(1, sizeof *p);
        if (!p) break;
        p->base.kind = MCN_PARAM;
        p->type = cd->pt[i];
        p->varargs = (cd->varargs && i == cd->np - 1) ? 1 : 0;
        p->is_final = cd->is_final[i] ? 1 : 0;
        *tail = (struct mc_node *)p;
        tail = &p->base.next;
    }
    return head;
}

static void cand_build_env(struct mc_sema *s, const struct mc_class *owner, const struct mc_node *m,
                           const struct sig_env *env, struct overload_cand *out)
{
    (void)s;
    memset(out, 0, sizeof *out);
    out->m = m;
    out->owner = owner;
    if (is_generic_fn((const struct mc_member *)m)) {
        out->is_generic = 1;
        out->gparams = ((const struct mc_member *)m)->generics->params;
    }
    const struct mc_node *params = cls_member_params(m);
    int np = 0, i = 0;
    for (const struct mc_node *p = params; p; p = p->next) np++;
    out->np = np;
    for (const struct mc_node *p = params; p; p = p->next, i++) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (i < SEMA_MAX_SIG_PARAMS) {
            out->pt[i] = env_subst_type(pa->type, env, 0);
            out->is_final[i] = pa->is_final ? 1 : 0;
        }
        if (pa->varargs) out->varargs = 1;
    }
    out->ret = env_subst_type(cls_member_type(m), env, 0);
}

/* 候选是否已在表里（**按槽键去重**：沿父链先收集到的是最派生者，覆写因此替换基类项） */
static int cand_is_dup(const struct overload_cand *cs, int n, const struct mc_node *m)
{
    const char *name = (m->kind == MCN_OVERRIDE) ? ((const struct mc_override *)m)->iface_method
                                                 : cls_member_name(m);
    const char *sig = member_sig_text(m);
    if (!name) return 0;
    for (int i = 0; i < n; i++) {
        const struct mc_node *q = cs[i].m;
        const char *qname = (q->kind == MCN_OVERRIDE) ? ((const struct mc_override *)q)->iface_method
                                                      : cls_member_name(q);
        if (!qname || strcmp(name, qname) != 0) continue;
        if (sig_key_eq(sig, member_sig_text(q))) return 1;
    }
    return 0;
}

/* 把一个类**自己**的成员追加为候选（不沿父链；父链由调用方迭代）
 * env = 该声明类的类型参数 → 实现侧类型的替换环境（类接收者 / 接口父链逐层构造）
 * 候选数超过 max 时记一次溢出（设计 §10.6：报诊断，不静默丢候选） */
static int cands_append_class(struct mc_sema *s, const struct mc_class *c, const char *name,
                              const struct sig_env *env, struct overload_cand *out,
                              int n, int max, int *nhidden, int *noverflow)
{
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE && m->kind != MCN_ITERATION) continue;
        const char *mn = cls_member_name(m);
        const char *im = cls_member_iface_method(m);
        int hit = (mn && strcmp(mn, name) == 0) || (im && im[0] && strcmp(im, name) == 0);
        /* iteration 的调用名固定为内部协议名（与 find_class_member_d 一致） */
        if (!hit && m->kind == MCN_ITERATION && strcmp(name, "__iteration") == 0) hit = 1;
        if (!hit) continue;
        /* 静态方法不参与实例调用候选：`obj.m()` / 虚表 / 继承链只看实例方法 */
        if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static) continue;
        if (!member_visible_from(s, c, m)) { (*nhidden)++; continue; }
        if (cand_is_dup(out, n, m)) continue;
        if (n >= max) { (*noverflow)++; continue; }
        cand_build_env(s, c, m, env, &out[n]);
        n++;
    }
    return n;
}

/* 接口静态类型的父接口链（接口的 extends 存在 implements 列表里）
 * 每下一层都要把父接口的类型参数替换成当前层的实参（设计 §10.5），
 * 候选的形参/返回类型因此是**替换后**的 */
static int cands_append_iface_parents(struct mc_sema *s, const struct mc_class *c, const char *name,
                                      const struct sig_env *env, struct overload_cand *out,
                                      int n, int max, int *nhidden, int *noverflow, int depth)
{
    if (!c || c->ckind != MCK_INTERFACE || depth > 16) return n;
    for (const struct mc_node *im = c->implements; im; im = im->next) {
        struct mc_class *pc = class_of_iface_ref(s, im);
        if (!pc) continue;
        struct sig_env pe = env_for_parent(env, pc, im);
        n = cands_append_class(s, pc, name, &pe, out, n, max, nhidden, noverflow);
        n = cands_append_iface_parents(s, pc, name, &pe, out, n, max, nhidden, noverflow, depth + 1);
    }
    return n;
}

/* 一个实参能否绑定到形参（兼容期规则）：type_compatible（含 null 规则），
 * 外加 place → T& 的隐式借用（与 check_call_args 的条件一致） */
static int arg_fits(struct mc_sema *s, const struct mc_type *pt, const struct mc_node *a,
                    const struct mc_type *at)
{
    if (!pt || !at) return 1;                     /* 已报错：不再级联 */
    if (type_compatible(s, pt, at)) return 1;
    if (pt->tkind == MT_REF && at->tkind != MT_REF &&
        (a->kind == MCN_IDENT || a->kind == MCN_THIS) &&
        type_compatible(s, ref_target((struct mc_type *)pt), at))
        return 1;
    return 0;
}

/* 精确期：逐个位置类型**身份同一**，且非变参、实参个数相等 */
static int cand_matches_exact(const struct overload_cand *cd, const struct mc_type **at, int na)
{
    if (cd->is_generic) return 0;   /* 泛型候选只在泛型阶段参与 */
    if (cd->varargs || cd->np != na) return 0;
    for (int i = 0; i < na; i++)
        if (!type_identical(cd->pt[i], at[i])) return 0;
    return 1;
}

/* 兼容期：逐个位置 type_compatible（含隐式借用 / null），非变参、实参个数相等 */
static int cand_matches_compat(struct mc_sema *s, const struct overload_cand *cd,
                               struct mc_node **an, const struct mc_type **at, int na)
{
    if (cd->is_generic) return 0;
    if (cd->varargs || cd->np != na) return 0;
    for (int i = 0; i < na; i++)
        if (!arg_fits(s, cd->pt[i], an[i], at[i])) return 0;
    return 1;
}

/* 变参期：定参逐个兼容；尾部逐个按元素类型兼容，唯一尾实参且类型为 T[] 时按
 * 「整体转发」放行（规则与 check_call_args 的 varargs 分支一致） */
static int cand_matches_varargs(struct mc_sema *s, const struct overload_cand *cd,
                                struct mc_node **an, const struct mc_type **at, int na)
{
    if (cd->is_generic) return 0;
    if (!cd->varargs || cd->np < 1 || na < cd->np - 1) return 0;
    for (int i = 0; i < cd->np - 1; i++)
        if (!arg_fits(s, cd->pt[i], an[i], at[i])) return 0;
    const struct mc_type *et = cd->pt[cd->np - 1];
    int tail = na - (cd->np - 1);
    if (tail == 1) {
        const struct mc_type *t = at[cd->np - 1];
        if (t && t->tkind == MT_ARRAY && t->elem && et && type_eq(t->elem, et)) return 1;
    }
    for (int k = 0; k < tail; k++) {
        int i = cd->np - 1 + k;
        if (!arg_fits(s, et, an[i], at[i])) return 0;
    }
    return 1;
}

/* 位置类型是否为泛型模板的类型参数（T）：泛型匹配阶段把它当通配符 */
static int cand_type_is_generic_param(const struct overload_cand *cd, const struct mc_type *t)
{
    return t && t->tkind == MT_PRIMARY && cd->gparams &&
           generic_param_named(cd->gparams, t->name) != NULL;
}

/* 泛型候选匹配：推断类型实参 → 约束静默校验 → 替换后的形参逐个 arg_fits
 * outb 非 NULL 时带回推断结果（实例化用）；返回 1 = 该候选可接受 */
static int cand_matches_generic(struct mc_sema *s, const struct overload_cand *cd,
                                struct mc_node **an, const struct mc_type **at, int na,
                                const struct mc_type *const *xt, int xn,
                                struct sig_env *outb)
{
    if (!cd->is_generic) return 0;
    if (cd->varargs) {
        if (cd->np < 1 || na < cd->np - 1) return 0;
    } else if (cd->np != na) {
        return 0;
    }
    struct mc_node *params = cand_params_alloc(cd);
    struct sig_env b;
    if (xt && xn > 0) {
        /* turbofish：显式实参按位置绑定到候选自己的类型参数名，不做推断 */
        if (generic_params_count(cd->gparams) != xn) return 0;
        memset(&b, 0, sizeof b);
        int i = 0;
        for (const struct mc_node *p = cd->gparams; p && i < xn && b.n < SEMA_MAX_ENV;
             p = p->next, i++) {
            const struct mc_param *pp = (const struct mc_param *)p;
            if (!pp->name || !xt[i]) continue;
            b.name[b.n] = pp->name;
            b.val[b.n] = xt[i];
            b.n++;
        }
    } else if (!infer_generic_args(s, (const struct mc_member *)cd->m, params, NULL, at, na,
                                   &b, (mc_src_loc){0, 0}, 0)) {
        return 0;
    }
    /* 显式类型实参下不在候选选择阶段静默丢弃：约束违反由实例化处给出单条可定位诊断
     * （候选的可行性只由「替换后的形参 × 实参」决定） */
    if (!(xt && xn > 0)) {
        for (const struct mc_node *p = cd->gparams; p; p = p->next) {
            const struct mc_param *pp = (const struct mc_param *)p;
            const struct mc_type *atp = env_lookup(&b, pp->name);
            for (const struct mc_node *bb = pp->bounds; bb; bb = bb->next)
                if (!type_arg_satisfies(s, atp, (const struct mc_type *)bb)) return 0;
        }
    }
    int np = cd->np;
    for (int i = 0; i < np; i++) {
        const struct mc_type *pt = env_subst_type(cd->pt[i], &b, 0);
        if (cd->varargs && i == np - 1) {
            int tail = na - (np - 1);
            if (tail == 1 && at[np - 1] && at[np - 1]->tkind == MT_ARRAY &&
                pt && type_eq(at[np - 1]->elem, pt))
                continue;
            for (int k = 0; k < tail; k++) {
                int ai = np - 1 + k;
                if (!arg_fits(s, pt, an[ai], at[ai])) return 0;
            }
        } else if (!arg_fits(s, pt, an[i], at[i])) {
            return 0;
        }
    }
    if (outb) *outb = b;
    return 1;
}

/* 泛型候选的「更具体」：具体类型位置多于对方（T 是通配符，不比具体类型更具体） */
static int cand_more_specific_generic(struct mc_sema *s, const struct overload_cand *a,
                                      const struct overload_cand *b, int npos)
{
    if (a->varargs != b->varargs || a->np != b->np) return 0;
    int strict = 0;
    for (int i = 0; i < npos; i++) {
        int wa = cand_type_is_generic_param(a, a->pt[i]);
        int wb = cand_type_is_generic_param(b, b->pt[i]);
        if (wa && !wb) return 0;
        if (!wa && wb) { strict = 1; continue; }
        if (wa && wb) continue;
        /* 具体位置沿用非泛型的「更具体」判定（u8/s32 这类整数族仍可能互相兼容） */
        if (!type_compatible(s, b->pt[i], a->pt[i])) return 0;
        if (!type_compatible(s, a->pt[i], b->pt[i]) || !type_identical(a->pt[i], b->pt[i]))
            strict = 1;
    }
    return strict;
}

/* A 比 B 更具体（设计 §3.4）：每个位置 type_compatible(B_i, A_i)，且至少一位严格
 * （!type_compatible(A_i, B_i) 或类型身份不同）；两个候选的「位置数」相同 */
static int cand_more_specific(struct mc_sema *s, const struct overload_cand *a,
                              const struct overload_cand *b, int npos)
{
    int strict = 0;
    for (int i = 0; i < npos; i++) {
        const struct mc_type *ai = a->pt[i], *bi = b->pt[i];
        if (!ai || !bi) return 0;
        if (!type_compatible(s, bi, ai)) return 0;
        if (!type_compatible(s, ai, bi) || !type_identical(ai, bi)) strict = 1;
    }
    return strict;
}

/* 在候选集上做「更具体」消去，返回剩下的个数（下标写回 sel[]） */
static int cand_eliminate(struct mc_sema *s, const struct overload_cand *cs, int *sel, int nsel)
{
    int keep = 0;
    for (int i = 0; i < nsel; i++) {
        int dominated = 0;
        for (int j = 0; j < nsel && !dominated; j++) {
            if (i == j) continue;
            int np = cs[sel[i]].np;
            if (cs[sel[j]].np != np) continue;
            /* 互相都「更具体」（整数族之间类型身份不同但互转都合法）→ 谁都不消去，
             * 留到歧义诊断（设计 §3.4 的 f(u8) / f(char) 示例） */
            int ab = (cs[sel[j]].is_generic || cs[sel[i]].is_generic)
                   ? cand_more_specific_generic(s, &cs[sel[j]], &cs[sel[i]], np)
                   : cand_more_specific(s, &cs[sel[j]], &cs[sel[i]], np);
            int ba = (cs[sel[j]].is_generic || cs[sel[i]].is_generic)
                   ? cand_more_specific_generic(s, &cs[sel[i]], &cs[sel[j]], np)
                   : cand_more_specific(s, &cs[sel[i]], &cs[sel[j]], np);
            if (ab && !ba)
                dominated = 1;
        }
        if (!dominated) sel[keep++] = sel[i];
    }
    return keep;
}

/* 实参静态类型列表渲染："s32, char[]"（诊断用） */
static void args_display_into(const struct mc_type **at, int na, char *buf, size_t n)
{
    size_t used = 0;
    buf[0] = '\0';
    for (int i = 0; i < na; i++) {
        char t[160], piece[200];
        type_str_into(at[i], t, sizeof t);
        snprintf(piece, sizeof piece, "%s%s", i ? ", " : "", t);
        used = sig_append(buf, n, used, piece);
    }
}

/* 单个候选的签名渲染（**替换后**类型；变参最后一位加 `...`） */
static void cand_sig_into(const struct overload_cand *cd, const char *name, char *buf, size_t n)
{
    char inner[2048];
    size_t used = 0;
    inner[0] = '\0';
    for (int i = 0; i < cd->np && i < SEMA_MAX_SIG_PARAMS; i++) {
        char t[160], piece[200];
        type_str_into(cd->pt[i], t, sizeof t);
        snprintf(piece, sizeof piece, "%s%s%s", i ? ", " : "", t,
                 (cd->varargs && i == cd->np - 1) ? "..." : "");
        used = sig_append(inner, sizeof inner, used, piece);
    }
    snprintf(buf, n, "%s(%s)", name ? name : "?", inner);
}

/* 候选签名列表渲染："f(), f(s32)"（最多 4 个，多则 ", ..."） */
static void cands_display_into(const struct overload_cand *cs, int *sel, int nsel,
                               const char *name, char *buf, size_t n)
{
    size_t used = 0;
    buf[0] = '\0';
    int shown = 0;
    for (int i = 0; i < nsel; i++) {
        if (shown >= 4) { used = sig_append(buf, n, used, ", ..."); break; }
        char d[1024], piece[1100];
        cand_sig_into(&cs[sel[i]], name, d, sizeof d);
        snprintf(piece, sizeof piece, "%s%s", shown ? ", " : "", d);
        used = sig_append(buf, n, used, piece);
        shown++;
    }
}

/* 三期选择（精确 → 兼容 → 变参 + 更具体消去，设计 §3.4）
 * 返回 1 = 唯一选中（*pick）；0 = 无匹配；2 = 歧义（sel[]/nsel 给出剩余候选） */
static int select_overload(struct mc_sema *s, const struct overload_cand *cands, int n,
                           struct mc_node **an, const struct mc_type **at, int na,
                           const struct mc_type *const *xt, int xn,
                           int *pick, int *sel, int *nsel)
{
    *nsel = 0;
    if (xt && xn > 0) {
        /* turbofish：只有泛型候选可接受显式实参，非泛型候选不参与（不与阶段的
         * 「非模板优先」冲突：显式类型实参已经把目标限定为模板） */
        for (int k = 0; k < n; k++)
            if (cand_matches_generic(s, &cands[k], an, at, na, xt, xn, NULL)) sel[(*nsel)++] = k;
        if (*nsel > 1) *nsel = cand_eliminate(s, cands, sel, *nsel);
    } else {
        for (int k = 0; k < n; k++)
            if (cand_matches_exact(&cands[k], at, na)) sel[(*nsel)++] = k;
        if (*nsel > 1) *nsel = cand_eliminate(s, cands, sel, *nsel);
        if (*nsel == 0) {
            for (int k = 0; k < n; k++)
                if (cand_matches_compat(s, &cands[k], an, at, na)) sel[(*nsel)++] = k;
            if (*nsel > 1) *nsel = cand_eliminate(s, cands, sel, *nsel);
        }
        if (*nsel == 0) {
            for (int k = 0; k < n; k++)
                if (cand_matches_varargs(s, &cands[k], an, at, na)) sel[(*nsel)++] = k;
            if (*nsel > 1) *nsel = cand_eliminate(s, cands, sel, *nsel);
        }
        /* 泛型阶段：非泛型候选无匹配时才轮到模板（与 C++ 的非模板优先一致） */
        if (*nsel == 0) {
            for (int k = 0; k < n; k++)
                if (cand_matches_generic(s, &cands[k], an, at, na, NULL, 0, NULL)) sel[(*nsel)++] = k;
            if (*nsel > 1) *nsel = cand_eliminate(s, cands, sel, *nsel);
        }
    }
    if (*nsel == 1) { *pick = sel[0]; return 1; }
    if (*nsel == 0) return 0;
    return 2;
}

/* 方法调用的重载解析（设计 §3.4）；返回 1 = 选中（out 里带 member/owner），
 * 0 = 已报错；单候选时不做任何实参求值（调用方走 check_call_args 原样） */
static int resolve_method_call(struct mc_sema *s, struct mc_class *recv, const char *name,
                               struct mc_node *args, mc_src_loc loc,
                               const struct mc_node *gparams, const struct mc_node *gargs,
                               const struct mc_type *const *xt, int xn,
                               struct call_choice *out)
{
    struct overload_cand cands[SEMA_MAX_CANDS];
    int n = 0, nhidden = 0, noverflow = 0;
    memset(out, 0, sizeof *out);
    /* 实参校验用的替换环境：接收者的泛型实参（接口父链在收集时逐层复合，设计 §10.5） */
    struct sig_env env = env_for_receiver(gparams, gargs);
    for (struct mc_class *k = recv; k; k = class_parent_view(s, k))
        n = cands_append_class(s, k, name, &env, cands, n, SEMA_MAX_CANDS, &nhidden, &noverflow);
    if (recv->ckind == MCK_INTERFACE)
        n = cands_append_iface_parents(s, recv, name, &env, cands, n, SEMA_MAX_CANDS,
                                       &nhidden, &noverflow, 0);
    if (noverflow > 0) {   /* 设计 §10.6：溢出不静默丢候选 */
        sema_err(s, loc, "too many overloads of '%s' (limit %d)", name, SEMA_MAX_CANDS);
        return 0;
    }
    if (n == 0) {
        /* `obj.m()` 不匹配静态方法：提示按声明类调用（v1 不继承） */
        const struct mc_class *sowner = recv;
        const struct mc_member *sm = find_static_method_raw(recv, name);
        if (!sm) sm = find_static_ancestor(s, recv, name, &sowner);
        if (sm) {
            sema_err(s, loc, "method '%s' of class '%s' is static; call it on the class: '%s.%s(...)'",
                     name, recv->name, sowner->name ? sowner->name : "?", name);
            return 0;
        }
        /* 沿用既有的「没有该方法 / 存在但不可访问」诊断（字段同名也走这里，与旧路径一致） */
        int hidden = 0;
        (void)find_class_member(s, recv, name, &hidden);
        if (hidden || nhidden > 0) {
            sema_err(s, loc, "method '%s' of class '%s' is not accessible from this file%s",
                     name, recv->name, member_vis_hint(s, recv, name));
        } else {
            sema_err(s, loc, "class '%s' has no method '%s'%s%s", recv->name, name,
                     parent_ambiguity_hint(recv), member_typo_hint(s, recv, name));
        }
        return 0;
    }
    /* turbofish：显式类型实参只对泛型方法成立；个数在进入候选选择前核对，
     * 避免「按实参推断失败」把个数的真实原因盖成「没有匹配的重载」 */
    if (xt && xn > 0) {
        int any_generic = 0, any_count = 0, want = 0;
        for (int k = 0; k < n; k++) {
            if (!cands[k].is_generic) continue;
            any_generic = 1;
            int kk = generic_params_count(cands[k].gparams);
            if (!want) want = kk;
            if (kk == xn) any_count = 1;
        }
        if (!any_generic) {
            sema_err(s, loc, "method '%s' of class '%s' is not generic (remove the type arguments)",
                     name, recv->name);
            return 0;
        }
        if (!any_count) {
            sema_err(s, loc, "generic method '%s' of class '%s' expects %d type argument(s), got %d",
                     name, recv->name, want, xn);
            return 0;
        }
    }
    /* 单候选快路径只在「该类族里这个调用名只声明了一次且可见」时生效：
     * 另有**不可见**的同名重载 ⇒ 仍然是重载调用，按可见候选解析（设计 §3.4） */
    if (n == 1 && nhidden == 0) {
        out->member = cands[0].m;
        out->owner = cands[0].owner;
        out->params = cand_params_alloc(&cands[0]);
        out->ret = cands[0].ret;
        return 1;
    }
    /* 多候选：实参**逐个求值一次**（上限与 check_call_args 相同，32）
     * 借用标记/所有权移动在解析之后由 check_call_args_impl 按选中形参做一次：与单候选
     * 路径相比只是「先求值、后标记借用」的时序差异，标记次数与顺序不变 */
    int na = args_count(args);
    if (na > SEMA_MAX_CALL_ARGS) {
        sema_err(s, loc, "too many arguments (%d > %d)", na, SEMA_MAX_CALL_ARGS);
        return 0;
    }
    struct mc_node *an[SEMA_MAX_CALL_ARGS];
    const struct mc_type *at[SEMA_MAX_CALL_ARGS];
    int i = 0;
    for (struct mc_node *a = args; a && i < na; a = a->next, i++) {
        an[i] = a;
        at[i] = out->pre[i] = check_expr(s, a);
    }
    out->npre = na;
    out->args_evaluated = 1;
    int pick = -1, sel[SEMA_MAX_CANDS], nsel = 0;
    int r = select_overload(s, cands, n, an, at, na, xt, xn, &pick, sel, &nsel);
    if (r == 0) {
        char ad[512], cd[1024];
        args_display_into(at, na, ad, sizeof ad);
        int all[SEMA_MAX_CANDS];
        for (int k = 0; k < n; k++) all[k] = k;
        cands_display_into(cands, all, n, name, cd, sizeof cd);
        sema_err(s, loc, "no overload of '%s' matches arguments (%s); candidates: %s",
                 name, ad, cd);
        return 0;
    }
    if (r == 2) {
        char ad[512], cd[1024];
        args_display_into(at, na, ad, sizeof ad);
        cands_display_into(cands, sel, nsel, name, cd, sizeof cd);
        sema_err(s, loc, "ambiguous overload of '%s' for arguments (%s); candidates: %s; "
                         "add an explicit cast", name, ad, cd);
        return 0;
    }
    out->member = cands[pick].m;
    out->owner = cands[pick].owner;
    out->multi = 1;
    out->params = cand_params_alloc(&cands[pick]);
    out->ret = cands[pick].ret;
    return 1;
}


/* 构造器解析（设计 §3.4）：仅目标类自己的 MCN_CONSTRUCTOR；类没有声明构造器时视为
 * 存在隐式无参构造器；返回 1 = 选中（member 可为 NULL，表示隐式无参），0 = 已报错
 * 单候选 / 隐式路径不预求值实参（调用方走 check_call_args 原样）；多候选路径求值一次 */
static int resolve_ctor_call(struct mc_sema *s, struct mc_class *cc, struct mc_node *args,
                             mc_src_loc loc, const struct mc_node *gparams, const struct mc_node *gargs,
                             int is_super, struct call_choice *out)
{
    struct overload_cand cands[SEMA_MAX_CANDS];
    int n = 0, nhidden = 0, ndecl = 0, noverflow = 0;
    struct sig_env env = env_for_receiver(gparams, gargs);
    memset(out, 0, sizeof *out);
    out->owner = cc;
    for (const struct mc_node *m = cc->members; m; m = m->next) {
        if (m->kind != MCN_CONSTRUCTOR) continue;
        ndecl++;
        if (!member_visible_from(s, cc, m)) { nhidden++; continue; }
        /* 同签名的重复构造器已由 check_member_uniqueness 报错：这里只保留一个候选，
         * 不再在调用点附送「歧义」噪音 */
        int dup = 0;
        for (int k = 0; k < n && !dup; k++)
            if (sig_key_eq(member_sig_text(cands[k].m), member_sig_text(m))) dup = 1;
        if (dup) continue;
        if (n >= SEMA_MAX_CANDS) { noverflow++; continue; }
        cand_build_env(s, cc, m, &env, &cands[n]);
        n++;
    }
    if (noverflow > 0) {
        sema_err(s, loc, "too many constructors of class '%s' (limit %d)", cc->name, SEMA_MAX_CANDS);
        return 0;
    }
    int na = args_count(args);
    if (ndecl == 0) {
        /* 隐式无参构造器：没有实参就成功；有实参 → 无匹配（文案要列实参类型，故求值一次） */
        if (na == 0) return 1;
        if (na > SEMA_MAX_CALL_ARGS) {
            sema_err(s, loc, "too many arguments (%d > %d)", na, SEMA_MAX_CALL_ARGS);
            return 0;
        }
        const struct mc_type *at[SEMA_MAX_CALL_ARGS];
        int i = 0;
        for (struct mc_node *a = args; a && i < na; a = a->next, i++)
            at[i] = out->pre[i] = check_expr(s, a);
        out->npre = na;
        out->args_evaluated = 1;
        char ad[512];
        args_display_into(at, na, ad, sizeof ad);
        sema_err(s, loc, "no constructor of class '%s' matches arguments (%s)", cc->name, ad);
        return 0;
    }
    if (n == 0) {
        sema_err(s, loc, "constructor of %s '%s' is not accessible from this file%s",
                 is_super ? "base class" : "class", cc->name, member_vis_hint(s, cc, cc->name));
        return 0;
    }
    if (n == 1 && nhidden == 0) {
        out->member = cands[0].m;
        ((struct mc_member *)out->member)->used = 1;   /* --gc：构造器被调用 */
        out->params = cand_params_alloc(&cands[0]);
        return 1;
    }
    /* 多候选（或可见候选 1 个但另有不可见重载）→ 实参求值一次再选 */
    if (na > SEMA_MAX_CALL_ARGS) {
        sema_err(s, loc, "too many arguments (%d > %d)", na, SEMA_MAX_CALL_ARGS);
        return 0;
    }
    struct mc_node *an[SEMA_MAX_CALL_ARGS];
    const struct mc_type *at[SEMA_MAX_CALL_ARGS];
    int i = 0;
    for (struct mc_node *a = args; a && i < na; a = a->next, i++) {
        an[i] = a;
        at[i] = out->pre[i] = check_expr(s, a);
    }
    out->npre = na;
    out->args_evaluated = 1;
    int pick = -1, sel[SEMA_MAX_CANDS], nsel = 0;
    int r = select_overload(s, cands, n, an, at, na, NULL, 0, &pick, sel, &nsel);
    char ad[512];
    args_display_into(at, na, ad, sizeof ad);
    if (r == 0) {
        sema_err(s, loc, "no constructor of class '%s' matches arguments (%s)", cc->name, ad);
        return 0;
    }
    if (r == 2) {
        char cd[1024];
        cands_display_into(cands, sel, nsel, cc->name, cd, sizeof cd);
        sema_err(s, loc, "ambiguous constructor of class '%s' for arguments (%s); candidates: %s; "
                         "add an explicit cast", cc->name, ad, cd);
        return 0;
    }
    out->member = cands[pick].m;
    ((struct mc_member *)out->member)->used = 1;   /* --gc：构造器被调用 */
    out->multi = 1;
    out->params = cand_params_alloc(&cands[pick]);
    return 1;
}

/* 静态方法候选（只取声明类自己的 static 方法；v1 不继承、不参与虚表/override）
 * 返回新候选数；不可见同名重载计入 nhidden（单候选快路径与隐藏诊断用） */
static int cands_append_static(struct mc_sema *s, const struct mc_class *c, const char *name,
                               struct overload_cand *out, int n, int max,
                               int *nhidden, int *noverflow)
{
    struct sig_env env = {0};
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_METHOD) continue;
        const struct mc_member *mm = (const struct mc_member *)m;
        if (!mm->is_static || !mm->name || strcmp(mm->name, name) != 0) continue;
        if (!member_visible_from(s, c, m)) { (*nhidden)++; continue; }
        if (cand_is_dup(out, n, m)) continue;
        if (n >= max) { (*noverflow)++; continue; }
        cand_build_env(s, c, m, &env, &out[n]);
        n++;
    }
    return n;
}

/* 静态方法调用解析：ClassName.m(args) / ns::ClassName.m(args) / ClassName::m(args)
 * 只匹配声明类的静态方法（v1 不继承）；同名实例成员 / 父类静态 / 不可见 / 泛型各有定点诊断
 * 返回 1 = 选中；0 = 已报错
 * 单候选不预求值实参（调用方走 check_call_args 原样） */
static int resolve_static_call(struct mc_sema *s, struct mc_class *cls, const char *name,
                               struct mc_node *args, mc_src_loc loc, int had_type_args,
                               struct call_choice *out)
{
    struct overload_cand cands[SEMA_MAX_CANDS];
    int n = 0, nhidden = 0, noverflow = 0;
    memset(out, 0, sizeof *out);
    n = cands_append_static(s, cls, name, cands, n, SEMA_MAX_CANDS, &nhidden, &noverflow);
    if (noverflow > 0) {
        sema_err(s, loc, "too many static overloads of '%s' (limit %d)", name, SEMA_MAX_CANDS);
        return 0;
    }
    if (n == 0) {
        const struct mc_member *raw = find_static_method_raw(cls, name);
        if (raw || nhidden > 0) {
            sema_err(s, loc, "static method '%s' of class '%s' is not accessible from this file%s",
                     name, cls->name, member_vis_hint(s, cls, name));
            return 0;
        }
        if (class_has_instance_member(s, cls, name)) {
            sema_err(s, loc, "class '%s' has no static method '%s'; '%s' is an instance method — "
                             "call it on an instance (e.g. 'obj.%s(...)')",
                     cls->name, name, name, name);
            return 0;
        }
        const struct mc_class *aowner = NULL;
        if (find_static_ancestor(s, cls, name, &aowner)) {
            sema_err(s, loc, "class '%s' has no static method '%s'; static method '%s' is declared in "
                             "base class '%s' and is not inherited — call '%s.%s(...)'",
                     cls->name, name, name, aowner->name ? aowner->name : "?",
                     aowner->name ? aowner->name : "?", name);
            return 0;
        }
        sema_err(s, loc, "class '%s' has no static method '%s'%s%s", cls->name, name,
                 parent_ambiguity_hint(cls), member_typo_hint(s, cls, name));
        return 0;
    }
    if (had_type_args) {
        sema_err(s, loc, "static method '%s' of class '%s' is not generic (remove the type arguments)",
                 name, cls->name);
        return 0;
    }
    if (n == 1 && nhidden == 0) {
        out->member = cands[0].m;
        out->owner = cands[0].owner;
        out->params = cand_params_alloc(&cands[0]);
        out->ret = cands[0].ret;
        return 1;
    }
    int na = args_count(args);
    if (na > SEMA_MAX_CALL_ARGS) {
        sema_err(s, loc, "too many arguments (%d > %d)", na, SEMA_MAX_CALL_ARGS);
        return 0;
    }
    struct mc_node *an[SEMA_MAX_CALL_ARGS];
    const struct mc_type *at[SEMA_MAX_CALL_ARGS];
    int i = 0;
    for (struct mc_node *a = args; a && i < na; a = a->next, i++) {
        an[i] = a;
        at[i] = out->pre[i] = check_expr(s, a);
    }
    out->npre = na;
    out->args_evaluated = 1;
    int pick = -1, sel[SEMA_MAX_CANDS], nsel = 0;
    int r = select_overload(s, cands, n, an, at, na, NULL, 0, &pick, sel, &nsel);
    if (r == 0) {
        char ad[512], cd[1024];
        args_display_into(at, na, ad, sizeof ad);
        int all[SEMA_MAX_CANDS];
        for (int k = 0; k < n; k++) all[k] = k;
        cands_display_into(cands, all, n, name, cd, sizeof cd);
        sema_err(s, loc, "no overload of static method '%s' matches arguments (%s); candidates: %s",
                 name, ad, cd);
        return 0;
    }
    if (r == 2) {
        char ad[512], cd[1024];
        args_display_into(at, na, ad, sizeof ad);
        cands_display_into(cands, sel, nsel, name, cd, sizeof cd);
        sema_err(s, loc, "ambiguous overload of static method '%s' for arguments (%s); candidates: %s; "
                         "add an explicit cast", name, ad, cd);
        return 0;
    }
    out->member = cands[pick].m;
    out->owner = cands[pick].owner;
    out->multi = 1;
    out->params = cand_params_alloc(&cands[pick]);
    out->ret = cands[pick].ret;
    return 1;
}

/* 类名上的静态方法调用：盖章 resolved_member / resolved_owner / resolved_decl，
 * 校验实参（单候选原样 / 多候选一次求值），标记 used 与调用边 */
static struct mc_type *check_static_call(struct mc_sema *s, struct mc_class *cls, struct mc_sym *cls_sym,
                                         struct mc_call *c, const char *name, mc_src_loc name_loc,
                                         mc_src_loc obj_loc)
{
    struct call_choice ch;
    int ok = resolve_static_call(s, cls, name, c->args, c->fn->loc, c->type_args != NULL, &ch);
    if (!ok) {
        if (!ch.args_evaluated)
            for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
        return NULL;
    }
    /* 只有解析成功才记类引用 / used（失败路径保持旧诊断输出，引用集合不额外出现类名） */
    if (cls_sym) cls_sym->used = 1;
    sema_add_ref_name(s, cls->name, obj_loc, cls->base.loc, cls->base.src_file, "class");
    struct mc_node *mb = (struct mc_node *)ch.member;
    struct mc_type *ret = ch.ret ? ch.ret : cls_member_type(mb);
    c->resolved_member = mb;
    c->resolved_owner = cls;
    c->resolved_decl = mb;
    if (ch.multi) check_call_args_impl(s, ch.params, c->args, c->fn->loc, NULL, NULL, ch.pre, ch.npre);
    else check_call_args(s, ch.params, c->args, c->fn->loc, NULL, NULL);
    if (mb->kind == MCN_METHOD) ((struct mc_member *)mb)->used = 1;
    sema_add_ref_name(s, name, name_loc, mb->loc, cls->base.src_file, "method");
    sema_add_call(s, name, mb->loc, cls->base.src_file, "method", name_loc);
    return ret;
}

/* 顶层函数调用的最终解析与实参校验：
 *  - 单候选：完全走既有 check_call_args（零漂移）
 *  - 多候选：实参逐个求值一次 → select_overload（精确 → 兼容 → 变参 + 更具体消去）
 *    → 按选中形参 check_call_args_impl（借用/移动只做一次）
 *  - 选中后盖 resolved_decl（codegen 用它取 symname），并记调用边/引用
 * 类候选（C(args)）由调用方走构造器路径，不进这里 */
static struct mc_type *resolve_func_cands(struct mc_sema *s, struct func_cands *fc,
                                          struct mc_node *args, mc_src_loc call_loc,
                                          const char *display_name,
                                          const char *refname, mc_src_loc refloc,
                                          struct mc_call *c)
{
    if (fc->ambiguous) {
        sema_err(s, call_loc, "ambiguous function name '%s' (imported from more than one namespace)",
                 display_name);
        return NULL;
    }
    if (fc->overflow) {
        sema_err(s, call_loc, "too many overloads of '%s' (limit %d)", display_name, SEMA_MAX_FUNC_CANDS);
        return NULL;
    }
    if (fc->n == 0) return NULL;
    /* turbofish：显式类型实参只解析一次（resolve_type 会盖章类身份并可能报未知类型），
     * 后续候选选择与实例化都复用这份结果 */
    const struct mc_type *xt[SEMA_MAX_CALL_ARGS];
    int xn = 0;
    if (c && c->type_args) {
        xn = resolve_explicit_type_args(s, c->type_args, call_loc, xt);
        if (xn < 0) return NULL;
    }
    struct mc_sym *first = fc->syms[0];
    if (fc->n == 1 && first->kind == SYM_FUNC && xn == 0) {
        first->used = 1;
        sema_add_ref_name(s, refname, refloc, first->node->loc, first->node->src_file, "function");
        struct mc_member *f1 = (struct mc_member *)first->node;
        if (is_generic_fn(f1)) {
            const struct mc_type *at[SEMA_MAX_CALL_ARGS];
            int na = eval_call_types(s, args, NULL, 0, at, call_loc);
            struct mc_member *inst = na >= 0
                ? instantiate_selected_generic(s, f1, NULL, f1->params, args, call_loc, at, na,
                                               NULL, 0, 1)
                : NULL;
            /* 调用边指向实例节点：--gc 按 (file, loc) 精确保留实例（声明骨架会被裁掉） */
            if (inst)
                sema_add_call(s, inst->symname ? inst->symname : first->name,
                              inst->base.loc, inst->base.src_file, "function", refloc);
            else
                sema_add_call(s, first->name, first->node->loc, first->node->src_file, "function", refloc);
            c->resolved_decl = inst ? (struct mc_node *)inst : first->node;
            if (inst) check_call_args_impl(s, inst->params, args, call_loc, NULL, NULL, at, na);
            return inst ? inst->type : NULL;
        }
        c->resolved_decl = first->node;
        sema_add_call(s, first->name, first->node->loc, first->node->src_file, "function", refloc);
        check_call_args(s, first->params, args, call_loc, NULL, NULL);
        return first->type;
    }
    for (int i = 0; i < fc->n; i++)
        if (fc->syms[i]->kind != SYM_FUNC) {
            sema_err(s, call_loc, "'%s' is not a function", display_name);
            return NULL;
        }
    /* 候选按**声明顺序**排（符号表是倒序插入的；诊断里的候选列表按源码顺序更好读） */
    for (int a = 1; a < fc->n; a++) {
        struct mc_sym *key = fc->syms[a];
        int b = a - 1;
        while (b >= 0 && func_decl_before(key, fc->syms[b])) {
            fc->syms[b + 1] = fc->syms[b];
            b--;
        }
        fc->syms[b + 1] = key;
    }
    /* 编译器诊断先于重载匹配：非泛型目标 / 显式实参个数不符各有单条可定位错误 */
    if (xn > 0) {
        int any_generic = 0, any_count = 0, want = 0;
        for (int k = 0; k < fc->n; k++) {
            const struct mc_member *gm = (const struct mc_member *)fc->syms[k]->node;
            if (!is_generic_fn(gm)) continue;
            any_generic = 1;
            int kk = generic_params_count(gm->generics->params);
            if (!want) want = kk;
            if (kk == xn) any_count = 1;
        }
        if (!any_generic) {
            sema_err(s, call_loc, "function '%s' is not generic (remove the type arguments)",
                     display_name);
            return NULL;
        }
        if (!any_count) {
            sema_err(s, call_loc, "generic function '%s' expects %d type argument(s), got %d",
                     display_name, want, xn);
            return NULL;
        }
    }
    struct overload_cand cands[SEMA_MAX_CANDS];
    int nc = 0;
    struct sig_env env = {0};
    for (int i = 0; i < fc->n && nc < SEMA_MAX_CANDS; i++) {
        cand_build_env(s, NULL, fc->syms[i]->node, &env, &cands[nc]);
        nc++;
    }
    int na = args_count(args);
    if (na > SEMA_MAX_CALL_ARGS) {
        sema_err(s, call_loc, "too many arguments (%d > %d)", na, SEMA_MAX_CALL_ARGS);
        return NULL;
    }
    struct mc_node *an[SEMA_MAX_CALL_ARGS];
    const struct mc_type *at[SEMA_MAX_CALL_ARGS];
    int i = 0;
    for (struct mc_node *a = args; a && i < na; a = a->next, i++) {
        an[i] = a;
        at[i] = check_expr(s, a);
    }
    int pick = -1, sel[SEMA_MAX_CANDS], nsel = 0;
    int r = select_overload(s, cands, nc, an, at, na, xt, xn, &pick, sel, &nsel);
    if (r == 0) {
        char ad[512];
        args_display_into(at, na, ad, sizeof ad);
        sema_err(s, call_loc, "no overload of '%s' matches the argument types (%s)", display_name, ad);
        return NULL;
    }
    if (r == 2) {
        char cd[1024];
        cands_display_into(cands, sel, nsel, display_name, cd, sizeof cd);
        sema_err(s, call_loc, "ambiguous call to overloaded function '%s' (candidates: %s)",
                 display_name, cd);
        return NULL;
    }
    struct mc_sym *sym = fc->syms[pick];
    sym->used = 1;
    c->resolved_decl = sym->node;
    sema_add_ref_name(s, refname, refloc, sym->node->loc, sym->node->src_file, "function");
    if (cands[pick].is_generic) {
        struct mc_member *decl = (struct mc_member *)sym->node;
        struct mc_member *inst = instantiate_selected_generic(s, decl, NULL, decl->params,
                                                              args, call_loc, at, na,
                                                              xt, xn, 1);
        /* 调用边指向实例节点（--gc 精确保留；声明骨架不发射） */
        if (inst)
            sema_add_call(s, inst->symname ? inst->symname : sym->name,
                          inst->base.loc, inst->base.src_file, "function", refloc);
        else
            sema_add_call(s, sym->name, sym->node->loc, sym->node->src_file, "function", refloc);
        if (inst) {
            c->resolved_decl = (struct mc_node *)inst;
            check_call_args_impl(s, inst->params, args, call_loc, NULL, NULL, at, na);
            return inst->type;
        }
        return NULL;
    }
    sema_add_call(s, sym->name, sym->node->loc, sym->node->src_file, "function", refloc);
    struct mc_node *selparams = cand_params_alloc(&cands[pick]);
    check_call_args_impl(s, selparams, args, call_loc, NULL, NULL, at, na);
    return cands[pick].ret;
}

/* ---------- 接口签名替换（定义；声明见前向声明块） ---------- */
static const struct mc_type *env_lookup(const struct sig_env *e, const char *name)
{
    if (!name) return NULL;
    for (int i = 0; i < e->n; i++)
        if (e->name[i] && strcmp(e->name[i], name) == 0) return e->val[i];
    return NULL;
}

/* 按环境替换类型里的接口类型参数（未绑定的名字保持不变 —— 类的类型参数名即声明形态）
 * 泛型实例的实参、数组/指针/引用的元素都递归替换；自映射（T→T）直接返回原节点 */
static struct mc_type *env_subst_type(const struct mc_type *t, const struct sig_env *e, int depth)
{
    if (!t || !e || e->n == 0 || depth > 8) return (struct mc_type *)t;
    if (t->tkind == MT_PRIMARY) {
        const struct mc_type *hit = env_lookup(e, t->name);
        if (hit && hit != t) {
            if (hit->tkind == MT_PRIMARY && hit->name && t->name && strcmp(hit->name, t->name) == 0)
                return (struct mc_type *)t;
            return env_subst_type(hit, e, depth + 1);
        }
        if (t->generics && t->generics->params) {
            struct mc_type *r = (struct mc_type *)calloc(1, sizeof *r);
            struct mc_generics *ng = (struct mc_generics *)calloc(1, sizeof *ng);
            struct mc_node **tail = &ng->params;
            r->base.kind = MCN_TYPE;
            r->tkind = t->tkind;
            r->name = t->name;
            r->resolved = t->resolved;
            r->is_readonly = t->is_readonly;
            r->is_volatile = t->is_volatile;
            r->generics = ng;
            for (const struct mc_node *a = t->generics->params; a; a = a->next) {
                const struct mc_param *ap = (const struct mc_param *)a;
                struct mc_param *np = (struct mc_param *)calloc(1, sizeof *np);
                np->base.kind = MCN_PARAM;
                np->name = ap->name;
                np->type = env_subst_type(ap->type, e, depth + 1);
                *tail = (struct mc_node *)np;
                tail = &np->base.next;
            }
            return r;
        }
        return (struct mc_type *)t;
    }
    struct mc_type *ne = env_subst_type(t->elem, e, depth + 1);
    struct mc_type *r = (struct mc_type *)calloc(1, sizeof *r);
    r->base.kind = MCN_TYPE;
    r->tkind = t->tkind;
    r->elem = ne;
    r->is_readonly = t->is_readonly;
    r->is_volatile = t->is_volatile;
    r->generics = t->generics;
    return r;
}

static void env_sig_params_display_into(const struct mc_node *params, const struct sig_env *e,
                                        char *buf, size_t n)
{
    size_t used = 0;
    buf[0] = '\0';
    for (const struct mc_node *p = params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        char t[160], piece[200];
        type_str_into(env_subst_type(pa->type, e, 0), t, sizeof t);
        snprintf(piece, sizeof piece, "%s%s%s", used ? ", " : "", t, pa->varargs ? "..." : "");
        used = sig_append(buf, n, used, piece);
    }
}

static char *sig_key_of_params_env(const struct mc_node *params, const struct sig_env *e)
{
    int np = 0;
    for (const struct mc_node *p = params; p; p = p->next) np++;
    if (np == 0) return strdup("$0");
    char buf[4096];
    size_t used = 0;
    buf[0] = '\0';
    for (const struct mc_node *p = params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        char key[512], piece[520];
        type_key_into(env_subst_type(pa->type, e, 0), key, sizeof key);
        snprintf(piece, sizeof piece, "$%s%s", pa->varargs ? "V" : "", key);
        used = sig_append(buf, sizeof buf, used, piece);
    }
    return strdup(buf);
}

/* 类的 implements 项 → 环境（接口类型参数名 ← 该项的实参类型） */
static struct sig_env env_for_implements(const struct mc_class *ic, const struct mc_node *im)
{
    struct sig_env e = {0};
    if (!ic || !ic->generics || !im || im->kind != MCN_IDENT) return e;
    const struct mc_ident *id = (const struct mc_ident *)im;
    if (!id->generics) return e;
    const struct mc_node *pp = ic->generics->params;
    const struct mc_node *pa = id->generics->params;
    for (; pp && pa; pp = pp->next, pa = pa->next) {
        const struct mc_param *ppp = (const struct mc_param *)pp;
        const struct mc_param *pap = (const struct mc_param *)pa;
        if (e.n >= SEMA_MAX_ENV || !ppp->name || !pap->type) continue;
        e.name[e.n] = ppp->name;
        e.val[e.n] = pap->type;
        e.n++;
    }
    return e;
}

/* 进入父接口：父接口的类型参数名 ← 该项实参在当前环境里替换后的类型（可多级） */
static struct sig_env env_for_parent(const struct sig_env *cur, const struct mc_class *pic,
                                     const struct mc_node *pim)
{
    struct sig_env e = *cur;
    if (!pic || !pic->generics || !pim || pim->kind != MCN_IDENT) return e;
    const struct mc_ident *id = (const struct mc_ident *)pim;
    if (!id->generics) return e;
    const struct mc_node *pp = pic->generics->params;
    const struct mc_node *pa = id->generics->params;
    for (; pp && pa; pp = pp->next, pa = pa->next) {
        const struct mc_param *ppp = (const struct mc_param *)pp;
        const struct mc_param *pap = (const struct mc_param *)pa;
        if (e.n >= SEMA_MAX_ENV || !ppp->name || !pap->type) continue;
        e.name[e.n] = ppp->name;
        e.val[e.n] = env_subst_type(pap->type, cur, 0);
        e.n++;
    }
    return e;
}

static void collect_iface_methods_rec(struct mc_sema *s, const struct mc_class *ic,
                                      struct sig_env env, struct iface_method *out, int *nout,
                                      int max, int depth)
{
    if (!ic || depth > 16) return;
    for (const struct mc_node *m = ic->members; m; m = m->next) {
        if (m->kind != MCN_METHOD && m->kind != MCN_ITERATION) continue;
        const struct mc_member *meth = (const struct mc_member *)m;
        if (m->kind == MCN_METHOD && !meth->name) continue;
        char *sig = (m->kind == MCN_ITERATION) ? NULL : sig_key_of_params_env(meth->params, &env);
        int dup = 0;
        for (int i = 0; i < *nout; i++) {
            if (out[i].meth != meth) continue;
            if (!sig && !out[i].sig) { dup = 1; break; }
            if (sig && out[i].sig && strcmp(sig, out[i].sig) == 0) { dup = 1; break; }
        }
        if (dup) { free(sig); continue; }
        int np = 0, i = 0;
        for (const struct mc_node *p = meth->params; p; p = p->next) np++;
        if (np > SEMA_MAX_SIG_PARAMS) {   /* 设计 §10.6：超限干净报错，不静默截断 */
            sema_err(s, meth->base.loc, "method signature too long (%d parameters, limit %d)",
                     np, SEMA_MAX_SIG_PARAMS);
            free(sig);
            continue;
        }
        if (*nout >= max) {
            sema_err(s, ic->base.loc,
                     "too many interface methods (limit %d): remaining contracts are not checked", max);
            free(sig);
            continue;
        }
        struct iface_method *e = &out[*nout];
        memset(e, 0, sizeof *e);
        e->ic = ic;
        e->meth = meth;
        e->is_iter = (m->kind == MCN_ITERATION);
        e->sig = sig;
        e->ret = env_subst_type(meth->type, &env, 0);
        e->np = np;
        for (const struct mc_node *p = meth->params; p; p = p->next, i++) {
            const struct mc_param *pa = (const struct mc_param *)p;
            if (i < SEMA_MAX_SIG_PARAMS) e->pt[i] = env_subst_type(pa->type, &env, 0);
            if (pa->varargs) e->varargs = 1;
        }
        if (!e->is_iter) {
            char inner[512], whole[560];
            env_sig_params_display_into(meth->params, &env, inner, sizeof inner);
            snprintf(whole, sizeof whole, "%s", inner);
            e->disp = strdup(whole);
        }
        (*nout)++;
    }
    for (const struct mc_node *pim = ic->implements; pim; pim = pim->next) {
        struct mc_class *pic = class_of_iface_ref(s, pim);
        if (!pic) continue;
        collect_iface_methods_rec(s, pic, env_for_parent(&env, pic, pim), out, nout, max, depth + 1);
    }
}

/* 类（含祖先类）的实现接口闭包（含父接口），带类型实参替换；顺序：先按类的 implements 项、
 * 每项先接口自己声明的方法、再父接口；返回条目数（上限 max） */
static int collect_iface_methods(struct mc_sema *s, const struct mc_class *c,
                                 struct iface_method *out, int max)
{
    int n = 0;
    for (const struct mc_class *k = c; k; k = class_parent_view(s, k)) {
        for (const struct mc_node *im = k->implements; im; im = im->next) {
            struct mc_class *ic = class_of_iface_ref(s, im);
            if (!ic) continue;
            collect_iface_methods_rec(s, ic, env_for_implements(ic, im), out, &n, max, 0);
        }
    }
    return n;
}

/* 只收集**显式命名**的接口（含父接口链）的方法，按实现侧实参替换（设计 §10.4）
 * env 来源：类（含祖先）里 iface_resolved == oic 的那条 implements 项；没有该项时用
 * override 自己写的类型实参（validate 已保证它和某条 implements 项一致） */
static int collect_iface_methods_named(struct mc_sema *s, struct mc_class *c,
                                       const struct mc_class *oic,
                                       const struct mc_generics *iface_generics,
                                       struct iface_method *out, int max)
{
    struct sig_env env = {0};
    int have = 0;
    for (const struct mc_class *k = c; k && !have; k = class_parent_view(s, k)) {
        for (const struct mc_node *im = k->implements; im; im = im->next) {
            if (im->kind != MCN_IDENT) continue;
            if (((const struct mc_ident *)im)->iface_resolved != oic) continue;
            env = env_for_implements(oic, im);
            have = 1;
            break;
        }
    }
    if (!have && oic->generics && iface_generics) {
        const struct mc_node *pp = oic->generics->params;
        const struct mc_node *pa = iface_generics->params;
        for (; pp && pa && env.n < SEMA_MAX_ENV; pp = pp->next, pa = pa->next) {
            const struct mc_param *ppp = (const struct mc_param *)pp;
            const struct mc_param *pap = (const struct mc_param *)pa;
            if (!ppp->name || !pap->type) continue;
            env.name[env.n] = ppp->name;
            env.val[env.n] = pap->type;
            env.n++;
        }
    }
    int n = 0;
    collect_iface_methods_rec(s, oic, env, out, &n, max, 0);
    return n;
}

/* 类（含祖先）里槽键 = name + sig 的实现成员：普通方法（非 abstract）按名字+sig，
 * override 按 iface_method+sig（接口槽键 = 接口方法名 + 参数签名，设计 §1.3）
 * 返回成员节点（check_interface_impls / check_abstract_impls 要标 used，设计 §10.7） */
static const struct mc_node *class_has_slot_impl(struct mc_sema *s, const struct mc_class *c,
                                                 const char *name, const char *sig)
{
    if (!name) return NULL;
    for (const struct mc_class *k = c; k; k = class_parent_view(s, k)) {
        for (const struct mc_node *m = k->members; m; m = m->next) {
            if (m->kind == MCN_METHOD) {
                const struct mc_member *mm = (const struct mc_member *)m;
                if (mm->is_static) continue;   /* 静态方法不占抽象/接口槽 */
                if (mm->is_abstract || !mm->name || strcmp(mm->name, name) != 0) continue;
                if (sig_key_eq(mm->sig_text, sig)) return m;
            } else if (m->kind == MCN_OVERRIDE) {
                const struct mc_override *ov = (const struct mc_override *)m;
                if (!ov->iface_method || strcmp(ov->iface_method, name) != 0) continue;
                if (sig_key_eq(ov->sig_text, sig)) return m;
            }
        }
    }
    return NULL;
}

/* ---------- 动态线程原语（sys::spawnThreadArg / joinThreadArg）的类型判定 ---------- */

/* 类型（解一层引用/指针后）是否是「类/接口」：枚举值是模块级单例、基础类型是裸数据，
 * 都不算「对象指针」；spawnThreadArg 的 entry 形参与第二个实参都按这个判据 */
static int thread_class_or_iface_elem_ok(struct mc_sema *s, const struct mc_type *t)
{
    if (!t) return 0;
    while (t->tkind == MT_REF || t->tkind == MT_PTR) t = t->elem;
    if (!t || t->tkind != MT_PRIMARY || !t->name || is_basic_name(t->name)) return 0;
    if (is_error_type(s, t)) return 1;   /* 已报错：不再级联 */
    struct mc_sym *cs = class_sym_of_type(s, t);
    if (!cs || cs->kind != SYM_CLASS) return 0;
    return ((const struct mc_class *)cs->node)->ckind != MCK_ENUM;
}

/* 类/接口类型是否带 ThreadSafe 标记：用于 B-推荐版的跨线程边界检查
 * - 类型名就是 ThreadSafe → 是
 * - 接口：沿 extends 链找 ThreadSafe（Runnable extends ThreadSafe）
 * - 类：沿 implements / 父类链找 ThreadSafe
 * 未声明 ThreadSafe 时一律拒绝（raw 线程原语要求显式标记） */
static int thread_type_is_threadsafe(struct mc_sema *s, const struct mc_type *t)
{
    while (t && (t->tkind == MT_REF || t->tkind == MT_PTR)) t = t->elem;
    if (!t || t->tkind != MT_PRIMARY || !t->name) return 0;
    if (strcmp(t->name, "ThreadSafe") == 0) return 1;
    if (is_error_type(s, t)) return 1;   /* 已报错：不再级联 */
    struct mc_sym *cs = class_sym_of_type(s, t);
    if (!cs || cs->kind != SYM_CLASS) return 0;
    const struct mc_class *c = (const struct mc_class *)cs->node;
    if (c->ckind == MCK_ENUM) return 0;
    if (c->ckind == MCK_INTERFACE)
        return iface_extends(s, (struct mc_class *)c, "ThreadSafe", 0);
    return implements_interface(s, c->name, "ThreadSafe");
}

/* 入口形参是**类/接口引用**（`Runnable&` / `Job&`），且该类型带 ThreadSafe 标记：
 * 运行时只把对象指针交给新线程，线程**借用**该对象（不拥有）；按值形参会让新线程在退出时
 * 析构对象，而父线程仍拥有它 ⇒ double free / use-after-free（strace 报 exit 138） */
static int thread_entry_param_ok(struct mc_sema *s, const struct mc_type *t)
{
    return t && t->tkind == MT_REF && thread_class_or_iface_elem_ok(s, t->elem)
        && thread_type_is_threadsafe(s, t->elem);
}

/* 表达式类型是否是「类/接口值」：类/接口实例、类引用，或泛型参数 T 且上界是类/接口
 * （标准库 Thread<T extends Runnable> 里传 this.task 的情形） */
static int thread_arg_value_ok(struct mc_sema *s, const struct mc_type *t)
{
    if (!t) return 0;
    if (t->tkind == MT_REF) t = t->elem;
    if (!t || t->tkind != MT_PRIMARY || !t->name) return 0;
    if (is_basic_name(t->name)) return 0;
    if (is_error_type(s, t)) return 1;   /* 已报错：不再级联 */
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (!pa->name || strcmp(pa->name, t->name) != 0) continue;
        /* 类型参数的要求里只要有一条带 ThreadSafe（如 Runnable extends ThreadSafe）
         * 即满足；泛型任务 T require Runnable 因此可传给 spawnThreadArg */
        for (const struct mc_node *b = pa->bounds; b; b = b->next) {
            const struct mc_type *bt = (const struct mc_type *)b;
            if (thread_class_or_iface_elem_ok(s, bt) && thread_type_is_threadsafe(s, bt))
                return 1;
        }
        return 0;
    }
    struct mc_sym *cs = class_sym_of_type(s, t);
    if (!cs || cs->kind != SYM_CLASS) return 0;
    const struct mc_class *c = (const struct mc_class *)cs->node;
    return c->ckind != MCK_ENUM && thread_type_is_threadsafe(s, t);
}

/* ---------- 调用 ---------- */
/* 内建 asm()/asmVoid() 调用：候选全是 mortise.arch.x86_64 的内建声明
 *  - 实参个数 1..7（code + a0..a5），code 必须是字符串字面量
 *  - 形参类型按选中的声明用正常实参校验；不记调用边、不依赖运行时符号 */
static int func_cands_all_builtin_asm(const struct func_cands *fc)
{
    if (!fc || fc->n <= 0 || fc->ambiguous || fc->overflow) return 0;
    for (int i = 0; i < fc->n; i++) {
        const struct mc_sym *sy = fc->syms[i];
        if (!sy || sy->kind != SYM_FUNC || !sy->node || sy->node->kind != MCN_METHOD) return 0;
        if (!((const struct mc_member *)sy->node)->is_builtin_asm) return 0;
    }
    return 1;
}

static struct mc_type *check_asm_builtin_call(struct mc_sema *s, struct mc_call *c,
                                              struct func_cands *fc, const char *display_name,
                                              mc_src_loc call_loc)
{
    int na = 0;
    for (struct mc_node *a = c->args; a; a = a->next) na++;
    if (na == 0) {
        sema_err(s, call_loc, "%s expects at least 1 argument: (code[, a0..a5])", display_name);
        return NULL;
    }
    if (na > 7) {
        sema_err(s, call_loc, "%s: at most 6 u64 arguments after the code literal (got %d)",
                 display_name, na - 1);
        return NULL;
    }
    if (c->type_args) {
        sema_err(s, call_loc, "function '%s' is not generic (remove the type arguments)", display_name);
        return NULL;
    }
    struct mc_node *first = c->args;
    if (first->kind != MCN_STRING_LIT) {
        sema_err(s, first->loc, "%s: code must be a string literal", display_name);
        return NULL;
    }
    struct mc_sym *sel_sym = NULL;
    for (int i = 0; i < fc->n; i++) {
        const struct mc_member *m = (const struct mc_member *)fc->syms[i]->node;
        int np = 0;
        for (const struct mc_node *p = m->params; p; p = p->next) np++;
        if (np == na) { sel_sym = fc->syms[i]; break; }
    }
    if (!sel_sym) {
        sema_err(s, call_loc, "%s: no overload matches %d argument(s)", display_name, na);
        return NULL;
    }
    const struct mc_member *sel = (const struct mc_member *)sel_sym->node;
    sel_sym->used = 1;
    c->resolved_decl = sel_sym->node;
    check_call_args(s, sel->params, c->args, call_loc, NULL, NULL);
    return sel->type;
}

static struct mc_type *check_call(struct mc_sema *s, struct mc_call *c)
{
    struct mc_node *fn = c->fn;
    struct mc_type *ret = NULL;
    struct mc_node *params = NULL;
    const struct mc_node *gparams = NULL, *gargs = NULL;

    if (fn->kind == MCN_IDENT) {
        struct mc_ident *id = (struct mc_ident *)fn;
        /* 顶层函数重载；块作用域里的同名值（局部变量/形参）仍优先于顶层函数
         * （与旧 find_sym 的作用域语义一致）→ 继续报「非函数」 */
        int block_shadow = 0;
        for (struct mc_scope *sc = s->cur; sc && !sc->owner && !block_shadow; sc = sc->parent)
            for (struct mc_sym *y = sc->syms; y; y = y->next)
                if (y->name && strcmp(y->name, id->name) == 0) { block_shadow = 1; break; }
        if (block_shadow) { sema_err(s, fn->loc, "'%s' is not a function", id->name); return NULL; }
        struct func_cands fc;
        memset(&fc, 0, sizeof fc);
        collect_func_cands_ident(s, id->name, &fc);
        if (fc.ambiguous) {
            sema_err(s, fn->loc, "ambiguous function name '%s' (imported from more than one namespace)", id->name);
            return NULL;
        }
        if (fc.n == 0) {
            /* 裸调用静态方法 / 实例方法：不走类成员解析（静态方法必须写类名） */
            if (s->cur_class && id->name) {
                const struct mc_member *sm = find_static_method_raw(s->cur_class, id->name);
                if (sm) {
                    sema_err(s, fn->loc, "static method '%s' of class '%s' must be called on the class: "
                                         "'%s.%s(...)'",
                             id->name, s->cur_class->name ? s->cur_class->name : "?",
                             s->cur_class->name ? s->cur_class->name : "?", id->name);
                    return NULL;
                }
            }
            if (vis_hidden(s, id->name))
                sema_err(s, fn->loc, "function '%s' is not visible in this file%s", id->name, vis_hint(s, id->name));
            else
                sema_err(s, fn->loc, "undefined function '%s'%s", id->name, name_hint(s, id->name));
            return NULL;
        }
        if (func_cands_all_builtin_asm(&fc))
            return check_asm_builtin_call(s, c, &fc, id->name, fn->loc);
        struct mc_sym *sym = fc.syms[0];
        if (sym->kind == SYM_CLASS) {
            /* 构造器调用语法 `Type(args)`（规范：`throw <异常类型>(参数)`；与 `construct` 同一语义）
             * 按构造器重载解析（单候选走既有 check_call_args 原样） */
            if (c->type_args) {
                sema_err(s, fn->loc, "class '%s' does not take explicit type arguments in a call "
                                     "(write '%s<...>(...)' or 'new %s<...>(...)')",
                         id->name, id->name, id->name);
                return NULL;
            }
            struct mc_class *cc = (struct mc_class *)sym->node;
            struct call_choice ch;
            int ok = resolve_ctor_call(s, cc, c->args, c->fn->loc, NULL, NULL, 0, &ch);
            /* 不可访问/无匹配时只保留那一条诊断，不再做签名对比（避免连带噪音）
             * 实参表达式仍在未求值时逐个 check_expr（与旧的可访问性分支一致） */
            if (!ok) {
                if (!ch.args_evaluated)
                    for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
            } else if (ch.multi) {
                check_call_args_impl(s, ch.params, c->args, c->fn->loc, NULL, NULL, ch.pre, ch.npre);
            } else if (ch.params || c->args) {
                check_call_args(s, ch.params, c->args, c->fn->loc, NULL, NULL);
            }
            /* 盖章：构造器放 resolved_member（kind == MCN_CONSTRUCTOR；NULL = 隐式无参），
             * 类放 resolved_owner（mc_call 没有 resolved_ctor 字段，见 ast.h） */
            c->resolved_member = ch.member;
            c->resolved_owner = cc;
            c->resolved_decl = sym->node;      /* codegen：构造调用（发射该类的符号名） */
            sema_add_ref_name(s, id->name, fn->loc, cc->base.loc, cc->base.src_file, "class");
            sema_add_call(s, cc->name, cc->base.loc, cc->base.src_file, "constructor", fn->loc);
            /* 构造调用表达式的类型带**类身份**；`beta::Item b = alpha::Item(3);`
             * 会因为两侧源码名都是 Item 而被判为兼容（H5） */
            struct mc_type *rt = mk_primary(id->name);
            rt->resolved = cc;
            return rt;
        }
        return resolve_func_cands(s, &fc, c->args, fn->loc, id->name, id->name, fn->loc, c);
    } else if (fn->kind == MCN_MEMBER) {
        struct mc_memberx *m = (struct mc_memberx *)fn;
        /* 规范 13.2 / §7.7：`ns.f(...)` 点号形式 —— 对象是**命名空间名**（局部/全局没有同名值）时
         * 按 `ns::f(...)` 解析；与 `::` 形式走同一条符号查找（find_sym_qual） */
        if (m->obj && m->obj->kind == MCN_IDENT && !((struct mc_ident *)m->obj)->ns_qual) {
            struct mc_ident *oid = (struct mc_ident *)m->obj;
            if (!find_sym(s->cur, oid->name)) {
                int nv0 = 0;
                struct func_cands fc;
                memset(&fc, 0, sizeof fc);
                collect_func_cands_qual(s, oid->name, m->name, &nv0, &fc);
                if (!fc.ambiguous && fc.n > 0) {
                    if (fc.syms[0]->kind != SYM_FUNC) {
                        sema_err(s, fn->loc, "'%s.%s' is not a function", oid->name, m->name);
                        return NULL;
                    }
                    if (func_cands_all_builtin_asm(&fc))
                        return check_asm_builtin_call(s, c, &fc, m->name, fn->loc);
                    return resolve_func_cands(s, &fc, c->args, fn->loc, m->name, m->name,
                                              m->name_loc, c);
                }
                /* 歧义/解析失败：与旧行为一致，落到下面的成员调用路径 */
            }
        }
        /* `C.m(args)` / `ns::C.m(args)` / `ns.C.m(args)`：类名上的静态方法调用（v1 不继承）
         * 类名被局部变量 / 全局值遮蔽时 class_ref_of_expr 返回 NULL，落回实例调用路径 */
        {
            struct mc_sym *cls_sym = NULL;
            struct mc_class *kref = class_ref_of_expr(s, m->obj, 0, &cls_sym);
            if (kref && kref->ckind != MCK_ENUM)
                return check_static_call(s, kref, cls_sym, c, m->name, m->name_loc,
                                         m->obj ? m->obj->loc : fn->loc);
        }
        struct mc_type *ot = check_expr(s, m->obj);
        if (!ot) return NULL;
        struct mc_type *ott = ref_target(ot);
        if (ott->tkind != MT_PRIMARY) { sema_err(s, fn->loc, "method call on non-class"); return NULL; }
        if (is_error_type(s, ott)) return NULL;   /* 同上：错误类型不再补噪音 */
        int amb_m = 0;
        struct mc_class *cls = recv_member_owner(s, ott, m->name, &amb_m);
        if (amb_m) { type_param_ambiguous_err(s, m->name_loc, m->name, ott); return NULL; }
        if (!cls) {
            const char *h = (ott->name && !is_basic_name(ott->name)) ? name_hint(s, ott->name) : "";
            sema_err(s, fn->loc, "'%s' is not a class%s%s", ot->name, type_param_hint(s, ott), h);
            return NULL;
        }
        /* 方法重载解析（设计 §3.4）；单候选时走 check_call_args 原样（零漂移）
         * 多候选时上述解析里已把实参逐个求值一次，选目标后按选中形参校验 */
        const struct mc_node *gp = NULL, *ga = NULL;
        /* 泛型类的**父类检查视图**没有 generics 表（成员已替换）：参数表取被具体化的声明类 */
        const struct mc_class *gpdecl = cls->inst_of ? cls->inst_of : cls;
        if (ott->generics && gpdecl->generics) { gp = gpdecl->generics->params; ga = ott->generics->params; }
        /* turbofish：方法调用的显式类型实参（`obj.m::<s32>(x)`） */
        const struct mc_type *xt[SEMA_MAX_CALL_ARGS];
        int xn = 0;
        if (c->type_args) {
            xn = resolve_explicit_type_args(s, c->type_args, fn->loc, xt);
            if (xn < 0) return NULL;
        }
        struct call_choice ch;
        if (!resolve_method_call(s, cls, m->name, c->args, fn->loc, gp, ga, xt, xn, &ch))
            return NULL;
        /* 泛型方法：推断类型实参 → 按需单态化（函数体按具体类型完整检查） */
        if (is_generic_fn((const struct mc_member *)ch.member)) {
            struct mc_member *decl = (struct mc_member *)ch.member;
            struct mc_member *decl_src = decl;   /* 声明成员：引用位置与 used 标记按它 */
            struct mc_class *gm_owner = (struct mc_class *)ch.owner;
            /* 泛型类的泛型方法：类参数取接收者的实参，方法参数取调用点
             * 接收者未具体化（泛型骨架里的 this / Box<T>）→ 单条诊断，不进入实例化 */
            if (decl->generic_bad) return NULL;   /* 声明处已报（例如类型参数同名），不补级联 */
            if (gm_owner && gm_owner->inst_of) {
                /* 成员声明在泛型父类的检查视图上：按接收者实参取该父类的具体化视图
                 * （视图的成员类型已替换，实例化出的方法实例挂到与发射类同名的实例上） */
                struct mc_class *view = receiver_ancestor_view(s, ott, gm_owner);
                if (!view && ga) view = class_view_of(s, gm_owner->inst_of, ga);
                if (!view) {
                    sema_err(s, fn->loc,
                             "generic method '%s' of generic class '%s' needs an instantiated receiver "
                             "(instantiate the class first, e.g. '%s<s32>')",
                             m->name, gm_owner->inst_of->name ? gm_owner->inst_of->name : "?",
                             gm_owner->inst_of->name ? gm_owner->inst_of->name : "?");
                    return NULL;
                }
                struct mc_member *tmpl = class_view_method(view, decl);
                if (!view || !tmpl) {
                    sema_err(s, fn->loc,
                             "generic method '%s' of class '%s' has no template in this class instance",
                             m->name, gm_owner->inst_of->name ? gm_owner->inst_of->name : "?");
                    return NULL;
                }
                gm_owner = view;
                decl = tmpl;
            } else if (gm_owner && gm_owner->generics) {
                if (!receiver_is_instantiated(s, gm_owner, cls, ga)) {
                    sema_err(s, fn->loc,
                             "generic method '%s' of generic class '%s' needs an instantiated receiver "
                             "(instantiate the class first, e.g. '%s<s32>')",
                             m->name, gm_owner->name ? gm_owner->name : "?",
                             gm_owner->name ? gm_owner->name : "?");
                    return NULL;
                }
                struct mc_class *view = class_view_of(s, gm_owner, ga);
                struct mc_member *tmpl = class_view_method(view, decl);
                if (!view || !tmpl) {
                    sema_err(s, fn->loc,
                             "generic method '%s' of class '%s' has no template in this class instance",
                             m->name, gm_owner->name ? gm_owner->name : "?");
                    return NULL;
                }
                gm_owner = view;
                decl = tmpl;
            }
            const struct mc_type *at[SEMA_MAX_CALL_ARGS];
            int na = eval_call_types(s, c->args, ch.pre, ch.npre, at, fn->loc);
            if (na >= 0) {
                struct mc_member *inst = instantiate_selected_generic(s, decl, gm_owner,
                                                                      ch.params, c->args, fn->loc, at, na,
                                                                      xt, xn, 1);
                if (inst) {
                    check_call_args_impl(s, inst->params, c->args, fn->loc, NULL, NULL, at, na);
                    c->resolved_member = (struct mc_node *)inst;
                    /* 泛型类的泛型方法：owner 是实例上下文（symname = 特化类的发射名） */
                    c->resolved_owner = gm_owner;
                    /* 实例形参/返回类型已是具体类型：codegen 的 callee_ret_type /
                     * callee_params 都优先取 resolved_decl */
                    c->resolved_decl = (struct mc_node *)inst;
                    decl->used = 1;
                    decl_src->used = 1;   /* 骨架声明也算被引用（--warnings / --gc 的私有方法裁剪） */
                    sema_add_ref_name(s, m->name, m->name_loc, decl_src->base.loc, cls->base.src_file, "method");
                    sema_add_call(s, m->name, decl_src->base.loc, cls->base.src_file, "method", m->name_loc);
                    /* 与普通方法调用同一套接收者检查（实例体已是具体类型，可直接分析） */
                    if (m->obj && m->obj->kind == MCN_IDENT) {
                        struct mc_sym *rs = find_sym(s->cur, ((struct mc_ident *)m->obj)->name);
                        if (rs && rs->kind == SYM_VAR && rs->is_final && rs->type &&
                            rs->type->tkind == MT_REF && inst->body &&
                            fn_mutates_this(s, cls, (const struct mc_node *)inst, 0))
                            sema_err(s, fn->loc,
                                     "cannot call method '%s' through 'final' reference '%s': the method may "
                                     "modify the receiver; use a mutable 'T&' borrow (规范 10.2 只读借用)",
                                     m->name, ((struct mc_ident *)m->obj)->name);
                    }
                    {
                        char fld[80];
                        if (fn_consumes_this_field(s, cls, (const struct mc_node *)inst, fld, sizeof fld)) {
                            char base[200], full[280];
                            if (place_path(m->obj, base, sizeof base)) {
                                snprintf(full, sizeof full, "%s.%s", base, fld);
                                if (path_moved(s, full))
                                    sema_err(s, fn->loc, "use of moved value '%s'", full);
                                else
                                    add_moved_path(s, full);
                            }
                        }
                    }
                    return inst->type;
                }
            }
            return NULL;   /* 推断/约束失败：已报诊断，不补级联 */
        }
        struct mc_node *mb = (struct mc_node *)ch.member;
        /* 返回类型与形参都用解析器给出的**替换后**版本（设计 §10.5：接口父链的类型实参
         * 已逐层替换，用接收者的 gparams/gargs 再套一遍会错） */
        ret = ch.ret ? ch.ret : cls_member_type(mb);
        params = ch.params;
        /* 盖章（设计 §2）：选中成员 + 声明类；codegen 的槽键/符号只依赖它 */
        c->resolved_member = mb;
        c->resolved_owner = ch.owner;
        if (ch.multi) check_call_args_impl(s, params, c->args, fn->loc, NULL, NULL, ch.pre, ch.npre);
        else check_call_args(s, params, c->args, fn->loc, NULL, NULL);
        /* 方法调用的声明也记进 resolved_decl —— codegen 的
         * `call_returns_heap_array` / `call_returns_fresh_copy` 只认 resolved_decl，
         * 方法调用不设时方法返回的堆运行时数组/复制类对象在调用方**不接管所有权**
         * （`--check-leaks` 报泄漏 1 块）；**只对返回数组 / 复制类的声明设置**：codegen 的
         * `callee_param_type` 也优先用 resolved_decl 取形参，对 `push(T v)` 这类泛型方法也设置时，
         * 形参类型停留在类型参数 `T`（未替换）⇒ 按值 move 判定漏判，出现双重释放
         * （`Item a = new Item(1); l.push(a);` → 运行期 double free） */
        {
            const struct mc_type *mrt = cls_member_type(mb);
            /* 只对**返回数组**的方法设置：复制类返回值已有既有路径（`call_returns_fresh_copy`
             * 的按名回退 + 复制语义），再标 resolved_decl 会让 `call_returns_fresh_copy` 也命中
             * ⇒ 调用方把复制类对象当拥有块释放，与返回时的复制/临时量清理叠加成双重释放
             * （`return_new_and_ret_type` 夹具 heap 被踩坏）；数组返回值没有复制语义 */
            if (mrt && mrt->tkind == MT_ARRAY) c->resolved_decl = mb;
        }
        sema_add_ref_name(s, m->name, m->name_loc, mb->loc, cls->base.src_file, "method");
        if (mb->kind == MCN_METHOD) {
            ((struct mc_member *)mb)->used = 1;
            sema_add_call(s, m->name, mb->loc, cls->base.src_file, "method", m->name_loc);
        }
        /* 规范 10.2：`final T&` 是只读借用 —— 被调方法若可能修改接收者则拒绝
         * （只拦直接写字段时，`f.setX(99)` 这样的调用仍能改） */
        if (m->obj && m->obj->kind == MCN_IDENT) {
            struct mc_sym *rs = find_sym(s->cur, ((struct mc_ident *)m->obj)->name);
            if (rs && rs->kind == SYM_VAR && rs->is_final && rs->type && rs->type->tkind == MT_REF) {
                /* 只有**有函数体**的方法才能判定是否修改接收者；接口方法 / `abstract` 方法没有实现可看，
                 * 一律拦会让 `final Interface&` 完全不可调用（`final Shape& s; s.area()` 会被误拒）——
                 * 这类调用放行，限制记在文档里 */
                const struct mc_node *cbody = cls_member_body(mb);
                if (cbody && fn_mutates_this(s, cls, mb, 0))
                    sema_err(s, fn->loc, "cannot call method '%s' through 'final' reference '%s': the method may "
                                         "modify the receiver; use a mutable 'T&' borrow (规范 10.2 只读借用)",
                             m->name, ((struct mc_ident *)m->obj)->name);
            }
        }
        /* 被调方消费了接收者的拥有字段（`P get() { return this.p; }`）→ 调用后 `接收者.p` 已移出：
         * 之后再读它就报「use of moved value」，不落到运行期空指针 */
        {
            char fld[80];
            if (fn_consumes_this_field(s, cls, mb, fld, sizeof fld)) {
                char base[200], full[280];
                if (place_path(m->obj, base, sizeof base)) {
                    snprintf(full, sizeof full, "%s.%s", base, fld);
                    /* 该字段已被**上一次同种调用**移出 → 第二次调用会再把同一个对象送出去
                     * （两份所有权，运行期双重释放）→ 这里报「已移动」，不等运行期崩溃 */
                    if (path_moved(s, full)) sema_err(s, fn->loc, "use of moved value '%s'", full);
                    else add_moved_path(s, full);
                }
            }
        }
        return ret;   /* 返回类型/形参均已替换（见上方 ch.ret / ch.params） */
    } else if (fn->kind == MCN_NS_MEMBER) {
        /* `ns::f(...)` / `ns::Type(...)`：命名空间限定访问（规范 4.2/8）——
         * 命名空间需对本文件可见（自身 namespace，或被 import 引入），再在其中按名解析 */
        struct mc_memberx *nm = (struct mc_memberx *)fn;
        const char *qns = ns_qual_of(nm->obj);
        if (!qns) { sema_err(s, fn->loc, "invalid namespace qualifier"); return NULL; }
        /* 内建命名空间的原语非泛型：turbofish 不被静默忽略 */
        if (c->type_args && (strcmp(qns, "sys") == 0 || strcmp(qns, "memory") == 0)) {
            sema_err(s, fn->loc, "function '%s::%s' is not generic (remove the type arguments)",
                     qns, nm->name ? nm->name : "?");
            return NULL;
        }
        /* 规范 10.3 裸指针的手动管理：`memory::alloc(size)` / `memory::free(ptr)` 是**内建**，
         * 无需 import；codegen 用 `resolved_decl->symname` 直接发射 `call __alloc` / `call __free` */
        /* Linux 宿主调试 I/O 原语：`sys::write(fd, data[, n])`与
         * `sys::read(fd, buf[, n])`；仅用于 `--elf`/`--emit` 在 Linux 上跑调试
         * Tenon 目标由平台库（mortise.tenon.*）封装 sys::invoke 提供；原接口类/编号表设计已撤销 */
        if (strcmp(qns, "sys") == 0 && nm->name &&
            (strcmp(nm->name, "write") == 0 || strcmp(nm->name, "read") == 0)) {
            int is_read = strcmp(nm->name, "read") == 0;
            int an = 0;
            struct mc_node *a1 = NULL, *a2 = NULL, *a3 = NULL;
            for (struct mc_node *a = c->args; a; a = a->next) {
                if (++an == 1) a1 = a;
                else if (an == 2) a2 = a;
                else if (an == 3) a3 = a;
            }
            if (an < 2 || an > 3) {
                sema_err(s, fn->loc, "sys::%s expects 2 or 3 arguments: (fd, data[, n])", nm->name);
                return mk_primary("ssize");
            }
            struct mc_type *tf = check_expr(s, a1);
            if (!tf || !(tf->tkind == MT_PRIMARY && is_integer_name(tf->name)))
                sema_err(s, a1->loc, "sys::%s fd must be an integer", nm->name);
            struct mc_type *td = check_expr(s, a2);
            if (!td || td->tkind != MT_ARRAY)
                sema_err(s, a2->loc, "sys::%s data must be an array (char[]/string)", nm->name);
            if (a3) {
                struct mc_type *tn = check_expr(s, a3);
                if (!tn || !(tn->tkind == MT_PRIMARY && is_integer_name(tn->name)))
                    sema_err(s, a3->loc, "sys::%s length must be an integer", nm->name);
            }
            struct mc_member *bi = (struct mc_member *)calloc(1, sizeof *bi);
            bi->base.kind = MCN_METHOD;
            bi->name = (char *)nm->name;
            bi->symname = is_read ? (char *)"__sys_read" : (char *)"__sys_write";
            c->resolved_decl = (struct mc_node *)bi;
            return mk_primary("ssize");
        }
        /* 缓冲输出：sys::out(data[, n]) 追加到运行时缓冲（满 64 KiB 或 flush 时写出），
         * sys::flush() 立即写出；stdio 的 print 走这条，避免每次一个 write 系统调用 */
        if (strcmp(qns, "sys") == 0 && nm->name && strcmp(nm->name, "out") == 0) {
            int an = 0;
            struct mc_node *a1 = NULL, *a2 = NULL;
            for (struct mc_node *a = c->args; a; a = a->next) {
                if (++an == 1) a1 = a;
                else if (an == 2) a2 = a;
            }
            if (an < 1 || an > 2) {
                sema_err(s, fn->loc, "sys::out expects 1 or 2 arguments: (data[, n])");
                return mk_primary("ssize");
            }
            struct mc_type *td = check_expr(s, a1);
            if (!td || td->tkind != MT_ARRAY)
                sema_err(s, a1->loc, "sys::out data must be an array (char[]/string)");
            if (a2) {
                struct mc_type *tn = check_expr(s, a2);
                if (!tn || !(tn->tkind == MT_PRIMARY && is_integer_name(tn->name)))
                    sema_err(s, a2->loc, "sys::out length must be an integer");
            }
            struct mc_member *bo = (struct mc_member *)calloc(1, sizeof *bo);
            bo->base.kind = MCN_METHOD;
            bo->name = (char *)nm->name;
            bo->symname = (char *)"__sys_out";
            c->resolved_decl = (struct mc_node *)bo;
            return mk_primary("ssize");
        }
        if (strcmp(qns, "sys") == 0 && nm->name && strcmp(nm->name, "flush") == 0) {
            if (c->args) sema_err(s, fn->loc, "sys::flush takes no arguments");
            struct mc_member *bf = (struct mc_member *)calloc(1, sizeof *bf);
            bf->base.kind = MCN_METHOD;
            bf->name = (char *)nm->name;
            bf->symname = (char *)"__sys_flush";
            c->resolved_decl = (struct mc_node *)bf;
            return mk_primary("void");
        }
        /* Linux 宿主文件原语：`sys::open(path, flags)` / `sys::close(fd)`
         * path 是 **NUL 结尾**的 char[]（`sys::write` 那种带长度头的数组不行），
         * 标准库 `mortise.io.fs` 负责复制并补 `'\0'` */
        /* 文件/目录原语：open / close / unlink / rename / lseek /
         * mkdir / rmdir / getdents；path 一律须 **NUL 结尾** 的 char[]（`mortise.io.fs`
         * 负责复制并补 `'\0'`）；flags/mode/whence 用 Linux 取值 */
        if (strcmp(qns, "sys") == 0 && nm->name &&
            (strcmp(nm->name, "open") == 0 || strcmp(nm->name, "close") == 0 ||
             strcmp(nm->name, "unlink") == 0 || strcmp(nm->name, "rename") == 0 ||
             strcmp(nm->name, "lseek") == 0 || strcmp(nm->name, "mkdir") == 0 ||
             strcmp(nm->name, "rmdir") == 0 || strcmp(nm->name, "getdents") == 0)) {
            const char *sym = NULL;
            const char *rname = "s32";
            int nwant = 1;
            unsigned argmask = 0;    /* bit k = 第 k 个实参是数组 */
            if (strcmp(nm->name, "open") == 0) { sym = "__sys_open"; nwant = 2; argmask = 0x1; }
            else if (strcmp(nm->name, "close") == 0) { sym = "__sys_close"; }
            else if (strcmp(nm->name, "unlink") == 0) { sym = "__sys_unlink"; argmask = 0x1; }
            else if (strcmp(nm->name, "rename") == 0) { sym = "__sys_rename"; nwant = 2; argmask = 0x3; }
            else if (strcmp(nm->name, "lseek") == 0) { sym = "__sys_lseek"; nwant = 3; rname = "s64"; }
            else if (strcmp(nm->name, "mkdir") == 0) { sym = "__sys_mkdir"; nwant = 2; argmask = 0x1; }
            else if (strcmp(nm->name, "rmdir") == 0) { sym = "__sys_rmdir"; argmask = 0x1; }
            else { sym = "__sys_getdents"; nwant = 2; argmask = 0x2; }
            int an = 0;
            struct mc_node *args[3] = {NULL, NULL, NULL};
            for (struct mc_node *a = c->args; a; a = a->next) {
                if (an < 3) args[an] = a;
                an = an + 1;
            }
            if (an != nwant) {
                sema_err(s, fn->loc, "sys::%s expects exactly %d argument(s)", nm->name, nwant);
            } else {
                for (int k = 0; k < nwant; k++) {
                    struct mc_type *ta = check_expr(s, args[k]);
                    if (argmask & (1u << k)) {
                        if (!ta || ta->tkind != MT_ARRAY)
                            sema_err(s, args[k]->loc,
                                     "sys::%s argument #%d must be a char[] array", nm->name, k + 1);
                    } else if (!ta || !(ta->tkind == MT_PRIMARY && is_integer_name(ta->name))) {
                        sema_err(s, args[k]->loc, "sys::%s argument #%d must be an integer", nm->name, k + 1);
                    }
                }
            }
            struct mc_member *bi = (struct mc_member *)calloc(1, sizeof *bi);
            bi->base.kind = MCN_METHOD;
            bi->name = (char *)nm->name;
            bi->symname = (char *)sym;
            c->resolved_decl = (struct mc_node *)bi;
            return mk_primary(rname);
        }
        /* Linux 宿主调试原语：`sys::getpid()` / `sys::time()`（秒）/ `sys::sleepMs(ms)`
         * 与 sys::write/read 同属调试扩展；Tenon 目标由平台库替代 */
        if (strcmp(qns, "sys") == 0 && nm->name &&
            (strcmp(nm->name, "getpid") == 0 || strcmp(nm->name, "time") == 0 ||
             strcmp(nm->name, "timeMs") == 0 || strcmp(nm->name, "sleepMs") == 0 ||
             strcmp(nm->name, "getenv") == 0)) {
            int an = 0;
            struct mc_node *a1 = NULL;
            for (struct mc_node *a = c->args; a; a = a->next) {
                if (++an == 1) a1 = a;
            }
            const char *rname = "s32";
            const char *sym = "__sys_getpid";
            if (strcmp(nm->name, "getenv") == 0) {
                /* `sys::getenv(name)` → char*（`=` 之后的值；未设置返回 null） */
                int gan = 0;
                struct mc_node *ga1 = NULL;
                for (struct mc_node *a = c->args; a; a = a->next) { if (++gan == 1) ga1 = a; }
                if (gan != 1) sema_err(s, fn->loc, "sys::getenv expects exactly 1 argument (name)");
                else {
                    struct mc_type *ta = check_expr(s, ga1);
                    if (!ta || ta->tkind != MT_ARRAY)
                        sema_err(s, ga1->loc, "sys::getenv name must be char[]/string");
                }
                struct mc_member *bg = (struct mc_member *)calloc(1, sizeof *bg);
                bg->base.kind = MCN_METHOD;
                bg->name = (char *)nm->name;
                bg->symname = (char *)"__sys_getenv";
                c->resolved_decl = (struct mc_node *)bg;
                struct mc_type *ct = mk_primary("char");
                return mk_ptr(ct);
            }
            if (strcmp(nm->name, "time") == 0) { rname = "s64"; sym = "__sys_time"; }
            else if (strcmp(nm->name, "timeMs") == 0) { rname = "s64"; sym = "__sys_time_ms"; }
            else if (strcmp(nm->name, "sleepMs") == 0) { sym = "__sys_sleep_ms"; }
            if (strcmp(nm->name, "sleepMs") == 0) {
                if (an != 1) {
                    sema_err(s, fn->loc, "sys::sleepMs expects exactly 1 argument (milliseconds)");
                    return mk_primary("s32");
                }
                struct mc_type *tm = check_expr(s, a1);
                if (!tm || !(tm->tkind == MT_PRIMARY && is_integer_name(tm->name)))
                    sema_err(s, a1->loc, "sys::sleepMs milliseconds must be an integer");
            } else if (an != 0) {
                sema_err(s, fn->loc, "sys::%s expects no arguments", nm->name);
            }
            struct mc_member *bi = (struct mc_member *)calloc(1, sizeof *bi);
            bi->base.kind = MCN_METHOD;
            bi->name = (char *)nm->name;
            bi->symname = (char *)sym;
            c->resolved_decl = (struct mc_node *)bi;
            return mk_primary(rname);
        }
        /* 原子操作：`sys::atomic*` 系列，编译成单条 `lock` 前缀指令
         *
         * 放在 `sys::` 下的原因：这几个操作就是
         * 「对一块内存做不可分割的读改写」，与 `sys::*` 的其它宿主原语同级
         * 而且**不引入任何库/运行时依赖** —— 不需要线程安全分配器（见 `docs/11`），
         * 单线程下也完全可验证（`--check-leaks` 等门禁照常跑）
         *
         * 全部要求第一个实参是指针（`s32*` / `s64*` / `usize*` 等整数指针），
         * 其余实参是整数；返回值按族统一：
         *   - `add` / `sub` / `and` / `or` / `xor` / `xchg`：**返回旧值**（读改写语义）
         *   - `cas`（compare-and-swap）：返回**是否交换成功**（bool）
         *   - `load` / `store`：读 / 写一个 8 或 4 字节整数
         *   - `fence`：全屏障（`mfence`），无实参无返回
         */
        /* 线程原语：`sys::spawnThread(入口函数)` / `sys::threadYield()`
         * 与 `sys::atomic*` 同级 —— 宿主原语，不改变语言语义
         * 入口是**无参顶层函数名**（语言没有函数指针值） */
        if (strcmp(qns, "sys") == 0 && nm->name &&
            (strcmp(nm->name, "spawnThread") == 0 || strcmp(nm->name, "threadYield") == 0 ||
             strcmp(nm->name, "joinThread") == 0)) {
            int is_spawn = strcmp(nm->name, "spawnThread") == 0;
            int is_join = strcmp(nm->name, "joinThread") == 0;
            struct mc_node *a1 = c->args;
            if (is_spawn) {
                if (!a1 || a1->next || a1->kind != MCN_IDENT) {
                    sema_err(s, fn->loc, "sys::spawnThread expects exactly 1 argument: a top-level function name");
                    return mk_primary("s32");
                }
                const char *fname = ((struct mc_ident *)a1)->name;
                int found = 0;
                for (const struct mc_node *n = s->root; fname && n && !found; n = n->next)
                    if (n->kind == MCN_METHOD && ((const struct mc_member *)n)->name &&
                        strcmp(((const struct mc_member *)n)->name, fname) == 0 &&
                        ((const struct mc_member *)n)->body) {
                        if (is_generic_fn((const struct mc_member *)n) ||
                            ((const struct mc_member *)n)->is_generic_inst) {
                            sema_err(s, a1->loc, "sys::spawnThread: entry function '%s' cannot be generic "
                                                 "(the thread entry has no type arguments at run time)", fname);
                            return mk_primary("s32");
                        }
                        found = 1;
                    }
                if (!found) {
                    sema_err(s, a1->loc, "sys::spawnThread: '%s' is not a top-level function with a body", fname);
                    return mk_primary("s32");
                }
            } else if (is_join) {
                if (!a1 || a1->next) {
                    sema_err(s, fn->loc, "sys::joinThread expects exactly 1 argument (thread id)");
                    return mk_primary("s32");
                }
                struct mc_type *at = check_expr(s, a1);
                if (!at || !(at->tkind == MT_PRIMARY && at->name && is_integer_name(at->name)))
                    sema_err(s, a1->loc, "sys::joinThread expects an integer thread id");
            } else if (a1) {
                sema_err(s, fn->loc, "sys::threadYield expects no arguments");
            }
            struct mc_member *bt = (struct mc_member *)calloc(1, sizeof *bt);
            bt->base.kind = MCN_METHOD;
            bt->name = (char *)nm->name;
            bt->symname = (char *)(is_spawn ? "__sys_spawn_thread"
                              : (is_join ? "__sys_join_thread" : "__sys_thread_yield"));
            c->resolved_decl = (struct mc_node *)bt;
            return mk_primary("s32");
        }
        /* 动态线程原语：`sys::spawnThreadArg(entry, arg)` / `sys::joinThreadArg(handle)`
         * 供标准库 mortise.util.concurrent.thread 使用；与 4 槽静态池的 spawnThread/joinThread 并存
         * - entry 是**唯一的顶层函数**、恰好 1 个类/接口形参（运行时把 arg 当对象指针传入）
         * - arg 是类/接口值，或泛型参数 T 且上界是类/接口（Thread<T extends Runnable> 的 this.task）
         * - spawn 返回 usize 句柄（0 = 失败）；join 吃整数句柄、返回 s32
         * 两个原语都**不移动** arg：线程持有同一对象指针，生命周期由 Thread 的自动 join 保证 */
        if (strcmp(qns, "sys") == 0 && nm->name &&
            (strcmp(nm->name, "spawnThreadArg") == 0 || strcmp(nm->name, "joinThreadArg") == 0)) {
            int is_spawn_arg = strcmp(nm->name, "spawnThreadArg") == 0;
            struct mc_member *bt = (struct mc_member *)calloc(1, sizeof *bt);
            if (!bt) return mk_primary("void");
            bt->base.kind = MCN_METHOD;
            bt->name = (char *)nm->name;
            bt->symname = (char *)(is_spawn_arg ? "__sys_spawn_thread_arg" : "__sys_join_thread_arg");
            c->resolved_decl = (struct mc_node *)bt;
            struct mc_node *a1 = c->args, *a2 = (a1 ? a1->next : NULL);
            if (is_spawn_arg) {
                struct mc_node *a3 = a2 ? a2->next : NULL;
                if (!a1 || !a2 || (a3 && a3->next)) {
                    sema_err(s, fn->loc, "sys::spawnThreadArg expects 2 or 3 arguments: "
                                         "(entry: a top-level function name, arg: a ThreadSafe class/interface value, "
                                         "[stackSize: usize])");
                    for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
                    return mk_primary("usize");
                }
                if (a1->kind != MCN_IDENT) {
                    sema_err(s, a1->loc,
                             "sys::spawnThreadArg: the first argument must be a top-level function name");
                } else {
                    const char *fname = ((struct mc_ident *)a1)->name;
                    const struct mc_member *entry = NULL;
                    int nmatch = 0, nclass1 = 0, saw_value_class = 0, saw_unsafe_ref = 0;
                    for (const struct mc_node *n = s->root; n; n = n->next) {
                        if (n->kind != MCN_METHOD) continue;
                        const struct mc_member *m = (const struct mc_member *)n;
                        if (!m->name || strcmp(m->name, fname) != 0) continue;
                        nmatch++;
                        int np = 0;
                        for (const struct mc_node *p = m->params; p; p = p->next) np++;
                        if (np != 1) continue;
                        const struct mc_type *pt = ((const struct mc_param *)m->params)->type;
                        if (!thread_entry_param_ok(s, pt)) {
                            /* 引用形参但没带 ThreadSafe 标记（B-推荐版的跨线程边界检查） */
                            if (pt && pt->tkind == MT_REF && thread_class_or_iface_elem_ok(s, pt->elem))
                                saw_unsafe_ref = 1;
                            /* 单个类/接口**按值**形参：明确提示改用引用（新线程会析构父线程仍拥有的对象） */
                            else if (thread_class_or_iface_elem_ok(s, pt)) saw_value_class = 1;
                            continue;
                        }
                        if (!entry) entry = m;
                        nclass1++;
                    }
                    if (!entry) {
                        if (saw_unsafe_ref)
                            sema_err(s, a1->loc,
                                     "sys::spawnThreadArg: the entry parameter of '%s' must be a ThreadSafe "
                                     "class/interface reference; implement ThreadSafe (or use the standard "
                                     "Runnable, which extends ThreadSafe)", fname);
                        else if (saw_value_class)
                            sema_err(s, a1->loc,
                                     "sys::spawnThreadArg: the entry parameter of '%s' must be a "
                                     "class/interface reference ('T&'): the thread borrows the object, "
                                     "a by-value parameter would destroy it when the thread exits", fname);
                        else
                            sema_err(s, a1->loc,
                                     "sys::spawnThreadArg: '%s' is not a top-level function with exactly one "
                                     "class/interface reference parameter", fname);
                    }
                    else if (is_generic_fn(entry) || entry->is_generic_inst)
                        sema_err(s, a1->loc,
                                 "sys::spawnThreadArg: entry function '%s' cannot be generic "
                                 "(the thread entry has no type arguments at run time)", fname);
                    else if (nclass1 > 1 || nmatch > 1)
                        sema_err(s, a1->loc,
                                 "sys::spawnThreadArg: entry function '%s' must be unique "
                                 "(overloaded entries are not supported)", fname);
                    else {
                        sema_add_ref_name(s, fname, a1->loc, entry->base.loc, entry->base.src_file,
                                          "function");
                        /* 入口函数非普通调用：显式记一条调用边，--gc 才会把它当根保留
                         * （lea 指向一个被裁掉的符号 → elf assemble failed） */
                        sema_add_call(s, fname, entry->base.loc, entry->base.src_file, "function", fn->loc);
                    }
                }
                struct mc_type *at = check_expr(s, a2);
                if (at && !thread_arg_value_ok(s, at)) {
                    if (thread_class_or_iface_elem_ok(s, at))
                        sema_err(s, a2->loc,
                                 "sys::spawnThreadArg: the second argument must be ThreadSafe "
                                 "(implement ThreadSafe or use Runnable); got '%s'", type_str(at));
                    else
                        sema_err(s, a2->loc,
                                 "sys::spawnThreadArg: the second argument must be a class/interface value, "
                                 "got '%s'", type_str(at));
                }
                if (a3) {
                    struct mc_type *st = check_expr(s, a3);
                    if (!st || !(st->tkind == MT_PRIMARY && st->name && is_integer_name(st->name)))
                        sema_err(s, a3->loc, "sys::spawnThreadArg: stackSize must be an integer");
                }
                return mk_primary("usize");
            }
            if (!a1 || a1->next) {
                sema_err(s, fn->loc, "sys::joinThreadArg expects exactly 1 argument (a 'usize' thread handle)");
                for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
                return mk_primary("s32");
            }
            struct mc_type *ht = check_expr(s, a1);
            if (!ht || !(ht->tkind == MT_PRIMARY && ht->name && is_integer_name(ht->name)))
                sema_err(s, a1->loc, "sys::joinThreadArg expects an integer thread handle");
            return mk_primary("s32");
        }
        /* 栈式协程：sys::coCreate(entry, arg[, stackSize]) / coResume(h) / coYield() / coFree(h)
         * 约定与 spawnThreadArg 一致：entry 是唯一的顶层函数、恰好 1 个类/接口引用形参
         * arg 是 ThreadSafe 类/接口值；协程体跑在自己的栈上，yield 回主上下文 */
        if (strcmp(qns, "sys") == 0 && nm->name &&
            (strcmp(nm->name, "coCreate") == 0 || strcmp(nm->name, "coResume") == 0 ||
             strcmp(nm->name, "coYield") == 0 || strcmp(nm->name, "coFree") == 0)) {
            struct mc_member *bt = (struct mc_member *)calloc(1, sizeof *bt);
            if (!bt) return mk_primary("void");
            bt->base.kind = MCN_METHOD;
            bt->name = (char *)nm->name;
            c->resolved_decl = (struct mc_node *)bt;
            struct mc_node *a1 = c->args, *a2 = (a1 ? a1->next : NULL);
            if (strcmp(nm->name, "coCreate") == 0) {
                bt->symname = (char *)"__co_create";
                struct mc_node *a3 = a2 ? a2->next : NULL;
                if (!a1 || !a2 || (a3 && a3->next)) {
                    sema_err(s, fn->loc, "sys::coCreate expects 2 or 3 arguments: "
                                         "(entry: a top-level function name, arg: a ThreadSafe value, [stackSize: usize])");
                    for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
                    return mk_primary("usize");
                }
                if (a1->kind != MCN_IDENT) {
                    sema_err(s, a1->loc, "sys::coCreate: the first argument must be a top-level function name");
                } else {
                    const char *fname = ((struct mc_ident *)a1)->name;
                    const struct mc_member *entry = NULL;
                    int nmatch = 0, nok = 0;
                    for (const struct mc_node *n = s->root; n; n = n->next) {
                        if (n->kind != MCN_METHOD) continue;
                        const struct mc_member *m = (const struct mc_member *)n;
                        if (!m->name || strcmp(m->name, fname) != 0) continue;
                        nmatch++;
                        int np = 0;
                        for (const struct mc_node *pp = m->params; pp; pp = pp->next) np++;
                        if (np != 1) continue;
                        const struct mc_type *pt = ((const struct mc_param *)m->params)->type;
                        /* 协程与线程同栈同线程：不要求 ThreadSafe 标记，只要是一个类/接口引用 */
                        if (!pt || pt->tkind != MT_REF || !thread_class_or_iface_elem_ok(s, pt->elem)) continue;
                        if (!entry) entry = m;
                        nok++;
                    }
                    if (!entry) {
                        sema_err(s, a1->loc, "sys::coCreate: '%s' is not a top-level function with exactly one "
                                             "ThreadSafe class/interface reference parameter", fname);
                    } else if (is_generic_fn(entry) || entry->is_generic_inst) {
                        sema_err(s, a1->loc, "sys::coCreate: entry function '%s' cannot be generic "
                                             "(the thread entry has no type arguments at run time)", fname);
                    } else if (nok > 1 || nmatch > 1) {
                        sema_err(s, a1->loc, "sys::coCreate: entry function '%s' must be unique", fname);
                    } else {
                        sema_add_ref_name(s, fname, a1->loc, entry->base.loc, entry->base.src_file, "function");
                        sema_add_call(s, fname, entry->base.loc, entry->base.src_file, "function", fn->loc);
                    }
                }
                struct mc_type *at = check_expr(s, a2);
                if (at && !thread_class_or_iface_elem_ok(s, at))
                    sema_err(s, a2->loc, "sys::coCreate: the second argument must be a class/interface value, got '%s'", type_str(at));
                if (a3) {
                    struct mc_type *st2 = check_expr(s, a3);
                    if (!st2 || !(st2->tkind == MT_PRIMARY && st2->name && is_integer_name(st2->name)))
                        sema_err(s, a3->loc, "sys::coCreate: stackSize must be an integer");
                }
                return mk_primary("usize");
            }
            if (strcmp(nm->name, "coResume") == 0) {
                bt->symname = (char *)"__co_resume";
                if (!a1 || a1->next) {
                    sema_err(s, fn->loc, "sys::coResume expects 1 argument (handle)");
                    for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
                    return mk_primary("s32");
                }
                check_expr(s, a1);
                return mk_primary("s32");
            }
            if (strcmp(nm->name, "coYield") == 0) {
                bt->symname = (char *)"__co_yield";
                if (a1) { sema_err(s, fn->loc, "sys::coYield takes no arguments"); check_expr(s, a1); }
                return mk_primary("s32");
            }
            bt->symname = (char *)"__co_free";
            if (!a1 || a1->next) {
                sema_err(s, fn->loc, "sys::coFree expects 1 argument (handle)");
                for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
                return mk_primary("void");
            }
            check_expr(s, a1);
            return mk_primary("void");
        }

        /* futex：标准库 Condvar 的阻塞原语
         * sys::futexWait(ptr, expected) / sys::futexWake(ptr, n)，ptr 指向整数，返回 s32 */
        if (strcmp(qns, "sys") == 0 && nm->name &&
            (strcmp(nm->name, "futexWait") == 0 || strcmp(nm->name, "futexWake") == 0 ||
             strcmp(nm->name, "futexWaitTimeout") == 0)) {
            int is_wait = strcmp(nm->name, "futexWake") != 0;
            int timed = strcmp(nm->name, "futexWaitTimeout") == 0;
            struct mc_node *a1 = c->args, *a2 = a1 ? a1->next : NULL;
            struct mc_node *a3 = a2 ? a2->next : NULL;
            if (!a1 || !a2 || (timed ? (!a3 || a3->next != NULL) : (a2->next != NULL))) {
                sema_err(s, fn->loc, "sys::%s expects exactly %d arguments", nm->name, timed ? 3 : 2);
                for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
                return mk_primary("s32");
            }
            struct mc_type *pt = check_expr(s, a1);
            int ok = pt && (pt->tkind == MT_PTR || pt->tkind == MT_REF);
            if (ok && pt->elem) {
                const struct mc_type *et = pt->elem;
                ok = et->tkind == MT_PRIMARY && et->name && is_integer_name(et->name);
            }
            if (!ok)
                sema_err(s, a1->loc, "sys::%s first argument must be a pointer to an integer", nm->name);
            struct mc_type *vt = check_expr(s, a2);
            if (!vt || !(vt->tkind == MT_PRIMARY && vt->name && is_integer_name(vt->name)))
                sema_err(s, a2->loc, "sys::%s second argument must be an integer", nm->name);
            if (timed) {
                struct mc_type *mt = check_expr(s, a3);
                if (!mt || !(mt->tkind == MT_PRIMARY && mt->name && is_integer_name(mt->name)))
                    sema_err(s, a3->loc, "sys::futexWaitTimeout third argument must be an integer (milliseconds)");
            }
            struct mc_member *bf = (struct mc_member *)calloc(1, sizeof *bf);
            bf->base.kind = MCN_METHOD;
            bf->name = (char *)nm->name;
            bf->symname = (char *)(timed ? "__sys_futex_wait_timeout"
                                          : (is_wait ? "__sys_futex_wait" : "__sys_futex_wake"));
            c->resolved_decl = (struct mc_node *)bf;
            return mk_primary("s32");
        }
        if (strcmp(qns, "sys") == 0 && nm->name && strncmp(nm->name, "atomic", 6) == 0) {
            const char *an2 = nm->name + 6;          /* `atomic` 之后的后缀 */
            int nargs = 0;
            struct mc_node *a1 = NULL;
            for (struct mc_node *a = c->args; a; a = a->next) {
                if (++nargs == 1) a1 = a;
            }
            /* 后缀转小写后比较：`sys::atomicAdd` 与 `sys::atomicadd` 等价
             * （标准库/文档统一用驼峰，但容忍全小写写法） */
            char opname[32];
            {
                size_t oi = 0;
                for (; an2[oi] && oi + 1 < sizeof opname; oi++)
                    opname[oi] = (char)((an2[oi] >= 'A' && an2[oi] <= 'Z') ? an2[oi] - 'A' + 'a' : an2[oi]);
                opname[oi] = '\0';
            }
            const char *sym2 = NULL;
            const char *rname2 = "s32";
            int want_min = 0, want_max = 0;
            if (strcmp(opname, "add") == 0) { sym2 = "__sys_atomic_add"; want_min = 2; want_max = 2; rname2 = "s64"; }
            else if (strcmp(opname, "sub") == 0) { sym2 = "__sys_atomic_sub"; want_min = 2; want_max = 2; rname2 = "s64"; }
            else if (strcmp(opname, "and") == 0) { sym2 = "__sys_atomic_and"; want_min = 2; want_max = 2; rname2 = "s64"; }
            else if (strcmp(opname, "or") == 0) { sym2 = "__sys_atomic_or"; want_min = 2; want_max = 2; rname2 = "s64"; }
            else if (strcmp(opname, "xor") == 0) { sym2 = "__sys_atomic_xor"; want_min = 2; want_max = 2; rname2 = "s64"; }
            else if (strcmp(opname, "xchg") == 0) { sym2 = "__sys_atomic_xchg"; want_min = 2; want_max = 2; rname2 = "s64"; }
            else if (strcmp(opname, "cas") == 0) { sym2 = "__sys_atomic_cas"; want_min = 3; want_max = 3; rname2 = "bool"; }
            else if (strcmp(opname, "load") == 0) { sym2 = "__sys_atomic_load"; want_min = 1; want_max = 1; rname2 = "s64"; }
            else if (strcmp(opname, "store") == 0) { sym2 = "__sys_atomic_store"; want_min = 2; want_max = 2; rname2 = "void"; }
            else if (strcmp(opname, "fence") == 0) { sym2 = "__sys_atomic_fence"; want_min = 0; want_max = 0; rname2 = "void"; }
            else {
                sema_err(s, fn->loc, "unknown atomic operation 'sys::%s'", nm->name);
                return mk_primary("void");
            }
            if (nargs < want_min || nargs > want_max) {
                sema_err(s, fn->loc, "sys::%s expects %s argument(s), got %d",
                         nm->name, want_min == want_max ? (want_min == 1 ? "exactly 1" :
                          (want_min == 0 ? "no" : (want_min == 3 ? "exactly 3" : "exactly 2"))) : "2 or 3",
                         nargs);
                return mk_primary(rname2);
            }
            if (a1) {
                struct mc_type *pt = check_expr(s, a1);
                int ok = pt && (pt->tkind == MT_PTR || pt->tkind == MT_REF);
                if (ok && pt->elem) {
                    const struct mc_type *et = pt->elem;
                    ok = et->tkind == MT_PRIMARY && et->name && is_integer_name(et->name);
                }
                if (!ok)
                    sema_err(s, a1->loc, "sys::%s first argument must be a pointer to an integer", nm->name);
            }
            for (struct mc_node *a = (a1 ? a1->next : NULL); a; a = a->next) {
                struct mc_type *at = check_expr(s, a);
                if (!at || !(at->tkind == MT_PRIMARY && at->name && is_integer_name(at->name)))
                    sema_err(s, a->loc, "sys::%s arguments after the pointer must be integers", nm->name);
            }
            struct mc_member *bi2 = (struct mc_member *)calloc(1, sizeof *bi2);
            bi2->base.kind = MCN_METHOD;
            bi2->name = (char *)nm->name;
            bi2->symname = (char *)sym2;
            c->resolved_decl = (struct mc_node *)bi2;
            if (strcmp(rname2, "void") == 0) return mk_primary("void");
            return mk_primary(rname2);
        }
        /* `sys::invoke(nr, a1, a2, a3, a4, a5, a6)`：直接发起一次 Tenon 系统调用
         *
         * 这是平台库（mortise.tenon.*）访问内核的**唯一**通道：Tenon 的系统调用号与 ABI
         * 固定在 user/syscall.h（nr=rax、a1..a6=rdi/rsi/rdx/r10/r8/r9、返回 rax），
         * 而语言层不提供 syscall 声明语法（规范 §8 未定）；内建原语让
         * 平台库把编号表 + 参数类型包装成有名字的函数，应用层不接触系统号
         *
         * 返回 u64（内核原始返回值）；调用方按各系统调用的约定解释（-1 = 失败等）
         * nr 与 6 个参数都按整数处理（整数/指针/枚举都行 —— 指针要传地址时直接传它） */
        if (strcmp(qns, "sys") == 0 && nm->name && strcmp(nm->name, "invoke") == 0) {
            struct mc_node *args[7] = {NULL, NULL, NULL, NULL, NULL, NULL, NULL};
            int an = 0;
            for (struct mc_node *a = c->args; a; a = a->next) {
                if (an < 7) args[an] = a;
                an++;
            }
            if (an != 7) {
                sema_err(s, fn->loc, "sys::invoke expects exactly 7 arguments: (nr, a1, a2, a3, a4, a5, a6)");
                return mk_primary("u64");
            }
            const char *argnames[7] = {"nr", "a1", "a2", "a3", "a4", "a5", "a6"};
            for (int k = 0; k < 7; k++) {
                struct mc_type *at = check_expr(s, args[k]);
                int ok = at && (at->tkind == MT_PTR || at->tkind == MT_REF || at->tkind == MT_ARRAY ||
                                (at->tkind == MT_PRIMARY && (is_integer_name(at->name) ||
                                 (at->name && strcmp(at->name, "null") == 0))));
                if (!ok)
                    sema_err(s, args[k]->loc, "sys::invoke %s must be an integer or a pointer", argnames[k]);
            }
            struct mc_member *biv = (struct mc_member *)calloc(1, sizeof *biv);
            biv->base.kind = MCN_METHOD;
            biv->name = (char *)nm->name;
            biv->symname = (char *)"__sys_invoke";
            c->resolved_decl = (struct mc_node *)biv;
            return mk_primary("u64");
        }

        /* `memory::realloc(ptr, size)`：返回同类型裸指针；size 0 = 释放并返回 null */
        if (strcmp(qns, "memory") == 0 && nm->name && strcmp(nm->name, "realloc") == 0) {
            struct mc_node *a1 = c->args;
            struct mc_node *a2 = a1 ? a1->next : NULL;
            if (!a1 || !a2 || a2->next) {
                sema_err(s, fn->loc, "memory::realloc expects exactly 2 arguments: (ptr, size)");
                return mk_primary("void");
            }
            struct mc_type *pt = check_expr(s, a1);
            if (!pt || !(pt->tkind == MT_PTR || pt->tkind == MT_REF || pt->tkind == MT_ARRAY ||
                         (pt->tkind == MT_PRIMARY && pt->name && strcmp(pt->name, "null") == 0))) {
                sema_err(s, a1->loc, "memory::realloc expects a pointer as first argument");
            }
            struct mc_type *nt = check_expr(s, a2);
            if (!nt || !(nt->tkind == MT_PRIMARY && is_integer_name(nt->name)))
                sema_err(s, a2->loc, "memory::realloc size must be an integer");
            struct mc_member *bi = (struct mc_member *)calloc(1, sizeof *bi);
            bi->base.kind = MCN_METHOD;
            bi->name = (char *)nm->name;
            bi->symname = (char *)"__realloc";
            c->resolved_decl = (struct mc_node *)bi;
            if (pt && (pt->tkind == MT_PTR || pt->tkind == MT_REF)) return pt;
            if (pt && pt->tkind == MT_ARRAY) return mk_ptr(pt->elem);
            return mk_ptr(NULL);
        }
        /* `memory::ptr(addr)`：把整数地址转成裸指针
         *
         * 语言规范 §3.8 只允许「指针 → 整数」的显式转换，反方向没有通道
         * 而操作系统接口经常**返回地址**，非指针 —— 特别是 Tenon 的 SYS_SHM_MAP：
         * 共享内存映射成功后返回内核分配的虚拟地址（u64）；没有这条原语，
         * 平台库无法把映射结果变成可写的 u8 指针 / u32 指针，SHM 类接口（桌面像素缓冲、
         * 事件环）无法实现
         *
         * 语义：**零成本**（不生成任何指令，值原样使用）；类型安全由调用方负责 ——
         * 传进来的整数是有效、已映射、且与目标类型对齐的地址；用于「外部给的地址」，
         * 日常分配直接用 memory::alloc 的返回值 */
        if (strcmp(qns, "memory") == 0 && nm->name && strcmp(nm->name, "ptr") == 0) {
            struct mc_node *a1 = c->args;
            if (!a1 || a1->next) {
                sema_err(s, fn->loc, "memory::ptr expects exactly 1 argument (an address)");
                return mk_ptr(NULL);
            }
            struct mc_type *at = check_expr(s, a1);
            if (!at || !(at->tkind == MT_PRIMARY && is_integer_name(at->name)))
                sema_err(s, a1->loc, "memory::ptr address must be an integer");
            struct mc_member *bp = (struct mc_member *)calloc(1, sizeof *bp);
            bp->base.kind = MCN_METHOD;
            bp->name = (char *)nm->name;
            bp->symname = (char *)"__mem_ptr";
            c->resolved_decl = (struct mc_node *)bp;
            return mk_ptr(NULL);
        }

        if (strcmp(qns, "memory") == 0 && nm->name &&
            (strcmp(nm->name, "alloc") == 0 || strcmp(nm->name, "free") == 0)) {
            int is_alloc = strcmp(nm->name, "alloc") == 0;
            struct mc_node *a1 = c->args;
            if (!a1 || a1->next) {
                sema_err(s, fn->loc, "memory::%s expects exactly 1 argument", nm->name);
                return mk_primary("void");
            }
            struct mc_type *at = check_expr(s, a1);
            if (is_alloc) {
                if (!at || !(at->tkind == MT_PRIMARY && is_integer_name(at->name)))
                    sema_err(s, a1->loc, "memory::alloc size must be an integer");
            } else if (!at ||
                       !(at->tkind == MT_PTR || at->tkind == MT_REF || at->tkind == MT_ARRAY ||
                         (at->tkind == MT_PRIMARY && at->name && strcmp(at->name, "null") == 0))) {
                sema_err(s, a1->loc, "memory::free expects a pointer (raw pointer / reference / array)");
            }
            struct mc_member *bi = (struct mc_member *)calloc(1, sizeof *bi);
            bi->base.kind = MCN_METHOD;
            bi->name = (char *)nm->name;
            bi->symname = is_alloc ? "__alloc" : "__free";
            c->resolved_decl = (struct mc_node *)bi;
            return is_alloc ? mk_ptr(NULL) : mk_primary("void");
        }
        /* 限定调用 ns::f(...) —— 该命名空间内同名全部重载一起进候选 */
        struct func_cands fc;
        int nv = 0;
        memset(&fc, 0, sizeof fc);
        collect_func_cands_qual(s, qns, nm->name, &nv, &fc);
        if (fc.ambiguous) {
            sema_err(s, fn->loc, "ambiguous namespace member '%s::%s' (matches several imported packages)",
                     qns, nm->name);
            return NULL;
        }
        struct mc_sym *sym = fc.n > 0 ? fc.syms[0] : NULL;
        if (!sym) {
            /* `C::m()` / `ns::C::m()`：类名上的静态方法调用（v1 不继承）
             * `::` 路径按命名空间解析，忽略局部值遮蔽；先于「不可见/未定义命名空间成员」判定 */
            struct mc_sym *cls_sym = NULL;
            struct mc_class *kref = class_ref_of_expr(s, nm->obj, 1, &cls_sym);
            if (kref && kref->ckind != MCK_ENUM)
                return check_static_call(s, kref, cls_sym, c, nm->name, nm->name_loc,
                                         nm->obj ? nm->obj->loc : fn->loc);
            if (nv) sema_err(s, fn->loc, "namespace member '%s::%s' is not accessible from this file%s",
                             qns, nm->name, vis_hint(s, nm->name));
            else
                sema_err(s, fn->loc, "undefined namespace member '%s::%s' "
                                     "(namespace '%s' must be this file's namespace or imported)",
                         qns, nm->name, qns);
            return NULL;
        }
        if (!sym->ns) { sema_err(s, fn->loc, "'%s' has no namespace", qns); return NULL; }
        if (func_cands_all_builtin_asm(&fc))
            return check_asm_builtin_call(s, c, &fc, nm->name, fn->loc);
        if (sym->kind == SYM_CLASS) {
            /* ns::C(args) 构造调用：与 MCN_IDENT 的 C(args) 同一解析 */
            if (c->type_args) {
                sema_err(s, fn->loc, "class '%s::%s' does not take explicit type arguments in a call "
                                     "(write '%s::%s<...>(...)' or 'new %s::%s<...>(...)')",
                         qns, nm->name, qns, nm->name, qns, nm->name);
                return NULL;
            }
            struct mc_class *cc = (struct mc_class *)sym->node;
            struct call_choice ch;
            int ok = resolve_ctor_call(s, cc, c->args, fn->loc, NULL, NULL, 0, &ch);
            if (!ok) {
                if (!ch.args_evaluated)
                    for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
            } else if (ch.multi) {
                check_call_args_impl(s, ch.params, c->args, fn->loc, NULL, NULL, ch.pre, ch.npre);
            } else if (ch.params || c->args) {
                check_call_args(s, ch.params, c->args, fn->loc, NULL, NULL);
            }
            c->resolved_member = ch.member;
            c->resolved_owner = cc;
            c->resolved_decl = sym->node;
            sema_add_ref_name(s, nm->name, fn->loc, cc->base.loc, cc->base.src_file, "class");
            struct mc_type *rt2 = mk_primary(nm->name);
            rt2->resolved = cc;
            return rt2;
        }
        return resolve_func_cands(s, &fc, c->args, fn->loc, nm->name, nm->name, fn->loc, c);
    } else if (fn->kind == MCN_SUPER) {
        /* `super(args)`：子类构造器调用父类构造器（规范 7.10）；**只允许出现在构造器里** ——
         * 只查「在类里 / 有父类」时，方法体里的 `super()` 静默通过
         * （`Sub.m()` 里调用会重跑一遍父类构造器，语义上无意义且易掩盖错误） */
        if (c->type_args) {
            sema_err(s, fn->loc, "constructor call does not take explicit type arguments "
                                 "(remove the type arguments)");
            return NULL;
        }
        if (!s->cur_class) { sema_err(s, fn->loc, "'super(...)' used outside a class"); return NULL; }
        if (s->in_static) {
            sema_err(s, fn->loc, "'super(...)' is not available in a static method");
            return NULL;
        }
        if (!s->in_ctor)
            sema_err(s, fn->loc, "'super(...)' is only allowed in a constructor (规范 7.10)");

        if (!s->cur_class->parent) {
            if (!s->cur_class->parent_resolved)
                sema_err(s, fn->loc, "class '%s' has no base class for 'super(...)'", s->cur_class->name);
            return NULL;
        }
        struct mc_class *pc = class_parent_view(s, s->cur_class);
        /* 父类未知时 `check_class` 已报「unknown base class」⇒ 这里不再重复一条 */
        if (!pc) return NULL;
        /* 构造器同样受成员级访问修饰符约束（规范 6.2）：走构造器解析器（外部基类同一判定）
         * 显式 super(args) 无匹配 → no constructor of class 'B' matches arguments (...) */
        struct call_choice ch;
        int ok = resolve_ctor_call(s, pc, c->args, fn->loc, NULL, NULL, 1, &ch);
        if (!ok) {
            if (!ch.args_evaluated)
                for (struct mc_node *a = c->args; a; a = a->next) check_expr(s, a);
            return mk_primary("void");
        }
        c->resolved_member = ch.member;
        c->resolved_owner = pc;
        if (ch.multi) {
            check_call_args_impl(s, ch.params, c->args, fn->loc, NULL, NULL, ch.pre, ch.npre);
        } else if (ch.params || c->args) {
            check_call_args(s, ch.params, c->args, fn->loc, NULL, NULL);
        }
        return mk_primary("void");
    } else {
        sema_err(s, fn->loc, "invalid callee");
        return NULL;
    }
    check_call_args(s, params, c->args, fn->loc, gparams, gargs);
    return ret;
}

/* ---------- 表达式类型检查 ---------- */
static struct mc_type *check_expr(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return NULL;
    if (s->depth >= MC_SEMA_MAX_DEPTH) {
        sema_err(s, n->loc, "expression nesting too deep (limit %d)", MC_SEMA_MAX_DEPTH);
        return NULL;
    }
    s->depth++;
    struct mc_type *r = check_expr_inner(s, n);
    s->depth--;
    if (type_any_volatile(r)) s->uses_volatile = 1;
    return r;
}

static struct mc_type *check_expr_inner(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return NULL;
    switch (n->kind) {
        case MCN_INT_LIT:   return mk_primary("s32");
        case MCN_FLOAT_LIT: return mk_primary("f64");
        case MCN_CHAR_LIT:  return mk_primary("char");
        case MCN_STRING_LIT: return mk_array(mk_primary("char"));
        case MCN_BOOL_LIT:  return mk_primary("bool");
        case MCN_NULL_LIT:  return mk_primary("null");
        case MCN_THIS: {
            if (!s->cur_class) { sema_err(s, n->loc, "'this' used outside a class"); return NULL; }
            if (s->in_static) {
                sema_err(s, n->loc, "'this' is not available in a static method "
                                    "(access an instance through an object)");
                return NULL;
            }
            /* 泛型类的实例上下文：this 的类型按**源码类型名 + 具体实参**给
             * （成员查找用 resolved 的实例上下文，类型比较/诊断读作 Box<s32>） */
            if (s->cur_class->inst_of) {
                struct mc_type *vt = mk_primary(s->cur_class->inst_of->name);
                if (s->cur_class->inst_args) {
                    struct mc_generics *vg = (struct mc_generics *)calloc(1, sizeof *vg);
                    if (vg) {
                        vg->base.kind = MCN_TYPE;
                        vg->params = s->cur_class->inst_args;
                        vt->generics = vg;
                    }
                }
                vt->resolved = s->cur_class;
                return vt;
            }
            struct mc_type *tt = mk_primary(s->cur_class->name);
            /* 带上类身份：显式转换 `(s32)this` 要按「类值 → 标量」走用户 transform 校验
             * （没有 resolved 时下游把 this 当普通标量名，转换检查与 used 标记都被跳过）
             * 与 `super` 的处理保持一致 */
            tt->resolved = s->cur_class;
            return tt;
        }
        case MCN_SUPER: {
            if (!s->cur_class) { sema_err(s, n->loc, "'super' used outside a class"); return NULL; }
            if (s->in_static) {
                sema_err(s, n->loc, "'super' is not available in a static method");
                return NULL;
            }
            /* `super.member`：类型带**父类身份**（`parent_resolved`）；下游按源码名查找，
             * 同名类存在时会取到无关的另一个类（H6） */
            struct mc_class *pc = class_parent_view(s, s->cur_class);
            struct mc_type *st = mk_primary(pc ? pc->name
                                               : (s->cur_class->parent ? s->cur_class->parent
                                                                       : s->cur_class->name));
            st->resolved = pc;
            return st;
        }
        case MCN_IDENT: {
            struct mc_ident *id = (struct mc_ident *)n;
            s->ambiguous = 0;
            struct mc_sym *sym = find_sym(s->cur, id->name);
            if (!sym && s->ambiguous) {
                sema_err(s, n->loc, "ambiguous name '%s' (imported from more than one namespace)", id->name);
                return NULL;
            }
            /* 规范 3.4.4：步骤 1「类成员（`this` / **裸字段名**）」**先于**步骤 2/3（本 namespace 成员 /
             * 本文件 import）；命中**来自全局作用域**（`s->global`：本 namespace 成员 / import / 文件
             * 局部声明），而当前类有**同名**字段 ⇒ 字段优先；字段 `f` 与导入的函数 `f`
             * 撞名时，裸 `f` 会静默取到**函数地址**（exit 224）而非字段的 5
             * 局部变量 / 形参优先 —— 它们位于块作用域，命中**不代表**全局符号（见下方 from_global） */
            int from_global = (s->global && sym && find_sym(s->global, id->name) == sym);
            if (!sym || from_global) {
                /* 规范 7.11：类成员体内可直接用**字段名**（`text` 即 `this.text`）——
                 * 标记 `bare_field`，codegen 按 `this.<字段>` 取值；赋值/移动/取址仍要求显式 `this.`
                 * 静态方法无 this：裸字段名不解析为实例字段，按普通作用域继续找顶层 / 全局 */
                if (s->cur_class && !s->in_static) {
                    int hid = 0;
                    struct mc_node *fm = find_class_member(s, s->cur_class, id->name, &hid);
                    if (fm && fm->kind == MCN_FIELD) {
                        struct mc_type *ft = cls_member_type(fm);
                        if (ft) {
                            id->bare_field = 1;
                            ((struct mc_member *)fm)->used = 1;
                            resolve_type(s, ft);
                            return ft;
                        }
                    }
                }
                if (!sym) {
                    if (s->in_static && s->cur_class) {
                        int hid = 0;
                        struct mc_node *fm = find_class_member(s, s->cur_class, id->name, &hid);
                        if (fm && fm->kind == MCN_FIELD) {
                            sema_err(s, n->loc, "instance field '%s' of class '%s' is not available in a "
                                                "static method; access it through an object",
                                     id->name, s->cur_class->name ? s->cur_class->name : "?");
                            return NULL;
                        }
                    }
                    if (vis_hidden(s, id->name))
                        sema_err(s, n->loc, "identifier '%s' is not visible in this file%s",
                                 id->name, vis_hint(s, id->name));
                    else
                        sema_err(s, n->loc, "undefined identifier '%s'%s", id->name, name_hint(s, id->name));
                    return NULL;
                }
            }
            if (sym->kind == SYM_VAR || sym->kind == SYM_FUNC) {
                check_read(s, n);
                if (sym->node && sym->node->kind == MCN_GLOBAL) id->resolved_global = sym->node;
                return type_read_value(sym->type);
            }
            sema_err(s, n->loc, "'%s' is not a value", id->name);
            return NULL;
        }
        case MCN_BINARY: {
            struct mc_binary *b = (struct mc_binary *)n;
            struct mc_type *l = check_expr(s, b->l);
            struct mc_type *r = check_expr(s, b->r);
            if (!l || !r) return NULL;
            switch (b->op) {
                case OP_AND: case OP_OR:
                    /* 文档 03-…3.5.3：`&&` `||` 的**操作数须为 `bool`**（与
                     * `if`/`while`/`for`/`?:` 条件的严格检查一致）；只返回 bool、不查操作数时
                     * `1 && true` 静默按 C 式真值求值（编译通过且运行期 exit 7） */
                    if (!is_bool_type(l)) sema_err(s, b->l->loc, "logical operand must be bool");
                    if (!is_bool_type(r)) sema_err(s, b->r->loc, "logical operand must be bool");
                    return mk_primary("bool");
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
                    /* --warnings：常量超出另一操作数类型范围 ⇒ 比较结果恒真/恒假
                     * （`u8 b; b == 300`、`s8 c; c < -200` 之类几乎总是笔误） */
                    if (g_warnings) {
                        long long lit = 0, lo = 0, hi = 0;
                        const struct mc_type *tint = NULL;
                        int lit_left = 0;
                        if (const_int_value(b->r, &lit) && l->tkind == MT_PRIMARY && l->name &&
                            int_type_bounds(l->name, &lo, &hi)) {
                            tint = l;
                        } else if (const_int_value(b->l, &lit) && r->tkind == MT_PRIMARY && r->name &&
                                   int_type_bounds(r->name, &lo, &hi)) {
                            tint = r;
                            lit_left = 1;
                        }
                        if (tint && (lit < lo || lit > hi)) {
                            /* 恒真/恒假判定（`lit` 与范围的关系 + 比较方向） */
                            int always_true = -1;   /* -1 = 恒假，1 = 恒真，0 = 不确定（不告警） */
                            int lit_high = lit > hi;
                            if (b->op == OP_EQ) always_true = 0;
                            else if (b->op == OP_NEQ) always_true = 1;
                            else if (b->op == OP_LT || b->op == OP_LE)
                                always_true = lit_left ? !lit_high : lit_high;
                            else if (b->op == OP_GT || b->op == OP_GE)
                                always_true = lit_left ? lit_high : !lit_high;
                            if (always_true >= 0)
                                sema_warn(s, n->loc,
                                          "comparison is always %s: constant %lld is outside the range of '%s'",
                                          always_true ? "true" : "false", lit, tint->name);
                        }
                    }
                    return mk_primary("bool");   /* 比较：混合有符号/无符号按 C 语义（文档 675 行） */
                default: break;
            }
            /* 裸指针算术（规范 3.3 C 语义）：`p ± n` / `n + p` → 同型指针（码生按元素宽度缩放）
             * `p - q` → 元素个数差（ssize） */
            {
                /* 数组参与指针算术即「退化为元素首地址」（C 语义） */
                int lp = l->tkind == MT_PTR || l->tkind == MT_ARRAY;
                int rp = r->tkind == MT_PTR || r->tkind == MT_ARRAY;
                if (lp && rp) {
                    if (b->op == OP_MINUS) return mk_primary("ssize");
                    sema_err(s, n->loc, "invalid pointer operands");
                    return NULL;
                }
                if (lp && (b->op == OP_PLUS || b->op == OP_MINUS)) {
                    if (!is_numeric_type(r)) { sema_err(s, n->loc, "pointer arithmetic requires an integer operand"); return NULL; }
                    return l->elem ? mk_ptr(l->elem) : l;
                }
                if (rp && b->op == OP_PLUS) {
                    if (!is_numeric_type(l)) { sema_err(s, n->loc, "pointer arithmetic requires an integer operand"); return NULL; }
                    return r->elem ? mk_ptr(r->elem) : r;
                }
            }
            /* 文档 03-…3.5.3 line 677/679：`&` `|` `^` `<<` `>>` 的操作数**须为整数类型**
             * 按「numeric」放行时浮点被静默接受，码生随后对浮点发整数指令 ⇒ 垃圾值
             * （`f64 x = 1.5; s32 y = 2; x & y` ⇒ exit 2、`x << 2` ⇒ exit 2、`~x` ⇒ exit 127）
             * 非数值操作数（bool / 类实例）仍走下面那句既有诊断 "requires numeric operands"，行为不变 */
            if (b->op == OP_AMP || b->op == OP_PIPE || b->op == OP_CARET
                || b->op == OP_SHL || b->op == OP_SHR) {
                if (is_numeric_type(l) && is_numeric_type(r)
                    && (is_float_type(l) || is_float_type(r))) {
                    sema_err(s, n->loc, "bitwise/shift operator requires integer operands, got '%s' and '%s'",
                             type_str(l), type_str(r));
                    return NULL;
                }
                /* 常量移位计数：负数或 ≥64 是未定义区（实现按 64 位求值），编译期拒绝 */
                if (b->op == OP_SHL || b->op == OP_SHR) {
                    long long rv = 0;
                    if (const_int_value(b->r, &rv)) {
                        if (rv < 0)
                            sema_err(s, b->r->loc, "shift count is negative (%lld)", rv);
                        else if (rv >= 64)
                            sema_err(s, b->r->loc, "shift count %lld out of range (0..63)", rv);
                    }
                }
            }
            /* 整数除/模的常量零：运行期会触发 SIGFPE（浮点除零得 inf，不报）
             * 以及 INT_MIN / -1（x86 idiv 同样陷阱） */
            if ((b->op == OP_SLASH || b->op == OP_PERCENT) &&
                is_numeric_type(l) && is_numeric_type(r) &&
                !is_float_type(l) && !is_float_type(r)) {
                long long rv = 0, lv = 0;
                if (const_int_value(b->r, &rv) && rv == 0)
                    sema_err(s, b->r->loc, "division by zero");
                if (const_int_value(b->r, &rv) && const_int_value(b->l, &lv) && rv == -1 &&
                    lv == (-2147483647LL - 1))
                    sema_err(s, n->loc, "integer division overflow (32-bit MIN / -1)");
            }
            /* --warnings：常量表达式算术溢出（`2147483647 + 1`、`2000000000 * 2`）
             * 位宽按操作数实际取值判定：两边都能放进 s32 ⇒ 32 位算术（码生同款）；64 位 */
            if (g_warnings && is_numeric_type(l) && is_numeric_type(r) &&
                !is_float_type(l) && !is_float_type(r) &&
                (b->op == OP_PLUS || b->op == OP_MINUS || b->op == OP_STAR)) {
                long long lv = 0, rv = 0, res = 0;
                if (const_fold_int_expr(b->l, &lv) && const_fold_int_expr(b->r, &rv)) {
                    int wide = lv < -2147483648LL || lv > 2147483647LL ||
                               rv < -2147483648LL || rv > 2147483647LL;
                    int overflow = 0;
                    if (wide) {
                        if (b->op == OP_PLUS) overflow = __builtin_add_overflow(lv, rv, &res);
                        else if (b->op == OP_MINUS) overflow = __builtin_sub_overflow(lv, rv, &res);
                        else overflow = __builtin_mul_overflow(lv, rv, &res);
                        if (!overflow) {
                            /* 有符号/无符号 64 位都放不下时也按 64 位溢出处理（值域按有符号判定） */
                        }
                        if (overflow)
                            sema_warn(s, n->loc, "integer overflow in constant expression of type 's64'");
                    } else {
                        if (b->op == OP_PLUS) res = lv + rv;
                        else if (b->op == OP_MINUS) res = lv - rv;
                        else res = lv * rv;
                        if (res < -2147483648LL || res > 2147483647LL)
                            sema_warn(s, n->loc, "integer overflow in constant expression of type 's32'");
                    }
                }
            }
            if (is_numeric_type(l) && is_numeric_type(r))
                return (is_float_type(l) || is_float_type(r)) ? mk_primary("f64") : mk_primary("s32");
            sema_err(s, n->loc, "binary operator requires numeric operands");
            return NULL;
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            struct mc_type *t = check_expr(s, u->operand);
            if (!t) return NULL;
            if (u->op == OP_NOT) {
                /* 文档 03-…3.5.3：`!` 的操作数须为 `bool`（同 `&&` `||`）
                 * 按 numeric 放行时 `!1` 静默按 C 式真值求值 ✗ */
                if (!is_bool_type(t)) sema_err(s, u->operand->loc, "logical operand must be bool");
                return mk_primary("bool");
            }
            if (u->op == OP_AMP) {
                /* 裸字段名只用于读取：`&n` 会取到字段的**值**当地址（生成的代码会段错误） */
                if (u->operand->kind == MCN_IDENT && ((struct mc_ident *)u->operand)->bare_field) {
                    sema_err(s, n->loc, "taking the address of a field requires 'this.%s'",
                             ((struct mc_ident *)u->operand)->name);
                    return NULL;
                }
                /* 规范第 3.3 节：`&x` 对**普通类型（类实例）**是 Rust 借用 → `T&`
                 * 对**基础类型/指针/数组**是 C 取地址 → `T*`（一律产生 `T&` 时，
                 * `s32* p = &x;` 报类型不匹配，裸指针语法不可用） */
                struct mc_type *bt = ref_target(t);
                if (bt && bt->tkind == MT_PRIMARY && is_managed_class_type(s, bt)) {
                    struct mc_type *rt = mk_ref(bt);
                    if (type_any_readonly(t)) rt->is_readonly = 1;
                    if (type_any_volatile(t)) rt->is_volatile = 1;
                    return rt;
                }
                return mk_ptr(bt);
            }
            if (u->op == OP_STAR) {
                /* 裸指针/引用解引用：`*p` 的类型是被指向类型 */
                struct mc_type *bt = ref_target(t);
                if (bt && (bt->tkind == MT_PTR || bt->tkind == MT_REF)) {
                    struct mc_type *et = bt->elem;
                    int ro = type_any_readonly(t) || type_any_readonly(et);
                    int vol = type_any_volatile(t) || type_any_volatile(et);
                    if (ro || vol) return type_read_value(type_qual_view_force(et, ro, vol));
                    return type_read_value(et);
                }
                sema_err(s, n->loc, "cannot dereference non-pointer type '%s'", type_str(bt));
                return NULL;
            }
            if (u->op == OP_INC || u->op == OP_DEC) {
                /* 自增/自减需要可取地址的数值左值 */
                check_lvalue(s, u->operand);
                if (!is_numeric_type(t) && !(t->tkind == MT_PRIMARY && t->name && strcmp(t->name, "bool") == 0))
                    sema_err(s, n->loc, "cannot apply '%s' to non-numeric type '%s'",
                             u->op == OP_INC ? "++" : "--", type_str(t));
                return t;
            }
            if (u->op == OP_TILDE) {
                /* 文档 line 678：`~` 的操作数须为**整数类型**（与 `&` `|` `^` `<<` `>>` 同规）
                 * 只查 numeric 时 `~1.5` 通过并编成整数指令 ⇒ exit 127 */
                if (!is_numeric_type(t))
                    sema_err(s, n->loc, "cannot apply '~' to non-numeric type '%s'", type_str(t));
                else if (is_float_type(t))
                    sema_err(s, n->loc, "cannot apply '~' to floating-point type '%s' (requires an integer)",
                             type_str(t));
            }
            /* 一元 `-`/`+` 同样要求数值操作数；没有这条检查时：`-b`（b 是类实例）不仅通过
             * `--check` 的数值性判断，还一路编成 ELF —— 静默错码；`~`、`++`/`--` 都有这条检查 */
            if (u->op == OP_MINUS || u->op == OP_PLUS) {
                if (!is_numeric_type(t))
                    sema_err(s, n->loc, "cannot apply '%s' to non-numeric type '%s'",
                             u->op == OP_MINUS ? "-" : "+", type_str(t));
                return t;
            }
            return t;
        }
        case MCN_POSTFIX: {
            /* 后缀 `x++` 是写操作：同样要过左值检查（final / 借用中 / 不可赋值） */
            struct mc_unary *u = (struct mc_unary *)n;
            struct mc_type *t = check_expr(s, u->operand);
            check_lvalue(s, u->operand);
            return t;
        }
        case MCN_ASSIGN: {
            struct mc_assign *a = (struct mc_assign *)n;
            /* `--warnings`：自赋值（`x = x;` / `this.f = this.f;`）无效果，几乎总是笔误
             * 只认**语法完全相同**的简单位置，避免把 `a[i] = a[j]` 之类误报 */
            if (g_warnings && a->op == OP_ASSIGN && a->l->kind == a->r->kind) {
                if (a->l->kind == MCN_IDENT) {
                    const struct mc_ident *li = (const struct mc_ident *)a->l;
                    const struct mc_ident *ri = (const struct mc_ident *)a->r;
                    if (li->name && ri->name && strcmp(li->name, ri->name) == 0 &&
                        !li->ns_qual && !ri->ns_qual)
                        sema_warn(s, a->l->loc, "self-assignment of '%s' has no effect", li->name);
                } else if (a->l->kind == MCN_MEMBER) {
                    const struct mc_memberx *lm = (const struct mc_memberx *)a->l;
                    const struct mc_memberx *rm = (const struct mc_memberx *)a->r;
                    if (lm->name && rm->name && strcmp(lm->name, rm->name) == 0 &&
                        lm->obj && rm->obj && lm->obj->kind == MCN_THIS && rm->obj->kind == MCN_THIS)
                        sema_warn(s, a->l->loc, "self-assignment of 'this.%s' has no effect", lm->name);
                }
            }
            /* 通过引用直接赋值（`T& r; r = v;`）不支持：`T&` 在本实现里是「指向对象/数据」的
             * 非拥有别名，写它会就地覆盖被引用的对象（对类/枚举会破坏单例）
             * 给出针对性提示：普通数据用裸指针 `T*` + `*p = v`；类的成员直接写字段 */
            if (a->l->kind == MCN_IDENT) {
                struct mc_sym *ls0 = find_sym(s->cur, ((struct mc_ident *)a->l)->name);
                /* 把**未初始化**的引用变量首次赋值是「绑定引用」（合法，
                 * 既有回归 own_call_ret_own 就依赖 `Pt& keep; ... keep = &p;`）
                 * 只有对**已绑定**的引用赋值才是「通过引用赋值」 */
                if (ls0 && ls0->kind == SYM_VAR && ls0->type && ls0->type->tkind == MT_REF &&
                    ls0->state != VS_UNINIT)
                    sema_err(s, a->l->loc,
                             "cannot assign through reference '%s' (%s): use a pointer 'T*' and '*p = v' "
                             "for plain data, or assign a field of the referenced object",
                             ((struct mc_ident *)a->l)->name, type_str(ls0->type));
            }
            /* 通过 `final` 引用写其成员（规范 10.2：不可变借用只读） */
            if (a->l->kind == MCN_MEMBER) {
                struct mc_memberx *lm0 = (struct mc_memberx *)a->l;
                if (lm0->obj && lm0->obj->kind == MCN_IDENT) {
                    struct mc_sym *rs = find_sym(s->cur, ((struct mc_ident *)lm0->obj)->name);
                    if (rs && rs->kind == SYM_VAR && rs->is_final && rs->type && rs->type->tkind == MT_REF)
                        sema_err(s, a->l->loc, "cannot assign through 'final' reference '%s' (read-only borrow)",
                                 ((struct mc_ident *)lm0->obj)->name);
                }
            }
            /* `final` 字段只读（规范 3.7/7.6）：仅允许**声明类的构造器**里做初始化赋值 */
            if (a->l->kind == MCN_MEMBER) {
                struct mc_class *owner = NULL;
                struct mc_node *fnode = assign_target_field(s, (struct mc_memberx *)a->l, &owner);
                if (fnode && ((struct mc_member *)fnode)->is_final) {
                    struct mc_memberx *lm = (struct mc_memberx *)a->l;
                    int init_in_ctor = (owner == s->cur_class) && s->in_ctor &&
                                       lm->obj && lm->obj->kind == MCN_THIS;
                    if (!init_in_ctor)
                        sema_err(s, a->l->loc, "cannot assign to 'final' field '%s' (read-only; only its "
                                               "declaring class constructor may initialize it)", lm->name);
                }
            }
            struct mc_type *l = check_lvalue(s, a->l);
            struct mc_type *r = check_expr(s, a->r);
            if (!l || !r) return NULL;
            if (!type_compatible(s, l, r)) {
                /* 指针复合赋值：`p += n` / `p -= n` 未支持（裸指针算术只支持表达式
                 * 形式 `p + n`）；落到通用「cannot assign 's32' to 's32*'」
                 * 对用户是误导（看起来像类型写错）；这里给可操作写法 */
                if ((a->op == OP_ADD_ASSIGN || a->op == OP_SUB_ASSIGN) &&
                    l->tkind == MT_PTR && r->tkind == MT_PRIMARY && is_integer_name(r->name))
                    sema_err(s, n->loc,
                             "pointer compound assignment is not supported; write 'p = p %s n' "
                             "(or use 'p[i]')", a->op == OP_ADD_ASSIGN ? "+" : "-");
                else
                    sema_err(s, n->loc, "assignment type mismatch: cannot assign '%s' to '%s'",
                             type_str(r), type_str(l));
            } else if (a->op == OP_ASSIGN) {
                check_const_fits(s, l, a->r, "assignment");
            }
            /* 右侧为所有权类型的 place → 所有权移出；目标由「交出所有权」的来源赋值 */
            if (is_owning_type(s, r)) {
                int before = s->errors;
                move_place(s, a->r);
                if (s->errors > before) {
                    /* move_place 已报错（借用内容/已移动/未初始化）→ 不再重复报 */
                } else if (!expr_yields_ownership(s, a->r)) {
                    sema_err(s, a->r->loc,
                             "cannot assign borrowed content to an owning value: use a reference 'T&' instead");
                } else if (a->l->kind == MCN_IDENT) {
                    struct mc_sym *ls = find_sym(s->cur, ((struct mc_ident *)a->l)->name);
                    if (ls && ls->kind == SYM_VAR) {
                        ls->owns = 1;                       /* 重新赋值 = 重新取得所有权 */
                        if (ls->state == VS_UNINIT) ls->state = VS_ALIVE;
                    }
                }
            }
            /* 护栏：定长栈数组的存储在**当前栈帧**里，存进字段（或经字段逃逸）会悬空
             * 与既有的「禁止返回定长栈数组」「禁止堆数组临时量传数组形参」同属 3.3b 的护栏 */
            if (a->l->kind == MCN_MEMBER && mc_expr_is_stack_array(s->root, s->cur_body, a->r))
                sema_err(s, a->r->loc,
                         "fixed-size stack array cannot be stored in a field: it lives in the current stack frame "
                         "and would dangle; use a runtime length (new T[n]) instead");
            /* 数组变量赋值：`x = new T[...]` / 从拥有数组 move → 拥有其元素并接管块；赋视图来源 → 借用 */
            if (l && l->tkind == MT_ARRAY && a->l->kind == MCN_IDENT) {
                struct mc_sym *ls = find_sym(s->cur, ((struct mc_ident *)a->l)->name);
                note_array_ownership(s, ls && ls->kind == SYM_VAR ? ls : NULL, l, a->r);
            }
            /* 数组写进**字段**：码生置字段掩码并清源槽（块所有权移交字段）→ 源变量失效 */
            if (l && l->tkind == MT_ARRAY && a->l->kind == MCN_MEMBER && a->r->kind == MCN_IDENT)
                move_array_if_owned(s, a->r);
            /* 赋值目标被整体替换 ⇒ 右值求值/移动记账期间记录的**目标子树内**路径
             * 随之失效（典型：链表遍历 `cur = cur.next;` —— 右值移动 cur.next、
             * 随后 cur 指向新对象）；在 move_place 之后清；路径又登记回来 */
            {
                char lpath[256];
                if (place_path(a->l, lpath, sizeof lpath)) clear_moved_subtree(s, lpath);
            }
            return l;
        }
        case MCN_CALL: return check_call(s, (struct mc_call *)n);
        case MCN_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            /* `Color.Red` / `ns::Color.Red`：成员访问的对象为**枚举类名**，非值（规范 7.4） */
            {
                struct mc_class *ec2 = enum_prefix_class(s, m->obj);
                if (ec2) {
                    struct mc_enum_const *kc2 = find_enum_const_owner(s, ec2, m->name, NULL);
                    if (!kc2) {
                        sema_err(s, n->loc, "enum '%s' has no constant '%s'%s", ec2->name, m->name,
                                 enum_const_typo_hint(s, ec2, m->name));
                        return NULL;
                    }
                    kc2->used = 1;
                    for (struct mc_sym *y = s->global ? s->global->syms : NULL; y; y = y->next)
                        if (y->kind == SYM_CLASS && y->node == (const struct mc_node *)ec2) {
                            y->used = 1;
                            break;
                        }
                    sema_add_ref_name(s, m->name, m->name_loc, kc2->base.loc,
                                      ec2->base.src_file, "enumConstant");
                    return mk_primary(ec2->name);
                }
            }
            /* `C.m` / `ns::C.m`（对象是**类名**）：类名上只允许静态方法，且必须调用；
             * 实例成员 / 无此静态方法各有定点诊断 */
            {
                struct mc_class *kref = class_ref_of_expr(s, m->obj, 0, NULL);
                if (kref) {
                    const struct mc_class *sowner = kref;
                    const struct mc_member *sm = find_static_method_raw(kref, m->name);
                    if (!sm) sm = find_static_ancestor(s, kref, m->name, &sowner);
                    if (sm) {
                        sema_err(s, n->loc, "static method '%s' of class '%s' must be called on the class: "
                                            "'%s.%s(...)'",
                                 m->name, sowner->name ? sowner->name : "?",
                                 sowner->name ? sowner->name : "?", m->name);
                    } else if (class_has_instance_member(s, kref, m->name)) {
                        sema_err(s, n->loc, "'%s.%s' — '%s' is a class, not a value; '%s' is an instance "
                                            "member of class '%s' — access it through an instance",
                                 kref->name, m->name, kref->name, m->name, kref->name);
                    } else {
                        sema_err(s, n->loc, "'%s.%s' — '%s' is a class, not a value; class '%s' has no "
                                            "static method '%s'%s%s",
                                 kref->name, m->name, kref->name, kref->name, m->name,
                                 parent_ambiguity_hint(kref), member_typo_hint(s, kref, m->name));
                    }
                    return NULL;
                }
            }
            struct mc_type *ot = check_expr(s, m->obj);
            if (!ot) return NULL;
            struct mc_type *tt = ref_target(ot);
            if (tt->tkind != MT_PRIMARY) { sema_err(s, n->loc, "member access on non-class"); return NULL; }
            if (is_error_type(s, tt)) return NULL;   /* 类型本身未解析：已报过，不再补噪音 */
            int amb_m = 0;
            struct mc_class *cls = recv_member_owner(s, tt, m->name, &amb_m);
            if (amb_m) { type_param_ambiguous_err(s, m->name_loc, m->name, tt); return NULL; }
            if (!cls) {
                /* 与类型解析路径一致：给「不可见 / 文件局部 / 作用域不对」补一句可操作提示 */
                const char *h = (tt->name && !is_basic_name(tt->name)) ? name_hint(s, tt->name) : "";
                sema_err(s, n->loc, "'%s' is not a class%s%s", type_str(ot), type_param_hint(s, tt), h);
                return NULL;
            }
            int hidden = 0;
            struct mc_node *mb = find_class_member(s, cls, m->name, &hidden);
            if (!mb) {
                if (hidden) sema_err(s, n->loc, "member '%s' of class '%s' is not accessible from this file%s",
                                     m->name, cls->name, member_vis_hint(s, cls, m->name));
                else {
                    /* `obj.m` 的 m 是静态方法：不在实例成员集合里，提示按类名调用 */
                    const struct mc_class *sowner = cls;
                    const struct mc_member *sm = find_static_method_raw(cls, m->name);
                    if (!sm) sm = find_static_ancestor(s, cls, m->name, &sowner);
                    if (sm)
                        sema_err(s, n->loc, "static method '%s' of class '%s' must be called on the class: "
                                            "'%s.%s(...)'",
                                 m->name, sowner->name ? sowner->name : "?",
                                 sowner->name ? sowner->name : "?", m->name);
                    else
                        sema_err(s, n->loc, "class '%s' has no member '%s'%s%s", cls->name, m->name,
                                 parent_ambiguity_hint(cls), member_typo_hint(s, cls, m->name));
                }
                return NULL;
            }
            check_place_read(s, n, n->loc);   /* 该字段已被 move 出 → 报错 */
            if (cls_member_is_method(mb))
                sema_err(s, n->loc, "class '%s' has no field '%s'%s", cls->name, m->name,
                         parent_ambiguity_hint(cls));
            /* 泛型实例的字段类型要做**类型参数替换**（直接返回 `A`/`B` 时
             * `Pair<s32, s32> p = ...; p.a + p.b` 被判成「非数值操作数」） */
            {
                struct mc_type *ft = cls_member_type(mb);
                if (ft && cls->generics && tt->generics)
                    ft = subst_type(ft, cls->generics->params, tt->generics->params);
                if (temp_own_field_dangles(s, m->obj, ft, is_owning_type(s, tt)))
                    sema_err(s, n->loc, "%s field '%s' of a temporary object would dangle "
                                        "(the temporary is destroyed right after this read); "
                                        "bind it to a variable first",
                             ft->tkind == MT_ARRAY ? "array" : "class", m->name);
                sema_add_ref_name_typed(s, m->name, m->name_loc, mb->loc, cls->base.src_file, "field", ft);
                if (mb->kind == MCN_FIELD) ((struct mc_member *)mb)->used = 1;
                if (type_any_readonly(ot) || type_any_readonly(ft) || type_any_volatile(ot) || type_any_volatile(ft))
                    return type_read_value(type_qual_view_force(ft, type_any_readonly(ot) || type_any_readonly(ft),
                                                               type_any_volatile(ot) || type_any_volatile(ft)));
                return type_read_value(ft);
            }
        }
        case MCN_NS_MEMBER: {
            /* `ns::name` 作为值（如 `ns::CONST` / 枚举单例 / 函数引用） */
            struct mc_memberx *m = (struct mc_memberx *)n;
            const char *qns = ns_qual_of(m->obj);
            int nv = 0;
            s->ambiguous = 0;
            struct mc_sym *sym = qns ? find_sym_qual(s, qns, m->name, &nv) : NULL;
            if (!sym) {
                /* `C::m` / `ns::C::m`（对象是类名）：类名上只允许静态方法，且必须调用 */
                struct mc_class *kref = class_ref_of_expr(s, m->obj, 1, NULL);
                if (kref) {
                    const struct mc_class *sowner = kref;
                    const struct mc_member *sm = find_static_method_raw(kref, m->name);
                    if (!sm) sm = find_static_ancestor(s, kref, m->name, &sowner);
                    if (sm) {
                        sema_err(s, n->loc, "static method '%s' of class '%s' must be called on the class: "
                                            "'%s.%s(...)'",
                                 m->name, sowner->name ? sowner->name : "?",
                                 sowner->name ? sowner->name : "?", m->name);
                    } else if (class_has_instance_member(s, kref, m->name)) {
                        sema_err(s, n->loc, "'%s::%s' — '%s' is a class, not a namespace; '%s' is an instance "
                                            "member of class '%s' — access it through an instance",
                                 kref->name, m->name, kref->name, m->name, kref->name);
                    } else {
                        sema_err(s, n->loc, "'%s::%s' — '%s' is a class, not a namespace; class '%s' has no "
                                            "static method '%s'%s%s",
                                 kref->name, m->name, kref->name, kref->name, m->name,
                                 parent_ambiguity_hint(kref), member_typo_hint(s, kref, m->name));
                    }
                    return NULL;
                }
                sema_err(s, n->loc, "undefined namespace member '%s::%s'%s",
                         qns ? qns : "?", m->name, nv ? vis_hint(s, m->name) : "");
                return NULL;
            }
            /* 类名非值（枚举常量由 `ns::Color.Red` 的成员分支处理；类名的其它用法无意义） */
            if (sym->kind == SYM_CLASS) {
                sema_err(s, n->loc, "'%s::%s' is not a value", qns, m->name);
                return NULL;
            }
            {
                const char *kind = (sym->kind == SYM_FUNC) ? "function"
                                 : (sym->kind == SYM_VAR) ? "var" : "unknown";
                mc_src_loc dl = sym->node ? sym->node->loc : sym->decl_loc;
                const char *df = sym->node ? sym->node->src_file : NULL;
                sema_add_ref_name(s, m->name, m->name_loc, dl, df, kind);
            }
            if (sym->node && sym->node->kind == MCN_GLOBAL) m->resolved_global = sym->node;
            return type_read_value(sym->type);
        }
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            struct mc_type *ot = check_expr(s, x->obj);
            check_expr(s, x->idx);
            if (!ot) return NULL;
            if (ot->tkind == MT_PTR) {
                struct mc_type *et = ot->elem;
                int ro = type_any_readonly(ot) || type_any_readonly(et);
                int vol = type_any_volatile(ot) || type_any_volatile(et);
                if (ro || vol) return type_read_value(type_qual_view_force(et, ro, vol));
                return type_read_value(et);   /* `p[i]` ≡ `*(p + i)`（规范 3.3 C 语义） */
            }
            if (ot->tkind != MT_ARRAY) { sema_err(s, n->loc, "indexing a non-array"); return NULL; }
            /* 定长数组 + 常量下标：编译期越界直接拒绝（运行期 --bounds-check 可另开） */
            if (ot->size && x->idx) {
                long long len = 0, iv = 0;
                if (const_int_value(ot->size, &len) && len >= 0 && const_int_value(x->idx, &iv)
                    && (iv < 0 || iv >= len))
                    sema_err(s, x->idx->loc,
                             "array index %lld is out of bounds for array of length %lld", iv, len);
            }
            check_place_read(s, n, n->loc);   /* 该元素已被 move 出 → 报错 */
            /* 拥有类元素数组：元素槽由码生清零（未赋值槽为 0）⇒ 读未写元素会 nil 解引用
             * （exit 139）；字面量下标用位图精确判定；非字面量下标只在
             * 「尚无任何元素被写」时报警（保守策略，合法用法不误报） */
            if (x->obj && x->obj->kind == MCN_IDENT) {
                struct mc_sym *bs = find_sym(s->cur, ((struct mc_ident *)x->obj)->name);
                if (bs && bs->kind == SYM_VAR && bs->elems_uninit) {
                    int known = 0, written = 0;
                    if (x->idx && x->idx->kind == MCN_INT_LIT) {
                        long iv = (long)((struct mc_int_lit *)x->idx)->value;
                        known = 1;
                        written = (iv >= 0 && iv < 64) ? (int)((bs->elems_written >> iv) & 1ull) : 0;
                    }
                    if (known ? !written : bs->elems_written == 0)
                        sema_err(s, n->loc, "element of owning-class array '%s' may be uninitialised "
                                            "(assign the element before reading)", bs->name);
                }
            }
            if (type_any_readonly(ot) || type_any_readonly(ot->elem) ||
                type_any_volatile(ot) || type_any_volatile(ot->elem))
                return type_read_value(type_qual_view_force(ot->elem, type_any_readonly(ot) || type_any_readonly(ot->elem),
                                                           type_any_volatile(ot) || type_any_volatile(ot->elem)));
            return type_read_value(ot->elem);
        }
        case MCN_NEW: {
            struct mc_new *x = (struct mc_new *)n;
            struct mc_type *t = (struct mc_type *)x->type;
            resolve_type(s, t);
            /* 构造器形参按值接收所有权 → 实参按 place move 记账（与码生一致） */
            int ctor_inaccessible = 0;   /* 构造器解析失败：抑制误导性的实参计数诊断 */
            int ctor_args_evaluated = 0; /* 多候选路径已求值过实参，此处不二次求值 */
            int ctor_resolved_here = 0;  /* 走了解析流程（目标类是已知类） */
            const struct mc_node *gparams = NULL, *gargs = NULL;
            if (t && t->tkind == MT_PRIMARY && t->name && !is_basic_name(t->name)) {
                struct mc_sym *cs = class_sym_of_type(s, t);
                if (cs) {
                    struct mc_class *cc = (struct mc_class *)cs->node;
                    /* 规范 7.2/7.3/7.4：接口类不可实例化、抽象类不可直接实例化、枚举类不可 new
                     * 不拦的话接口实例的方法槽全是 0 → 运行期 `call 0` 直接崩 */
                    if (cc->ckind == MCK_INTERFACE)
                        sema_err(s, x->base.loc, "interface '%s' cannot be instantiated", cc->name);
                    else if (cc->ckind == MCK_ABSTRACT)
                        sema_err(s, x->base.loc,
                                 "abstract class '%s' cannot be instantiated (it has unimplemented abstract methods)",
                                 cc->name);
                    else if (cc->ckind == MCK_ENUM)
                        sema_err(s, x->base.loc,
                                 "enum '%s' cannot be instantiated; use its constants ('%s.Name')",
                                 cc->name, cc->name);
                    if (cc->ckind == MCK_CLASS || cc->ckind == MCK_ABSTRACT) {
                        int ca = sema_class_align_rec(cc, 0);
                        if (ca > 16)
                            sema_err(s, x->base.loc,
                                     "cannot allocate '%s' with alignment %d via 'new' "
                                     "(heap allocator guarantees 16-byte alignment)",
                                     cc->name, ca);
                    }
                    if (t->generics && cc->generics) { gparams = cc->generics->params; gargs = t->generics->params; }
                    {
                        struct call_choice ch;
                        ctor_resolved_here = 1;
                        int ok = resolve_ctor_call(s, cc, x->args, x->base.loc, gparams, gargs, 0, &ch);
                        ctor_inaccessible = !ok;
                        ctor_args_evaluated = ch.args_evaluated;
                        /* 盖章：选中构造器（NULL = 隐式无参），codegen 的 new 符号用它的 sig */
                        x->resolved_ctor = ch.member;
                        if (ok && ch.multi) {
                            check_call_args_impl(s, ch.params, x->args, x->base.loc, NULL, NULL,
                                                 ch.pre, ch.npre);
                            ctor_args_evaluated = 1;
                        } else if (ok) {
                            check_call_args(s, ch.params, x->args, x->base.loc, NULL, NULL);
                            ctor_args_evaluated = 1;
                        }
                    }
                    sema_add_call(s, cc->name, cc->base.loc, cc->base.src_file, "constructor", t->base.loc);
                }
            }
            /* 构造器解析失败时：只保留那一条诊断，实参逐个 check_expr（未求值过时）
             * 目标类本身没解析出来（错误类型）时沿用旧路径：按 0 形参对比实参个数 */
            if (ctor_resolved_here) {
                if (ctor_inaccessible && !ctor_args_evaluated)
                    for (struct mc_node *a = x->args; a; a = a->next) check_expr(s, a);
            } else if (t && t->tkind == MT_PRIMARY && !is_basic_name(t->name)) {
                if (x->args) check_call_args(s, NULL, x->args, x->base.loc, NULL, NULL);
            } else if (x->args) {
                for (struct mc_node *a = x->args; a; a = a->next) check_expr(s, a);
            }
            /* `new T[]{...}` 数组字面量：
             *  ① elems 逐项按**元素类型**检查（整数字面量可隐式收窄，与变量初始化一致）
             *  ② 多元素时要求各元素类型兼容
             *  ③ `MCN_FILL` 升序填充段只允许整数类元素类型，且两侧是常量整数、
             *     左 < 右（无法推出填充个数 → 报可操作错误）
             *  ④ 空字面量 `new T[]{}` 合法（等价 `new T[0]`） */
            if (t && t->tkind == MT_ARRAY && x->lit) {
                struct mc_type *elem = t->elem;
                int seen_fill = 0;
                for (struct mc_node *a = x->elems; a; a = a->next) {
                    if (a->kind == MCN_FILL) {
                        seen_fill = 1;
                        if (!elem || elem->tkind != MT_PRIMARY || !is_integer_name(elem->name))
                            sema_err(s, a->loc,
                                     "ascending-fill ',,' is only allowed for integer element types "
                                     "(got '%s'); list the elements explicitly",
                                     type_str(elem ? elem : NULL));
                        continue;
                    }
                    struct mc_type *et = check_expr(s, a);
                    if (et && elem && type_compatible(s, elem, et)) {
                        check_const_fits(s, elem, a, "array literal element");
                        /* 拥有类元素的字面量由数组持有元素所有权
                         * 元素是**拥有类值**（place / new / 调用 / 转换临时量）时按值移入数组：
                         * place 元素 move_place（源失效），临时量所有权直接归数组
                         * 借用视图（如 `char[] → String` 的 char[] 源）不移动 —— 转换会复制内容 */
                        if (is_owning_type(s, elem) && is_owning_type(s, et))
                            move_place(s, a);
                    } else if (et && elem) {
                        sema_err(s, a->loc, "array literal element type mismatch: expected '%s', got '%s'%s",
                                 type_str(elem), type_str(et), type_identity_hint(elem, et));
                    }
                }
                /* 填充段夹在两个**常量整数**之间，且左 < 右 */
                int fill_type_ok = elem && elem->tkind == MT_PRIMARY && is_integer_name(elem->name);
                if (seen_fill && fill_type_ok) {
                    for (struct mc_node *a = x->elems; a; a = a->next) {
                        if (a->kind != MCN_FILL) continue;
                        struct mc_node *prev = NULL, *nextn = NULL;
                        for (struct mc_node *q = x->elems; q && q != a; q = q->next) if (q->kind != MCN_FILL) prev = q;
                        for (struct mc_node *q = a->next; q; q = q->next) if (q->kind != MCN_FILL) { nextn = q; break; }
                        long long lo = 0, hi = 0;
                        if (!prev || !nextn) {
                            sema_err(s, a->loc, "ascending-fill ',,' needs an element on both sides "
                                                "(for example: new s32[]{1,,9})");
                            continue;
                        }
                        if (!const_int_value(prev, &lo) || !const_int_value(nextn, &hi)) {
                            sema_err(s, a->loc, "ascending-fill ',,' requires constant integer bounds on both sides");
                            continue;
                        }
                        if (hi <= lo)
                            sema_err(s, a->loc, "ascending-fill ',,' needs left < right (got %lld and %lld)", lo, hi);
                        else if (hi - lo > 4096)
                            sema_err(s, a->loc, "ascending-fill ',,' spans %lld elements (limit 4096); "
                                                "use 'new T[n]' with a loop for larger ranges", hi - lo);
                    }
                }
            }
            /* 多维数组（`new T[a][b]`）尚未实现：parser 能解析嵌套的数组类型后缀，
             * 但码生只为最外层分配块、内层指针不会被初始化 → 下标访问读到垃圾并崩溃
             * 与其静默出错，这里明确报错 */
            if (t && t->tkind == MT_ARRAY && t->elem && t->elem->tkind == MT_ARRAY)
                sema_err(s, x->base.loc, "multidimensional arrays are not supported yet");
            /* 定长数组 new Type[size]：size 是整数表达式 */
            if (t && t->tkind == MT_ARRAY && t->size) {
                struct mc_type *st = check_expr(s, t->size);
                if (st && !is_integer_name(st->name != NULL ? st->name : ""))
                    sema_err(s, t->size->loc, "array size must be an integer, got '%s'", type_str(st));
                /* 定长（常量长度）数组在码生里按**栈帧**分配（`sub rsp, N`）：超大常量
                 * （如 `new s32[1000000000]`）会让 sub rsp 立即数回绕并**段错误**
                 * 这里给出可操作错误；运行期长度（`new T[n]`）走堆，不受此限 */
                long long cnt = 0;
                if (const_int_value(t->size, &cnt)) {
                    long long esz = 8;
                    if (t->elem && t->elem->tkind == MT_PRIMARY && t->elem->name) {
                        const char *en = t->elem->name;
                        if (!strcmp(en, "u8") || !strcmp(en, "s8") || !strcmp(en, "char") ||
                            !strcmp(en, "bool")) esz = 1;
                        else if (!strcmp(en, "u16") || !strcmp(en, "s16")) esz = 2;
                        else if (!strcmp(en, "s32") || !strcmp(en, "u32") || !strcmp(en, "f32")) esz = 4;
                    }
                    if (cnt < 0)
                        sema_err(s, t->size->loc, "array size must be non-negative, got %lld", cnt);
                    else if (cnt > 0 && (unsigned long long)cnt * (unsigned long long)esz > (1ULL << 20))
                        sema_err(s, t->size->loc,
                                 "fixed-size stack array too large (%lld elements × %lld bytes > 1 MiB); "
                                 "use a runtime length 'new T[n]' to allocate on the heap",
                                 cnt, esz);
                }
            }
            return t;
        }
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            struct mc_type *ct = check_expr(s, t->cond);
            if (ct && !is_bool_type(ct)) sema_err(s, t->cond->loc, "ternary condition must be bool");
            struct mc_type *a = check_expr(s, t->a);
            struct mc_type *b = check_expr(s, t->b);
            if (a && b && !type_compatible(s, a, b))
                sema_err(s, n->loc, "ternary branches have incompatible types");
            return a ? a : b;
        }
        case MCN_CAST: {
            struct mc_cast *c = (struct mc_cast *)n;
            resolve_type(s, c->type);
            struct mc_type *src = check_expr(s, c->operand);
            /* 指针/类表示上的显式转换（规范 §3.8）：类/接口/数组/指针/引用之间按“地址”解释，
             * 只拒绝明显无意义的标量 → 指针/类（空指针 null 除外）；不做运行期类型检查
             * （向下转换/无关类之间的转换由调用方保证，见 docs/02） */
            int dst_ptrlike = c->type && (c->type->tkind == MT_PTR || c->type->tkind == MT_REF ||
                                          c->type->tkind == MT_ARRAY);
            int dst_cls = c->type && c->type->tkind == MT_PRIMARY && c->type->resolved &&
                          c->type->name && !is_basic_name(c->type->name);
            int src_ptrlike = src && (src->tkind == MT_PTR || src->tkind == MT_REF || src->tkind == MT_ARRAY);
            int src_cls = src && src->tkind == MT_PRIMARY && src->resolved && src->name &&
                          !is_basic_name(src->name);
            int src_null = src && src->tkind == MT_PRIMARY && src->name && strcmp(src->name, "null") == 0;
            /* 引用的语义按**元素**看：`A& r` 是类值别名（要用户转换）、`s32& r` 是基础类型别名
             * （显式 `(s32)r` 是文档规定的读取方式）、`s32*`/数组才是指针本身 */
            const struct mc_type *src_eff = (src && src->tkind == MT_REF) ? src->elem : src;
            int src_ref = src && src->tkind == MT_REF;
            int src_ref_basic = src_ref && src_eff && src_eff->tkind == MT_PRIMARY &&
                                is_basic_name(src_eff->name);
            int src_cls_eff = src_eff && src_eff->tkind == MT_PRIMARY && src_eff->resolved &&
                              src_eff->name && !is_basic_name(src_eff->name);
            int src_int = src && src->tkind == MT_PRIMARY && src->name &&
                          (is_integer_name(src->name) || strcmp(src->name, "bool") == 0);
            if (dst_ptrlike || dst_cls) {
                int ok = src_ptrlike || src_cls || src_null ||
                         (c->type && c->type->tkind == MT_PTR && src_int);
                /* 显式 `(T)x` 也走用户定义的 `from`（docs/02 §7.2 的六种转换上下文之一）：
                 * `class A { from s32 n { … } }` 的 `(A)5` 在只有「标量→类指针」路径时被拒绝 */
                if (!ok && user_conv_exists(s, c->type, src)) ok = 1;
                if (!ok)
                    sema_err(s, n->loc,
                             "cannot cast '%s' to '%s' (only pointer-like, class, interface or integer values "
                             "can be cast to that type; 规范 §3.8)", type_str(src), type_str(c->type));
            } else if ((src && (src->tkind == MT_PTR || src->tkind == MT_ARRAY)) ||
                       (src_ref && !src_ref_basic && !src_cls_eff)) {
                /* 裸指针/数组（以及类引用的地址身份）→ 整数：只允许指针宽整数
                 * （uptr/sptr/usize/ssize/u64/s64），窄化会静默丢掉地址高位 */
                if (!(c->type && c->type->tkind == MT_PRIMARY && is_pointer_width_int_name(c->type->name)))
                    sema_err(s, n->loc,
                             "cannot cast pointer-like value '%s' to narrow scalar '%s' "
                             "(use a pointer-width integer 'uptr'/'sptr'; 规范 §3.1/§6.7)",
                             type_str(src), type_str(c->type));
            } else if (src_cls_eff) {
                /* 类值 → 标量/枚举：需要用户定义的 `transform`（码生只能把对象指针
                 * 当整数返回，`(s32)obj` 拿到指针低位） */
                if (!user_conv_exists(s, c->type, src_eff))
                    sema_err(s, n->loc,
                             "cannot cast '%s' to '%s' (no user-defined transform; 规范 §7.11)",
                             type_str(src), type_str(c->type));
            }
            return c->type;
        }
        default:
            sema_err(s, n->loc, "unexpected expression node");
            return NULL;
    }
}

/* ---------- 语句检查 ---------- */
static void check_body(struct mc_sema *s, struct mc_node *body, struct mc_type *ret)
{
    (void)ret;
    if (!body) return;
    if (body->kind == MCN_BLOCK) check_stmt_list(s, ((struct mc_block *)body)->body);
    else check_stmt(s, body);
}

static void check_stmt_list(struct mc_sema *s, struct mc_node *stmts)
{
    int dead = 0;
    for (struct mc_node *st = stmts; st; st = st->next) {
        if (dead == 1) sema_warn(s, st->loc, "unreachable code");
        check_stmt(s, st);
        if (stmt_terminates(st)) dead = dead ? 2 : 1;
    }
}

/* ---------- 循环内移动守卫 ----------
 * Rust 语义：在循环体内移动一个**外部声明**的拥有值、且到体结束时没有重新
 * 初始化 ⇒ 下一次迭代会使用已移动的值；只在「体检查一次」的线性流程里
 * 检查时循环回边不可见 ⇒ `while (…) { Foo g = f; }` 静默通过，运行期第二轮
 * 命中被清空的槽位 ⇒ SIGSEGV（exit 139）
 * 这里在进入体前快照「外部可见且未移动的变量」，体检查完再看谁变成了 MOVED
 * ⇒ 报错（重新赋值的会被状态机清回 ALIVE，`f = new Foo();` 不受影响） */
/* 收集「对某个变量的写操作」（Rust 式迭代借用检查用）
 *
 * `foreach (T x in coll)` 在 Rust 里等价于对 `coll` 的**不可变借用**：循环体内再写它
 * （`coll[0] = ...` / `coll.f = ...` / `coll.add(...)` / `coll++`）会借用冲突
 * 这里只做**句法层**收集：目标变量的裸名、`v[...]`、`v.f`、`v.m(...)`、`&v`(可变借用位置)
 * 保守但零误判的边界：`--warnings` 之外的诊断只在明确命中时给 */
struct iter_write_scan {
    const char *name;      /* 被借用的变量名 */
    const char *msg;       /* 首个命中的写法（诊断用） */
    mc_src_loc loc;
    int hit;
};

static void iter_scan_expr(const struct mc_node *n, struct iter_write_scan *w);

static int iter_target_name(const struct mc_node *n, const char *name)
{
    if (!n) return 0;
    if (n->kind == MCN_IDENT) {
        const struct mc_ident *id = (const struct mc_ident *)n;
        return id->name && strcmp(id->name, name) == 0;
    }
    return 0;
}

/* `v.f` / `v[i]` / `v.m()` 的**根**是否为目标变量 */
static int iter_root_is(const struct mc_node *n, const char *name)
{
    while (n) {
        if (n->kind == MCN_MEMBER) { n = ((const struct mc_memberx *)n)->obj; continue; }
        if (n->kind == MCN_NS_MEMBER) { n = ((const struct mc_memberx *)n)->obj; continue; }
        if (n->kind == MCN_INDEX) { n = ((const struct mc_index *)n)->obj; continue; }
        if (n->kind == MCN_UNARY) {
            const struct mc_unary *u = (const struct mc_unary *)n;
            if (u->op == OP_STAR) { n = u->operand; continue; }
            break;
        }
        break;
    }
    return iter_target_name(n, name);
}

static void iter_note(struct iter_write_scan *w, const char *what, mc_src_loc loc)
{
    if (w->hit) return;
    w->hit = 1; w->msg = what; w->loc = loc;
}

static void iter_scan_stmt(const struct mc_node *n, struct iter_write_scan *w)
{
    if (!n || w->hit) return;
    switch (n->kind) {
        case MCN_ASSIGN: {
            const struct mc_assign *a = (const struct mc_assign *)n;
            if (iter_root_is(a->l, w->name)) { iter_note(w, "assign", a->base.loc); return; }
            iter_scan_expr(a->r, w); iter_scan_expr(a->l, w);
            return;
        }
        case MCN_EXPR_STMT: iter_scan_expr(((const struct mc_stmtexpr *)n)->expr, w); return;
        case MCN_RETURN: {
            const struct mc_return *r = (const struct mc_return *)n;
            iter_scan_expr(r->value, w);
            if (r->value2) iter_scan_expr(r->value2, w);   /* 双返回值也参与借用检查 */
            return;
        }
        case MCN_THROW: iter_scan_expr(((const struct mc_throw *)n)->value, w); return;
        case MCN_BLOCK:
            for (const struct mc_node *c = ((const struct mc_block *)n)->body; c && !w->hit; c = c->next)
                iter_scan_stmt(c, w);
            return;
        case MCN_IF: {
            const struct mc_if *i = (const struct mc_if *)n;
            iter_scan_expr(i->cond, w);
            for (const struct mc_node *c = i->then_body; c && !w->hit; c = c->next) iter_scan_stmt(c, w);
            for (const struct mc_node *c = i->else_body; c && !w->hit; c = c->next) iter_scan_stmt(c, w);
            return;
        }
        case MCN_WHILE: {
            const struct mc_while *v = (const struct mc_while *)n;
            iter_scan_expr(v->cond, w);
            for (const struct mc_node *c = v->body; c && !w->hit; c = c->next) iter_scan_stmt(c, w);
            return;
        }
        case MCN_FOR: {
            const struct mc_for *f = (const struct mc_for *)n;
            iter_scan_stmt(f->init, w); iter_scan_expr(f->cond, w); iter_scan_expr(f->step, w);
            for (const struct mc_node *c = f->body; c && !w->hit; c = c->next) iter_scan_stmt(c, w);
            return;
        }
        case MCN_FOREACH: {
            const struct mc_foreach *f = (const struct mc_foreach *)n;
            iter_scan_expr(f->col, w);
            for (const struct mc_node *c = f->body; c && !w->hit; c = c->next) iter_scan_stmt(c, w);
            return;
        }
        case MCN_VAR_DECL: iter_scan_expr(((const struct mc_vardecl *)n)->init, w); return;
        case MCN_SWITCH:
            iter_scan_expr(((const struct mc_switch *)n)->expr, w);
            for (const struct mc_node *c = ((const struct mc_switch *)n)->cases; c && !w->hit; c = c->next)
                iter_scan_stmt(c, w);
            return;
        case MCN_CASE:
            iter_scan_expr(((const struct mc_case *)n)->value, w);
            for (const struct mc_node *c = ((const struct mc_case *)n)->body; c && !w->hit; c = c->next)
                iter_scan_stmt(c, w);
            return;
        case MCN_TRY: {
            const struct mc_try *t = (const struct mc_try *)n;
            for (const struct mc_node *c = t->body; c && !w->hit; c = c->next) iter_scan_stmt(c, w);
            for (const struct mc_node *c = t->catches; c && !w->hit; c = c->next) iter_scan_stmt(c, w);
            for (const struct mc_node *c = t->finally_body; c && !w->hit; c = c->next) iter_scan_stmt(c, w);
            return;
        }
        case MCN_CATCH:
            for (const struct mc_node *c = ((const struct mc_catch *)n)->body; c && !w->hit; c = c->next)
                iter_scan_stmt(c, w);
            return;
        default: return;
    }
}

static void iter_scan_expr(const struct mc_node *n, struct iter_write_scan *w)
{
    if (!n || w->hit) return;
    switch (n->kind) {
        case MCN_ASSIGN: {
            const struct mc_assign *a = (const struct mc_assign *)n;
            if (iter_root_is(a->l, w->name)) { iter_note(w, "assign", a->base.loc); return; }
            iter_scan_expr(a->l, w); iter_scan_expr(a->r, w);
            return;
        }
        case MCN_UNARY: case MCN_POSTFIX: {
            const struct mc_unary *u = (const struct mc_unary *)n;
            if ((u->op == OP_INC || u->op == OP_DEC) && iter_root_is(u->operand, w->name)) {
                iter_note(w, "increment", u->base.loc);
                return;
            }
            /* `&v`（可取可变引用）也算潜在写：Rust 里可变借用与不可变借用互斥 */
            if (u->op == OP_AMP && iter_target_name(u->operand, w->name)) {
                iter_note(w, "borrow", u->base.loc);
                return;
            }
            iter_scan_expr(u->operand, w);
            return;
        }
        case MCN_CALL: {
            const struct mc_call *c = (const struct mc_call *)n;
            /* `v.m(...)`：方法可能修改 v —— Rust 里需要 &mut self，与不可变借用冲突 */
            if (c->fn && (c->fn->kind == MCN_MEMBER || c->fn->kind == MCN_NS_MEMBER) &&
                iter_root_is(((const struct mc_memberx *)c->fn)->obj, w->name)) {
                iter_note(w, "method call", c->base.loc);
                return;
            }
            for (const struct mc_node *a = c->args; a && !w->hit; a = a->next) iter_scan_expr(a, w);
            if (!w->hit && c->fn) iter_scan_expr(c->fn, w);
            return;
        }
        case MCN_BINARY: {
            const struct mc_binary *b = (const struct mc_binary *)n;
            iter_scan_expr(b->l, w); iter_scan_expr(b->r, w); return;
        }
        case MCN_TERNARY: {
            const struct mc_ternary *t = (const struct mc_ternary *)n;
            iter_scan_expr(t->cond, w); iter_scan_expr(t->a, w); iter_scan_expr(t->b, w); return;
        }
        case MCN_CAST: iter_scan_expr(((const struct mc_cast *)n)->operand, w); return;
        case MCN_INDEX: {
            const struct mc_index *x = (const struct mc_index *)n;
            iter_scan_expr(x->idx, w);
            /* 下标写由 MCN_ASSIGN 统一判；纯读不报 */
            iter_scan_expr(x->obj, w);
            return;
        }
        case MCN_MEMBER: case MCN_NS_MEMBER: iter_scan_expr(((const struct mc_memberx *)n)->obj, w); return;
        case MCN_NEW: {
            const struct mc_new *nn = (const struct mc_new *)n;
            for (const struct mc_node *a = nn->elems; a && !w->hit; a = a->next) iter_scan_expr(a, w);
            for (const struct mc_node *a = nn->args; a && !w->hit; a = a->next) iter_scan_expr(a, w);
            return;
        }
        default: return;
    }
}

struct loop_move_guard {
    const struct mc_sym *syms[64];
    int n;
    const struct mc_moved *prev_moved[128];   /* 进入体前的移动路径节点 */
    int nprev;
    const char *drop_last_if_name;    /* foreach：元素变量每轮重绑，不吃守卫 */
};

static void loop_guard_snapshot(struct mc_sema *s, struct loop_move_guard *g)
{
    g->n = 0;
    g->nprev = 0;
    g->drop_last_if_name = NULL;
    for (const struct mc_moved *m = s->moved; m; m = m->next)
        if (g->nprev < (int)(sizeof g->prev_moved / sizeof g->prev_moved[0]))
            g->prev_moved[g->nprev++] = m;
    for (struct mc_scope *sc = s->cur; sc; sc = sc->parent) {
        for (struct mc_sym *y = sc->syms; y; y = y->next) {
            if (y->kind != SYM_VAR || y->state == VS_MOVED) continue;
            if (g->n < (int)(sizeof g->syms / sizeof g->syms[0])) g->syms[g->n++] = y;
        }
        if (!sc->parent) break;
    }
}

static void loop_guard_check(struct mc_sema *s, const struct loop_move_guard *g,
                             mc_src_loc loc, const char *what)
{
    for (int i = 0; i < g->n; i++) {
        const struct mc_sym *y = g->syms[i];
        if (y->state != VS_MOVED) continue;
        if (g->drop_last_if_name && y->name && strcmp(y->name, g->drop_last_if_name) == 0) continue;
        sema_err(s, loc,
                 "value '%s' is moved inside a %s body; a later iteration would use a moved value "
                 "(move it before the loop, or re-initialize it before the body ends)",
                 y->name ? y->name : "?", what);
    }
    /* 字段/下标路径：`Holder h; while (…) { Box b = h.f; }` 同样会让第二轮读到
     * 被清空的槽位（--obj 路径 exit 139）；只报**体内新增、且到体结束仍留在记账表**
     * 的路径（重新赋值会 clear_moved_subtree ⇒ 合法重初始化不受影响）
     * 纯变量路径由上面的符号状态检查覆盖，这里跳过，与之不重复 */
    for (const struct mc_moved *m = s->moved; m; m = m->next) {
        int known = 0;
        for (int j = 0; j < g->nprev; j++)
            if (g->prev_moved[j] == m) { known = 1; break; }
        if (known || !m->path) continue;
        if (!strchr(m->path, '.') && !strchr(m->path, '[')) continue;
        const char *dot = strchr(m->path, '.');
        const char *brk = strchr(m->path, '[');
        const char *end = dot ? dot : brk;
        if (brk && (!dot || brk < dot)) end = brk;
        size_t rl = (size_t)(end - m->path);
        int root_outer = 0;
        for (int j = 0; j < g->n && !root_outer; j++) {
            const struct mc_sym *y = g->syms[j];
            if (y->name && strlen(y->name) == rl && strncmp(y->name, m->path, rl) == 0) root_outer = 1;
        }
        if (!root_outer) continue;
        sema_err(s, loc,
                 "value '%s' is moved inside a %s body; a later iteration would use a moved value "
                 "(move it before the loop, or re-initialize it before the body ends)",
                 m->path, what);
    }
}

/* ---------- switch case 的流敏感恢复 ----------
 * `case` 之间的移动状态**不共享**，除非前一个 case 会贯穿（没有 break/return/
 * throw）；`check_stmt_list` 线性检查所有 case 时，`case 1: { move f; break; }`
 * 之后的 `case 2: { use(f); }` 被误报「use of moved value」
 * 这里：每个 case 检查前快照符号状态 + 移动路径；case 体**确定终止**（递归看
 * 块/if 的最后语句）则恢复快照，贯穿则保留（后一个 case 能看到移动） */
/* case 体的**出口类型**：0 = 会贯穿；1 = 以 break 离开（控制流回到 switch 之后，
 * 移动状态**保留**给 switch 之后的代码与下一轮循环）；2 = return/throw/
 * continue 离开（不回到 switch 之后，移动状态无需保留） */
static int stmt_end_kind(const struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_BREAK: return 1;
        case MCN_CONTINUE: case MCN_RETURN: case MCN_THROW: return 2;
        case MCN_BLOCK: {
            const struct mc_node *last = NULL;
            for (const struct mc_node *p = ((const struct mc_block *)n)->body; p; p = p->next) last = p;
            return stmt_end_kind(last);
        }
        case MCN_IF: {
            const struct mc_if *f = (const struct mc_if *)n;
            int a = stmt_end_kind(f->then_body), b = stmt_end_kind(f->else_body);
            return a == b ? a : 0;        /* 两支不一致 ⇒ 可能贯穿 */
        }
        default: return 0;
    }
}

static int stmt_list_end_kind(const struct mc_node *list)
{
    const struct mc_node *last = NULL;
    for (const struct mc_node *p = list; p; p = p->next) last = p;
    return stmt_end_kind(last);
}

struct case_flow_guard {
    struct mc_sym *syms[96];
    enum mc_var_state states[96];
    int n;
    const struct mc_moved *prev_moved[192];
    int nprev;
};

/* break 出口的移动状态累积（switch 结束后统一应用） */
struct case_accum {
    struct mc_sym *syms[96];
    int nsym;
    char *paths[128];        /* 新移动路径（strdup） */
    int npath;
};

static void case_accum_add(struct case_accum *acc, struct mc_sema *s,
                           const struct case_flow_guard *g)
{
    for (int i = 0; i < g->n; i++) {
        struct mc_sym *y = g->syms[i];
        if (y->state != VS_MOVED) continue;
        int dup = 0;
        for (int j = 0; j < acc->nsym; j++) if (acc->syms[j] == y) dup = 1;
        if (!dup && acc->nsym < (int)(sizeof acc->syms / sizeof acc->syms[0]))
            acc->syms[acc->nsym++] = y;
    }
    for (const struct mc_moved *m = s->moved; m; m = m->next) {
        int known = 0;
        for (int j = 0; j < g->nprev; j++) if (g->prev_moved[j] == m) { known = 1; break; }
        if (known || !m->path) continue;
        int dup = 0;
        for (int j = 0; j < acc->npath; j++) if (strcmp(acc->paths[j], m->path) == 0) dup = 1;
        if (!dup && acc->npath < (int)(sizeof acc->paths / sizeof acc->paths[0]))
            acc->paths[acc->npath++] = strdup(m->path);
    }
}

static void case_accum_apply_and_free(struct mc_sema *s, struct case_accum *acc)
{
    for (int i = 0; i < acc->nsym; i++) acc->syms[i]->state = VS_MOVED;
    for (int i = 0; i < acc->npath; i++) {
        int present = 0;
        for (const struct mc_moved *m = s->moved; m; m = m->next)
            if (m->path && strcmp(m->path, acc->paths[i]) == 0) { present = 1; break; }
        if (!present) add_moved_path(s, acc->paths[i]);
        free(acc->paths[i]);
    }
    acc->nsym = acc->npath = 0;
}

static void case_guard_snapshot(struct mc_sema *s, struct case_flow_guard *g)
{
    g->n = 0;
    g->nprev = 0;
    for (struct mc_scope *sc = s->cur; sc; sc = sc->parent) {
        for (struct mc_sym *y = sc->syms; y; y = y->next) {
            if (y->kind != SYM_VAR) continue;
            if (g->n < (int)(sizeof g->syms / sizeof g->syms[0])) {
                g->syms[g->n] = y;
                g->states[g->n++] = y->state;
            }
        }
        if (!sc->parent) break;
    }
    for (const struct mc_moved *m = s->moved; m; m = m->next)
        if (g->nprev < (int)(sizeof g->prev_moved / sizeof g->prev_moved[0]))
            g->prev_moved[g->nprev++] = m;
}

static void case_guard_restore(struct mc_sema *s, struct case_flow_guard *g)
{
    for (int i = 0; i < g->n; i++) g->syms[i]->state = g->states[i];
    /* 移除本 case 新增的移动路径节点（链表头插；保留快照里的节点） */
    struct mc_moved **pp = &s->moved;
    while (*pp) {
        int known = 0;
        for (int j = 0; j < g->nprev; j++)
            if (g->prev_moved[j] == *pp) { known = 1; break; }
        if (known) { pp = &(*pp)->next; continue; }
        struct mc_moved *dead = *pp;
        *pp = dead->next;
        free(dead->path);
        free(dead);
    }
}

static void check_stmt(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return;
    if (s->depth >= MC_SEMA_MAX_DEPTH) {
        sema_err(s, n->loc, "statement nesting too deep (limit %d)", MC_SEMA_MAX_DEPTH);
        return;
    }
    s->depth++;
    check_stmt_inner(s, n);
    s->depth--;
}

/* 条件表达式是否是 bool 字面量（`true`/`false`）；--warnings 的恒定条件检查用 */
static int bool_literal_value(const struct mc_node *n, int *out)
{
    if (!n || n->kind != MCN_BOOL_LIT) return 0;
    const char *nm = ((const struct mc_ident *)n)->name;
    if (!nm) return 0;
    if (strcmp(nm, "true") == 0) { *out = 1; return 1; }
    if (strcmp(nm, "false") == 0) { *out = 0; return 1; }
    return 0;
}

/* 条件分支汇合处的「确定赋值」分析（`if` 用）：
 * 快照分支前**未初始化**的可见变量；两个分支都（在会落到 if 之后的路径上）赋值才恢复为已初始化
 * 循环体内部的赋值不保证执行，故循环不在本分析范围（保持原有行为） */
struct uninit_guard { struct mc_sym **sym; unsigned char *then_init; unsigned char *else_init; int n; };
/* 堆分配（每个 if 帧只占指针大小）：`if` 嵌套几千层的夹具下分析本身不撑爆栈 */
static void uninit_guard_begin(struct mc_scope *sc, struct uninit_guard *g)
{
    int n = 0;
    for (struct mc_scope *w = sc; w; w = w->parent)
        for (struct mc_sym *y = w->syms; y; y = y->next)
            if (y->kind == SYM_VAR && y->state == VS_UNINIT) n++;
    g->n = n;
    g->sym = n ? (struct mc_sym **)calloc((size_t)n, sizeof *g->sym) : NULL;
    g->then_init = n ? (unsigned char *)calloc((size_t)n, 1) : NULL;
    g->else_init = n ? (unsigned char *)calloc((size_t)n, 1) : NULL;
    int i = 0;
    for (struct mc_scope *w = sc; w; w = w->parent)
        for (struct mc_sym *y = w->syms; y; y = y->next)
            if (y->kind == SYM_VAR && y->state == VS_UNINIT && g->sym && i < n) g->sym[i++] = y;
}
static void uninit_guard_end(struct uninit_guard *g)
{
    free(g->sym); free(g->then_init); free(g->else_init);
    g->sym = NULL; g->then_init = g->else_init = NULL; g->n = 0;
}

static void check_stmt_inner(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return;
    switch (n->kind) {
        case MCN_BLOCK: {
            struct mc_block *b = (struct mc_block *)n;
            struct mc_scope scope = {0};
            scope.parent = s->cur;
            s->cur = &scope;
            check_stmt_list(s, b->body);
            scope_leave(s, &scope);
            break;
        }
        case MCN_VAR_DECL: {
            struct mc_vardecl *v = (struct mc_vardecl *)n;
            resolve_type(s, v->type);
            /* 多维数组（`T[a][b]`）尚未实现（同 `new T[a][b]` 处的报错，见 3050 行）
             * 局部声明静默通过时码生只为最外层分配、内层指针未初始化 ⇒
             * 下标访问即崩溃（字段版 exit 139） */
            if (v->type && v->type->tkind == MT_ARRAY && v->type->elem && v->type->elem->tkind == MT_ARRAY)
                sema_err(s, v->base.loc, "multidimensional arrays are not supported yet");
            mc_src_loc vloc = v->name_loc.line ? v->name_loc : v->base.loc;
            warn_shadow_var(s, s->cur, v->name, vloc);
            struct mc_sym *sym = new_sym(SYM_VAR, v->name);
            sym->type = v->type;
            sym->decl_loc = vloc;   /* 指向变量名（而非类型起点） */
            sym->is_final = v->is_final;   /* 规范 3.7：final 变量不可再赋值 */
            /* 拥有类元素数组：码生把元素槽清零（未赋值槽为 0，见 codegen 的 `拥有类元素：清零元素槽`），
             * 故「声明后从未写过任何元素」时读元素会 nil 解引用（exit 139）
             * 这里置位，读取处报警、写元素后清除 */
            /* 数组字面量 `new T[]{...}`：每个元素都在初始化式里显式给出值，
             * 码生会逐元素写满，不存在「未写槽」⇒ 不置 elems_uninit（读元素会误报未初始化） */
            int lit_full = init_is_full_owning_array(s, v->init);
            sym->elems_uninit = (v->type && v->type->tkind == MT_ARRAY && v->type->elem
                                 && is_owning_type(s, v->type->elem) && !lit_full) ? 1 : 0;
            sym->elems_written = 0;
            add_sym(s->cur, sym);
            int owning_decl = is_owning_type(s, v->type);
            /* 未初始化的变量在读取前赋值（只对拥有类变量跟踪时，标量读到的是栈上垃圾值）
             * 引用类型 `T& r;` 也要求先绑定，故一并跟踪
             * 定长数组 `s32[4] a;`（无初始化式）**不放行**：放行后 sema 通过
             * 但生成的程序**段错误**（该类声明没有真实栈存储）⇒ 这条诊断同时挡住一个
             * codegen 崩溃，保持拒绝；可用写法是 `s32[] a = new s32[4];` */
            if (!v->init) sym->state = VS_UNINIT;
            if (v->init) {
                struct mc_type *it = check_expr(s, v->init);
                /* 引用类型：`&p` 初始化已得 T&（则比较 T&）；值则比较被引用类型 T */
                struct mc_type *init_target;
                if (v->type->tkind == MT_REF) {
                    if (it && it->tkind == MT_REF) init_target = v->type;
                    else init_target = v->type->elem;
                } else init_target = v->type;
                if (it && !type_compatible(s, init_target, it))
                    sema_err(s, v->base.loc, "variable '%s' initializer type mismatch: expected '%s', got '%s'%s",
                             v->name, type_str(init_target), type_str(it),
                             type_identity_hint(init_target, it));
                else if (it)
                    check_const_fits(s, init_target, v->init, "variable initializer");
                /* 借用：引用类型变量初始化自另一变量 */
                if (v->type->tkind == MT_REF && v->init->kind == MCN_IDENT) {
                    struct mc_ident *id = (struct mc_ident *)v->init;
                    struct mc_sym *target = find_sym(s->cur, id->name);
                    if (target && target->kind == SYM_VAR) {
                        int is_final = v->is_final;
                        if (target->state == VS_MOVED)
                            sema_err(s, v->init->loc, "cannot borrow moved value '%s'", id->name);
                        else if (target->state == VS_BORROWED_MUT)
                            sema_err(s, v->init->loc, "cannot borrow '%s': already mutably borrowed", id->name);
                        else if (!is_final && target->state == VS_BORROWED_IMMUT)
                            sema_err(s, v->init->loc, "cannot mutably borrow '%s': already immutably borrowed", id->name);
                        else {
                            struct mc_borrow *b = (struct mc_borrow *)calloc(1, sizeof *b);
                            b->target = target;
                            b->prev = target->state;
                            b->next = s->cur->borrows;
                            s->cur->borrows = b;
                            target->state = is_final ? VS_BORROWED_IMMUT : VS_BORROWED_MUT;
                        }
                    }
                }
                /* 引用变量以 `&var` 初始化：借用（随作用域恢复；ident 初始化由上方处理） */
                if (v->type->tkind == MT_REF && v->init->kind == MCN_UNARY) {
                    struct mc_unary *iu = (struct mc_unary *)v->init;
                    if (iu->op == OP_AMP && iu->operand->kind == MCN_IDENT)
                        mark_borrow(s, iu->operand, v->is_final);
                }
                /* 数组：块/元素所有权记账 + 源变量移交后失效（在初始化表达式检查之后） */
                if (v->type && v->type->tkind == MT_ARRAY)
                    note_array_ownership(s, sym, v->type, v->init);
                /* 初始化右侧为所有权类型的 place → 所有权移出
                 * `from` 转换（如 `Point q = 5;`）的结果是新构造的拥有对象，直接算交出所有权
                 * `null` 表示「没有对象」：允许用它初始化拥有类变量（该变量不拥有任何对象） */
                int null_init = owning_decl && v->init->kind == MCN_NULL_LIT;
                int from_conv = owning_decl && it && user_conv_exists(s, init_target, it) &&
                                !(it->tkind == MT_PRIMARY && it->name &&
                                  is_managed_class_type(s, it));
                if (null_init) {
                    sym->state = VS_ALIVE;   /* 已初始化为「空对象」；owns 保持 0 */
                } else if (owning_decl && from_conv) {
                    sym->owns = 1;
                } else if (owning_decl) {
                    int before = s->errors;
                    move_place(s, v->init);
                    if (s->errors == before) {
                        /* 拥有类变量由「交出所有权」的来源初始化（变量不拥有其对象：
                         * 既会与真正的拥有者重复析构，也无法再按值移出）；别名用引用 `T&` */
                        if (!expr_yields_ownership(s, v->init))
                            sema_err(s, v->init->loc,
                                     "cannot initialize '%s' from borrowed content: use a reference 'T&' instead",
                                     v->name);
                        else
                            sym->owns = 1;
                    }
                }
            }
            break;
        }
        case MCN_IF: {
            struct mc_if *i = (struct mc_if *)n;
            if (g_warnings) {
                int bv = 0;
                if (bool_literal_value(i->cond, &bv))
                    sema_warn(s, i->cond->loc, "condition is always %s", bv ? "true" : "false");
            }
            struct mc_type *ct = check_expr(s, i->cond);
            if (ct && !is_bool_type(ct)) sema_err(s, i->cond->loc, "if condition must be bool");
            struct uninit_guard g;
            uninit_guard_begin(s->cur, &g);
            check_stmt(s, i->then_body);
            for (int k = 0; k < g.n; k++) g.then_init[k] = g.sym[k]->state != VS_UNINIT;
            int then_term = stmt_terminates(i->then_body);
            /* 检查 else 前恢复到分支前状态（两个分支独立分析） */
            for (int k = 0; k < g.n; k++) g.sym[k]->state = VS_UNINIT;
            int else_term = 0, has_else = i->else_body != NULL;
            if (has_else) {
                check_stmt(s, i->else_body);
                for (int k = 0; k < g.n; k++) g.else_init[k] = g.sym[k]->state != VS_UNINIT;
                else_term = stmt_terminates(i->else_body);
            }
            /* 汇合：从 if 之后可达的路径上，变量都需已初始化 */
            for (int k = 0; k < g.n; k++) {
                int a_ok = then_term ? 1 : g.then_init[k];        /* then 不落地 ⇒ 该路径不存在 */
                int b_ok = has_else ? (else_term ? 1 : g.else_init[k]) : 0;   /* 无 else ⇒ 跳过分支未初始化 */
                if ((then_term && !has_else) || (then_term && else_term))
                    g.sym[k]->state = VS_UNINIT;                    /* 没有落到 if 之后的路径 */
                else if (a_ok && b_ok)
                    g.sym[k]->state = VS_ALIVE;
                else
                    g.sym[k]->state = VS_UNINIT;
            }
            uninit_guard_end(&g);
            break;
        }
        case MCN_WHILE: {
            struct mc_while *w = (struct mc_while *)n;
            if (g_warnings) {
                int bv = 0;
                if (bool_literal_value(w->cond, &bv) && !bv)
                    sema_warn(s, w->cond->loc, "condition is always false (loop body never runs)");
            }
            struct mc_type *ct = check_expr(s, w->cond);
            if (ct && !is_bool_type(ct)) sema_err(s, w->cond->loc, "while condition must be bool");
            struct loop_move_guard *guard = (struct loop_move_guard *)calloc(1, sizeof *guard);
            if (guard) loop_guard_snapshot(s, guard);
            /* 循环体可能一次都不执行 ⇒ 体内的赋值不保证发生（确定赋值分析） */
            struct uninit_guard ug;
            uninit_guard_begin(s->cur, &ug);
            s->in_loop++;
            check_stmt(s, w->body);
            s->in_loop--;
            for (int k = 0; k < ug.n; k++) ug.sym[k]->state = VS_UNINIT;
            uninit_guard_end(&ug);
            if (guard) { loop_guard_check(s, guard, n->loc, "while"); free(guard); }
            break;
        }
        case MCN_FOR: {
            struct mc_for *f = (struct mc_for *)n;
            /* 初始化里声明的变量**作用域限于该 for**（docs/04 §4.3）：没有独立
             * 作用域时 `for (s32 i…) {}` 之后 `return i;` 静默通过（与文档不符） */
            struct mc_scope forscope = {0};
            forscope.parent = s->cur;
            s->cur = &forscope;
            if (f->init) check_stmt(s, f->init);
            if (f->cond) {
                if (g_warnings) {
                    int bv = 0;
                    if (bool_literal_value(f->cond, &bv) && !bv)
                        sema_warn(s, f->cond->loc, "condition is always false (loop body never runs)");
                }
                struct mc_type *ct = check_expr(s, f->cond);
                if (ct && !is_bool_type(ct)) sema_err(s, f->cond->loc, "for condition must be bool");
            }
            if (f->step) check_expr(s, f->step);
            struct loop_move_guard *guard = (struct loop_move_guard *)calloc(1, sizeof *guard);
            if (guard) loop_guard_snapshot(s, guard);
            /* 初始化式**总会执行**（快照在它之后）；循环体/步进可能不执行 ⇒ 不计为确定赋值 */
            struct uninit_guard ug;
            uninit_guard_begin(s->cur, &ug);
            s->in_loop++;
            check_stmt(s, f->body);
            s->in_loop--;
            for (int k = 0; k < ug.n; k++) ug.sym[k]->state = VS_UNINIT;
            uninit_guard_end(&ug);
            if (guard) { loop_guard_check(s, guard, n->loc, "for"); free(guard); }
            scope_leave(s, &forscope);
            break;
        }
        case MCN_FOREACH: {
            struct mc_foreach *f = (struct mc_foreach *)n;
            /* 元素变量是「每次迭代的独立局部量」（docs/04 §4.3.3）⇒ 作用域限于该 loop */
            struct mc_scope fescope = {0};
            struct mc_sym *elem_sym = NULL;   /* 每轮的循环变量（消费时按值拥有元素） */
            fescope.parent = s->cur;
            s->cur = &fescope;
            if (f->var && f->var->kind == MCN_VAR_DECL) {
                struct mc_vardecl *v = (struct mc_vardecl *)f->var;
                resolve_type(s, v->type);
                mc_src_loc vloc = v->name_loc.line ? v->name_loc : v->base.loc;
                warn_shadow_var(s, s->cur, v->name, vloc);
                struct mc_sym *sym = new_sym(SYM_VAR, v->name);
                sym->type = v->type;
                sym->decl_loc = vloc;
                sym->is_iter = 1;
                add_sym(s->cur, sym);
                elem_sym = sym;
            }
            struct mc_type *ct = check_expr(s, f->col);
            /* `move` 的操作数**数组 place**（设计 §3）
             * List / 接口 / 非数组 → 可操作错误；对临时数组写 move 无意义但也接受（同样按值消费） */
            int iter_move_bad = 0;
            if (f->iter_move) {
                if (!ct || ct->tkind != MT_ARRAY) {
                    sema_err(s, f->col->loc,
                             "move requires an array value; iterate a List by reference");
                    iter_move_bad = 1;
                } else if (!expr_is_temp_array(s, f->col) &&
                           f->col->kind != MCN_IDENT && f->col->kind != MCN_MEMBER &&
                           f->col->kind != MCN_INDEX && f->col->kind != MCN_CAST) {
                    sema_err(s, f->col->loc,
                             "move requires an array variable or field (a place), not a computed value");
                    iter_move_bad = 1;
                }
            }
            /* 集合是**声明了 iteration 的类**→ 归一成对该类迭代协议的调用：
             * `foreach (T x in coll)` ⟺ `foreach (T x in coll.__iteration())`
             * 归一放在 sema（此时类型已知），codegen 的 foreach 只处理数组，无需改动
             * 虚分派由 codegen 按成员调用的既有机制给出（接口静态类型 → 虚表槽 `__iteration`） */
            struct mc_type *ctr = (struct mc_type *)ref_target(ct);   /* `Iterable<s32>&` → `Iterable<s32>` */
            if (ctr && ctr->tkind == MT_PRIMARY && ctr->name && !is_basic_name(ctr->name)) {
                struct mc_sym *cs = class_sym_of_type(s, ctr);
                struct mc_class *cc = cs ? (struct mc_class *)cs->node : NULL;
                struct mc_member *iter = NULL;
                struct mc_class *iter_owner = NULL;             /* 声明 iteration 的类/接口 */
                const struct mc_ident *iter_iface = NULL;       /* 若来自接口：那条 implements 项 */
                for (struct mc_class *k = cc; k; k = class_parent_view(s, k)) {
                    for (const struct mc_node *m = k->members; m; m = m->next)
                        if (m->kind == MCN_ITERATION) {
                            iter = (struct mc_member *)m; iter_owner = k;
                            /* 声明在泛型接口自身上（静态类型 `Iterable<s32>`）：用静态类型的实参替换 */
                            if (k->generics && ct->generics)
                                iter_iface = (const struct mc_ident *)0x1;   /* 标记：用静态类型替换 */
                            break;
                        }
                    if (iter) break;
                    /* 接口：`implements` 链上找 iteration 声明 */
                    for (const struct mc_node *im = k->implements; im; im = im->next) {
                        struct mc_class *ic = class_of_iface_ref(s, im);
                        if (!ic) continue;
                        for (const struct mc_node *m = ic->members; m; m = m->next)
                            if (m->kind == MCN_ITERATION) {
                                iter = (struct mc_member *)m; iter_owner = ic;
                                iter_iface = (im->kind == MCN_IDENT) ? (const struct mc_ident *)im : NULL;
                                break;
                            }
                        if (iter) break;
                    }
                    if (iter) break;
                }
                if (iter) {
                    /* 合成 `coll.__iteration()` 调用节点替换集合表达式 */
                    struct mc_memberx *mem = (struct mc_memberx *)mk_node(MCN_MEMBER);
                    mem->obj = f->col;
                    mem->name = (char *)"__iteration";
                    mem->name_loc = f->col->loc;
                    struct mc_call *call = (struct mc_call *)mk_node(MCN_CALL);
                    call->fn = (struct mc_node *)mem;
                    call->base.loc = f->col->loc;
                    /* 盖章**实际元素类型**：接口声明的 `iteration T` 里 T 是类型参数，按
                     * `implements I<s32>` 的实参替换成 s32；按 8 字节读 4 字节数组
                     * （读出 0x800000007）；替换走 iface_subst_type（与接口方法签名同源） */
                    if (ct && ct->tkind == MT_ARRAY && ct->elem) call->iter_elem = ct->elem;
                    else if (iter->type) call->iter_elem = iter->type;
                    /* 元素类型若仍是**类型参数**，按实参替换成具体类型（元素宽度按 8 字节算，
                     * 遍历 s32[] 会读到 0x800000007 这类垃圾）；实参来源有三种：
                     *   ① 集合静态类型自带（`Iterable<s32> it` / `Iterable<s32>& it`）
                     *   ② implements 项（`class Bag implements Iterable<s32>`）
                     *   ③ 无需替换（非泛型） */
                    if (call->iter_elem && iter_owner && iter_owner->generics) {
                        const struct mc_node *sp = iter_owner->generics->params;
                        const struct mc_node *sa = NULL;
                        struct mc_type *ctg = (ctr && ctr->generics) ? ctr : ct;
                        if (ctg && ctg->generics) sa = ctg->generics->params;
                        else if (iter_iface && iter_iface != (const struct mc_ident *)0x1 && iter_iface->generics)
                            sa = iter_iface->generics->params;
                        if (sa) {
                            struct mc_type *sub = subst_type(call->iter_elem, sp, sa);
                            if (sub) call->iter_elem = sub;
                        }
                    }
                    f->col = (struct mc_node *)call;
                    /* 元素类型以 iteration 声明为准（实现体返回 T[]，sema 已校验一致） */
                    struct mc_type *declared = iter->type;
                    ct = check_expr(s, f->col);
                    /* 元素类型以 iteration 声明为准；泛型接口的 `iteration T` 里 T 是**类型参数**
                     * （声明在接口上），与实现类实际返回的 `s32[]` 不可直接比 ⇒ 只有「声明方非
                     * 泛型类型参数」时才比对（类型参数的具体化由实现类的 override 保证） */
                    int declared_is_param = declared && declared->tkind == MT_PRIMARY && declared->name &&
                        is_type_param_of_any(cc, declared->name);
                    if (ct && ct->tkind == MT_ARRAY && declared && !declared_is_param && ct->elem && !type_eq(ct->elem, declared))
                        sema_err(s, f->col->loc,
                                 "iteration of '%s' declares element type '%s' but returns '%s[]'",
                                 cc ? cc->name : "?", type_str(declared), type_str(ct->elem));
                } else {
                    sema_err(s, f->col->loc,
                             "foreach collection must be an array or an iterable class "
                             "(class '%s' declares no 'iteration')", ctr->name);
                }
            }
            if (ct && ct->tkind != MT_ARRAY) {
                if (!(ctr && ctr->tkind == MT_PRIMARY && ctr->name && !is_basic_name(ctr->name)))
                    sema_err(s, f->col->loc, "foreach collection must be an array");
            } else if (ct && ct->elem && f->var && f->var->kind == MCN_VAR_DECL) {
                /* 元素变量类型与数组元素类型**一致**：完全不校验时，
                 * `foreach (s64 v in s32[])` 会按 8 字节读 4 字节元素 ⇒ 静默越界读数
                 * （[1,2] 读成 8589934593 之类的垃圾）；不做隐式转换 ——
                 * 更宽类型在循环体内显式转换 */
                struct mc_vardecl *v = (struct mc_vardecl *)f->var;
                /* 允许**无需显式转换**的数值转换（整型加宽、整数→浮点、f32↔f64，
                 * 与 docs/02 §7 的隐式转换规则一致；码生按元素宽度正确转换 ✓，
                 * 既有夹具 `float_conv_elem` 就依赖 f32[] → f64 变量 ✓）
                 * 但拒绝其它不匹配（如类元素 → 标量变量、浮点元素 → 整型变量），
                 * 这类情况元素值的解释方式无定义 */
                if (v->type && !type_eq(v->type, ct->elem)) {
                    int ok = 0;
                    if (v->type->tkind == MT_PRIMARY && ct->elem->tkind == MT_PRIMARY && v->type->name &&
                        ct->elem->name) {
                        int vi = is_integer_name(v->type->name), vf = is_float_name(v->type->name);
                        int ei = is_integer_name(ct->elem->name), ef = is_float_name(ct->elem->name);
                        /* 浮点元素 → 整型变量需要**显式转换**（docs/02 §7），这里不放行 */
                        ok = (vi && ei) || (vf && ei) || (vf && ef);
                    }
                    if (!ok)
                        sema_err(s, v->base.loc,
                                 "foreach element type '%s' cannot read array element type '%s' "
                                 "(needs an explicit conversion inside the loop)",
                                 type_str(v->type), type_str(ct->elem));
                }
            }
            /* 按值遍历
             * 消费 = `move <数组 place>`（标记其 moved，循环后使用报 moved）或集合本身是**临时数组**
             * （new 字面量 / 任意 new 数组 / 返回 fresh 堆数组的调用 —— 无需写 move）
             * 消费时循环变量**拥有**元素：拥有类元素可按值 move 给容器（如 names.add(i)），
             * 未转交的每轮结束由码生析构；借用时保持现状（元素不可 move 出、body 内写集合仍报借用冲突）
             * 标记在 loop_guard 快照之前完成：被消费的集合不再是「体内新移动」的告警对象 */
            int consume = 0;
            if (ct && ct->tkind == MT_ARRAY) {
                if (f->iter_move) {
                    if (!iter_move_bad) { move_array_place(s, f->col); consume = 1; }
                } else if (expr_is_temp_array(s, f->col)) {
                    consume = 1;
                }
            }
            if (consume && elem_sym && ct && ct->elem)
                elem_sym->owns = is_owning_type(s, ct->elem);
            struct loop_move_guard *guard = (struct loop_move_guard *)calloc(1, sizeof *guard);
            if (guard) {
                loop_guard_snapshot(s, guard);
                guard->drop_last_if_name = f->var && f->var->kind == MCN_VAR_DECL
                                         ? ((struct mc_vardecl *)f->var)->name : NULL;
            }
            /* Rust 式迭代借用：`foreach (x in coll)` 是对 coll 的**不可变借用**，
             * 循环体内写 coll（下标赋值 / 字段赋值 / 方法调用 / ++--）在借用期内非法
             * 只在集合是**本体变量**时检查（临时量、字面量无从写） */
            const struct mc_ident *borrow_id = (!consume && f->col->kind == MCN_IDENT)
                ? (const struct mc_ident *)f->col : NULL;
            const char *borrowed = NULL;
            if (borrow_id) {
                struct mc_sym *bs = find_sym(s->cur, borrow_id->name);
                if (bs && bs->kind == SYM_VAR) borrowed = bs->name;
            }
            if (borrowed && f->body) {
                struct iter_write_scan iw;
                memset(&iw, 0, sizeof iw);
                iw.name = borrowed;
                for (const struct mc_node *c = f->body; c && !iw.hit; c = c->next)
                    iter_scan_stmt(c, &iw);
                if (iw.hit) {
                    const char *how = strcmp(iw.msg, "method call") == 0 ? "a method that may modify it"
                                    : (strcmp(iw.msg, "borrow") == 0 ? "a mutable reference" : "a write");
                    sema_err(s, iw.loc,
                             "cannot modify '%s' while iterating over it (foreach takes an immutable borrow "
                             "of the collection, Rust-style): %s", borrowed, how);
                }
            }
            struct uninit_guard ug;
            uninit_guard_begin(s->cur, &ug);
            s->in_loop++;
            check_stmt(s, f->body);
            s->in_loop--;
            for (int k = 0; k < ug.n; k++) ug.sym[k]->state = VS_UNINIT;
            uninit_guard_end(&ug);
            if (guard) { loop_guard_check(s, guard, n->loc, "foreach"); free(guard); }
            scope_leave(s, &fescope);
            break;
        }
        case MCN_SWITCH: {
            struct mc_switch *sw = (struct mc_switch *)n;
            struct mc_type *swt = check_expr(s, sw->expr);
            /* --warnings：重复 case 常量值 / 重复 default */
            if (g_warnings && sw->cases) {
                long long seen_val[64];
                mc_src_loc seen_loc[64];
                int nseen = 0;
                int has_default = 0;
                for (struct mc_node *cs = sw->cases; cs; cs = cs->next) {
                    if (cs->kind != MCN_CASE) continue;
                    struct mc_case *c = (struct mc_case *)cs;
                    if (!c->value) {
                        if (has_default)
                            sema_warn(s, c->base.loc, "duplicate 'default' in switch");
                        has_default = 1;
                        continue;
                    }
                    long long v = 0;
                    if (!const_int_value(c->value, &v)) continue;
                    for (int k = 0; k < nseen; k++) {
                        if (seen_val[k] == v) {
                            sema_warn(s, c->value->loc,
                                      "duplicate case value %lld (previous at line %u)",
                                      v, seen_loc[k].line);
                            break;
                        }
                    }
                    if (nseen < 64) { seen_val[nseen] = v; seen_loc[nseen] = c->value->loc; nseen++; }
                }
            }
            /* --warnings：非空 case 体没有终止语句、且后面还有 case ⇒ 隐式贯穿
             * （语言是 C 式贯穿语义；空 case 体是正常的堆叠标签，不报） */
            if (g_warnings && sw->cases) {
                for (struct mc_node *cs = sw->cases; cs; cs = cs->next) {
                    if (cs->kind != MCN_CASE) continue;
                    struct mc_case *c = (struct mc_case *)cs;
                    if (!c->body || !cs->next) continue;
                    if (stmt_list_end_kind(c->body) != 0) continue;
                    sema_warn(s, cs->loc,
                              "case falls through to the next case (add 'break', 'return' or 'throw' "
                              "if unintended)");
                }
            }
            /* --warnings：枚举 switch 未覆盖全部常量且无 default */
            if (g_warnings && swt && swt->tkind == MT_PRIMARY && swt->name && !is_basic_name(swt->name)) {
                struct mc_sym *es = find_sym(s->global, swt->name);
                if (es && es->kind == SYM_CLASS && ((struct mc_class *)es->node)->ckind == MCK_ENUM) {
                    const struct mc_class *ec = (const struct mc_class *)es->node;
                    int has_default = 0;
                    for (struct mc_node *cs = sw->cases; cs; cs = cs->next)
                        if (cs->kind == MCN_CASE && !((struct mc_case *)cs)->value) has_default = 1;
                    if (!has_default) {
                        for (const struct mc_node *cm = ec->members; cm; cm = cm->next) {
                            if (cm->kind != MCN_ENUM_CONST) continue;
                            const struct mc_enum_const *k = (const struct mc_enum_const *)cm;
                            if (!k->name) continue;
                            int covered = 0;
                            for (struct mc_node *cs = sw->cases; cs && !covered; cs = cs->next) {
                                if (cs->kind != MCN_CASE) continue;
                                struct mc_case *c = (struct mc_case *)cs;
                                if (c->value && c->value->kind == MCN_MEMBER &&
                                    strcmp(((struct mc_memberx *)c->value)->name, k->name) == 0)
                                    covered = 1;
                            }
                            if (!covered)
                                sema_warn(s, sw->base.loc,
                                          "switch on enum '%s' does not handle constant '%s' (no default)",
                                          ec->name ? ec->name : "?", k->name);
                        }
                    }
                }
            }
            s->in_switch++;
            struct case_accum *acc = (struct case_accum *)calloc(1, sizeof *acc);
            /* 确定赋值：switch 之后的变量已初始化，当且仅当有 `default`
             * 且**每个 case 体**在落地/退出前都赋值（break/return/throw 均视为正常出口
             * 贯穿到下一 case 后再赋值按保守策略不算——报错只会偏保守） */
            struct uninit_guard ug;
            uninit_guard_begin(s->cur, &ug);
            unsigned char *case_ok = ug.n ? (unsigned char *)calloc((size_t)ug.n, 1) : NULL;
            for (int k = 0; k < ug.n; k++) case_ok[k] = 1;
            int sw_has_default = 0, sw_ncases = 0;
            for (struct mc_node *cs = sw->cases; cs; cs = cs->next)
                if (cs->kind == MCN_CASE) {
                    sw_ncases++;
                    if (!((struct mc_case *)cs)->value) sw_has_default = 1;
                }
            for (struct mc_node *cs = sw->cases; cs; cs = cs->next) {
                if (cs->kind != MCN_CASE) { check_stmt(s, cs); continue; }
                struct mc_case *c = (struct mc_case *)cs;
                if (c->value) check_expr(s, c->value);
                struct case_flow_guard *cg = (struct case_flow_guard *)calloc(1, sizeof *cg);
                if (cg) case_guard_snapshot(s, cg);
                /* 每个 case 都可能是入口 ⇒ 未初始化变量从「未初始化」开始分析 */
                for (int k = 0; k < ug.n; k++) ug.sym[k]->state = VS_UNINIT;
                int endk = stmt_list_end_kind(c->body);
                check_stmt_list(s, c->body);
                for (int k = 0; k < ug.n && case_ok; k++) {
                    int inited = ug.sym[k]->state != VS_UNINIT;
                    if (endk == 2) inited = 1;          /* return/throw：该路径不落到 switch 之后 */
                    if (!inited) case_ok[k] = 0;
                }
                for (int k = 0; k < ug.n; k++) ug.sym[k]->state = VS_UNINIT;   /* 下一 case 独立分析 */
                if (cg) {
                    if (endk == 1 && acc) case_accum_add(acc, s, cg);  /* break 出口：带到 switch 之后 */
                    if (endk != 0) case_guard_restore(s, cg);          /* 终止 case 不漏给后续 case */
                    free(cg);
                }
            }
            if (acc) { case_accum_apply_and_free(s, acc); free(acc); }
            for (int k = 0; k < ug.n; k++) {
                int ok = sw_has_default && sw_ncases > 0 && case_ok && case_ok[k];
                ug.sym[k]->state = ok ? VS_ALIVE : VS_UNINIT;
            }
            free(case_ok);
            uninit_guard_end(&ug);
            s->in_switch--;
            break;
        }
        case MCN_CASE: {
            /* 正常由 MCN_SWITCH 逐 case 处理（带出口类型累积）；这里只保底
             * （不应直接到达） */
            struct mc_case *c = (struct mc_case *)n;
            if (c->value) check_expr(s, c->value);
            check_stmt_list(s, c->body);
            break;
        }
        case MCN_RETURN: {
            struct mc_return *r = (struct mc_return *)n;
            if (r->value) {
                struct mc_type *vt = check_expr(s, r->value);
                if (s->cur_ret) {
                    if (type_is_void(s->cur_ret))
                        sema_err(s, r->base.loc, "void function cannot return a value");
                    else if (vt && !type_compatible(s, s->cur_ret, vt))
                        sema_err(s, r->base.loc, "return type mismatch: expected '%s', got '%s'",
                                 type_str(s->cur_ret), type_str(vt));
                    else if (vt)
                        check_const_fits(s, s->cur_ret, r->value, "return value");
                }
                /* 禁止跨函数返回定长栈数组：其存储在被调用方栈帧里，返回后即悬空 */
                if (s->cur_ret && s->cur_ret->tkind == MT_ARRAY &&
                    mc_expr_is_stack_array(s->root, s->cur_body, r->value))
                    sema_err(s, r->value->loc,
                             "cannot return a fixed-size stack array (its storage lives in this frame); "
                             "use a heap array ('new T[n]') or pass a reference");
                /* 返回所有权类型的 place → 所有权移出（`this.field` 即取得该字段） */
                if (is_owning_type(s, s->cur_ret))
                    move_place(s, r->value);
            } else {
                if (s->cur_ret && !type_is_void(s->cur_ret))
                    sema_err(s, r->base.loc, "return value required");
            }
            /* 双返回值：只用于 `iteration` 的 `return <数组>, <有效长度>;`
             * 第一个值是元素数组（普通 return 检查已覆盖），第二个是整数 */
            /* `iteration` 体**写双返回值**
             * 单返回值只能按数组头遍历，而容器的数组长度通常是**容量** —— 那是静默错误
             * 的来源，故只接受标准形式 */
            if (s->in_iteration && !r->value2 && r->value) {
                sema_err(s, r->base.loc,
                         "iteration must report the valid element count: "
                         "write 'return <array>, <valid_count>;' (强制双返回值；"
                         "单返回值会让 foreach 按**容量**遍历)");
                break;
            }
            if (r->value2) {
                /* `iteration` 体的返回类型是「元素类型的数组」（见 gen_iteration_member），
                 * 而普通函数也可能返回数组 ⇒ 光看 cur_ret 不够，用**独立标志**
                 * （s->in_iteration，由 check_func 按成员种类设置） */
                if (!s->in_iteration) {
                    sema_err(s, r->value2->loc,
                             "two-value return is only allowed in an 'iteration' body "
                             "('return <array>, <valid_count>;')");
                    break;
                }
                struct mc_type *ct = check_expr(s, r->value2);
                if (!ct || !(ct->tkind == MT_PRIMARY && ct->name && is_integer_name(ct->name)))
                    sema_err(s, r->value2->loc,
                             "iteration's second return value must be the valid element count (an integer), got '%s'",
                             type_str(ct));
            }
            /* 单个返回值在 iteration 体里**同样合法**（按数组头长度遍历）——
             * 现有 17 处实现无需任何改动 */
            break;
        }
        case MCN_THROW: {
            struct mc_throw *t = (struct mc_throw *)n;
            /* 规范：抛出的异常是类实例（所有权类型），**按值移动** → 抛出方交出所有权
             * `throw Ex;`（裸类型名）视为默认构造该异常类型 */
            int is_ctor = 0;
            if (t->value && t->value->kind == MCN_IDENT) {
                struct mc_ident *id = (struct mc_ident *)t->value;
                struct mc_sym *vs = find_sym(s->cur, id->name);
                if (vs && vs->kind == SYM_CLASS) {
                    struct mc_class *cc = (struct mc_class *)vs->node;
                    /* `throw Ex;` 选中 Ex 的无参构造器并盖章（mc_throw.resolved_ctor） */
                    struct call_choice ch;
                    int ok = resolve_ctor_call(s, cc, NULL, t->value->loc, NULL, NULL, 0, &ch);
                    if (ok) {
                        t->resolved_ctor = ch.member;
                        check_call_args(s, ch.params, NULL, t->value->loc, NULL, NULL);
                    }
                    is_ctor = 1;
                }
            }
            struct mc_type *vt = is_ctor ? NULL : check_expr(s, t->value);
            if (is_ctor) vt = mk_primary(((struct mc_ident *)t->value)->name);
            if (vt && is_owning_type(s, vt)) move_place(s, t->value);   /* 所有权移出给异常 */
            break;
        }
        case MCN_TRY: {
            {
                int ncatch = 0;
                for (const struct mc_node *cc = ((struct mc_try *)n)->catches; cc; cc = cc->next) ncatch++;
                if (ncatch > 64)
                    sema_err(s, n->loc, "too many catch clauses (%d > 64)", ncatch);
            }
            struct mc_try *t = (struct mc_try *)n;
            /* 确定赋值：try/catch 汇合 —— 落到 try 之后的路径都需已初始化：
             * 不终止的 try 体、每个不终止的 catch 体各自都要赋值；`finally` 里的赋值对
             * 所有路径都生效（finally 总执行） */
            struct uninit_guard ug;
            uninit_guard_begin(s->cur, &ug);
            unsigned char *try_init = ug.n ? (unsigned char *)calloc((size_t)ug.n, 1) : NULL;
            check_stmt(s, t->body);
            int try_term = stmt_terminates(t->body);
            for (int k = 0; k < ug.n; k++) try_init[k] = ug.sym[k]->state != VS_UNINIT;
            int ncatch = 0;
            for (struct mc_node *cc = t->catches; cc; cc = cc->next) ncatch++;
            unsigned char *catch_init = (ug.n && ncatch) ? (unsigned char *)calloc((size_t)(ug.n * ncatch), 1) : NULL;
            unsigned char catch_term[64];
            int ci = 0;
            for (struct mc_node *cc = t->catches; cc; cc = cc->next, ci++) {
                for (int k = 0; k < ug.n; k++) ug.sym[k]->state = VS_UNINIT;   /* 每个 handler 独立分析 */
                check_stmt(s, cc);
                if (ci < 64) catch_term[ci] = (unsigned char)(cc->kind == MCN_CATCH &&
                                                             stmt_terminates(((struct mc_catch *)cc)->body));
                if (catch_init && ci < 64)
                    for (int k = 0; k < ug.n; k++)
                        catch_init[ci * ug.n + k] = (unsigned char)(ug.sym[k]->state != VS_UNINIT);
            }
            unsigned char *fin_init = ug.n ? (unsigned char *)calloc((size_t)ug.n, 1) : NULL;
            if (t->finally_body) {
                for (int k = 0; k < ug.n; k++) ug.sym[k]->state = VS_UNINIT;
                check_stmt(s, t->finally_body);
                for (int k = 0; k < ug.n; k++) fin_init[k] = (unsigned char)(ug.sym[k]->state != VS_UNINIT);
            }
            for (int k = 0; k < ug.n; k++) {
                int any_path = 0, ok = 1;
                if (!try_term) { any_path = 1; ok = ok && try_init[k]; }
                for (int cj = 0; cj < ncatch && cj < 64; cj++) {
                    if (catch_term[cj]) continue;      /* 该 handler 不落地 ⇒ 不参与汇合 */
                    any_path = 1;
                    ok = ok && catch_init && catch_init[cj * ug.n + k];
                }
                if (fin_init[k]) { any_path = 1; ok = 1; }
                ug.sym[k]->state = (any_path && ok) ? VS_ALIVE : VS_UNINIT;
            }
            free(try_init); free(catch_init); free(fin_init);
            uninit_guard_end(&ug);
            /* --warnings：前面的 catch 已覆盖的类型（含 catch(...) 之后的所有 catch） */
            if (g_warnings && t->catches) {
                struct mc_type *ct[64];
                int catchall[64];
                int nc = 0;
                for (struct mc_node *cc = t->catches; cc && nc < 64; cc = cc->next) {
                    struct mc_catch *c = (struct mc_catch *)cc;
                    int wild = (c->type == NULL);
                    if (!wild && !c->type) continue;
                    for (int k = 0; k < nc; k++) {
                        int same = c->type && ct[k] && c->type->name && ct[k]->name &&
                                   strcmp(c->type->name, ct[k]->name) == 0;
                        if (catchall[k] || same || (c->type && ct[k] && type_is_subclass(s, c->type, ct[k]))) {
                            const char *jn = c->type && c->type->name ? c->type->name : "...";
                            const char *in = catchall[k] ? "catch (...)" :
                                              (ct[k] && ct[k]->name ? ct[k]->name : "?");
                            if (same)
                                sema_warn(s, cc->loc, "duplicate catch of '%s'", jn);
                            else
                                sema_warn(s, cc->loc,
                                          "catch of '%s' is unreachable because '%s' is caught earlier",
                                          jn, in);
                            break;
                        }
                    }
                    ct[nc] = c->type;
                    catchall[nc] = wild;
                    nc = nc + 1;
                }
            }
            break;
        }
        case MCN_CATCH: {
            struct mc_catch *c = (struct mc_catch *)n;
            if (c->type) {
                resolve_type(s, c->type);
                if (c->var) {
                    warn_shadow_var(s, s->cur, c->var, c->base.loc);
                    struct mc_sym *sym = new_sym(SYM_VAR, c->var);
                    sym->type = c->type;
                    sym->decl_loc = c->base.loc;
                    /* docs/04 §4.7：`catch (<类> v)` 按值接收异常对象并**拥有**它 ⇒ 声明为拥有变量，
                     * 于是 `throw v;`（重抛）是合法的所有权移出（码生同步清槽），作用域退出时也会释放 */
                    sym->owns = is_owning_type(s, c->type);
                    add_sym(s->cur, sym);
                }
            }
            check_stmt(s, c->body);
            break;
        }
        case MCN_CONSTRUCT: {
            /* `construct v1, v2, v3;` 是 `from` 体专用简写（规范 7.4）：
             * 只允许出现在 `from` 体里；普通函数里的「本类」返回语义不成立，
             * 不报错时 codegen 无从解析该节点 ⇒ 运行期段错误
             * （方法体内 `construct` 且返回值被使用 ⇒ segfault） */
            struct mc_construct *c = (struct mc_construct *)n;
            if (!s->in_from)
                sema_err(s, c->base.loc,
                         "construct is only allowed inside a 'from' body (规范 7.4: "
                         "`construct v1, v2, v3;` is shorthand for `return new <this class>(v1, v2, v3);`)");
            /* 解析本类构造器并盖章（mc_construct.resolved_ctor）
             * 多候选时按实参静态类型选（此时实参已求值一次）；单候选直接盖章
             * 类未声明构造器 = 隐式无参（保持 NULL） */
            int ctor_args_evaluated = 0;
            if (s->cur_class) {
                int ndecl = 0;
                for (const struct mc_node *mm = s->cur_class->members; mm; mm = mm->next)
                    if (mm->kind == MCN_CONSTRUCTOR) ndecl++;
                if (ndecl >= 2) {
                    struct call_choice ch;
                    if (resolve_ctor_call(s, s->cur_class, c->args, c->base.loc, NULL, NULL, 0, &ch))
                        c->resolved_ctor = ch.member;
                    ctor_args_evaluated = ch.args_evaluated;
                } else if (ndecl == 1) {
                    for (const struct mc_node *mm = s->cur_class->members; mm; mm = mm->next)
                        if (mm->kind == MCN_CONSTRUCTOR) {
                            c->resolved_ctor = mm;
                            ((struct mc_member *)mm)->used = 1;   /* --gc：construct 调用构造器 */
                            break;
                        }
                }
            }
            for (struct mc_node *a = c->args; a; a = a->next) {
                if (a->kind == MCN_IDENT) {
                    struct mc_ident *id = (struct mc_ident *)a;
                    struct mc_sym *sym = find_sym(s->cur, id->name);
                    if (!sym && !(s->cur_class && find_class_member(s, s->cur_class, id->name, NULL)))
                        sema_err(s, a->loc, "construct arg '%s' is not a field or in scope", id->name);
                } else if (!ctor_args_evaluated) {
                    check_expr(s, a);
                }
            }
            break;
        }
        case MCN_EXPR_STMT: {
            struct mc_stmtexpr *e = (struct mc_stmtexpr *)n;
            /* --warnings：**没有副作用**的表达式语句（`x + 1;` / `flag;` / `a.b;`）几乎总是笔误
             * （想写赋值/调用却漏了）；调用/new/赋值/自增自减视为有副作用，不告警 */
            if (g_warnings && e->expr) {
                int no_effect = 0;
                switch (e->expr->kind) {
                    case MCN_INT_LIT: case MCN_FLOAT_LIT: case MCN_CHAR_LIT:
                    case MCN_STRING_LIT: case MCN_BOOL_LIT:
                    case MCN_IDENT: case MCN_BINARY: case MCN_TERNARY:
                    case MCN_CAST: case MCN_MEMBER: case MCN_INDEX: case MCN_THIS:
                        no_effect = 1;
                        break;
                    case MCN_UNARY: case MCN_POSTFIX: {
                        /* 自增/自减有副作用；其余一元运算（负号、取反、!）没有 */
                        const struct mc_unary *u = (const struct mc_unary *)e->expr;
                        if (u->op != OP_INC && u->op != OP_DEC) no_effect = 1;
                        break;
                    }
                    default: break;
                }
                if (no_effect) sema_warn(s, e->expr->loc, "expression statement has no effect");
            }
            check_expr(s, e->expr);
            break;
        }
        case MCN_BREAK:
            if (s->in_loop == 0 && s->in_switch == 0)
                sema_err(s, n->loc, "'break' used outside a loop or switch");
            break;
        case MCN_CONTINUE:
            if (s->in_loop == 0)
                sema_err(s, n->loc, "'continue' used outside a loop");
            break;
        case MCN_INLINE_ASM:
            /* 原始汇编文本由码生解析重写、由汇编器校验；语义检查无表达式/声明 */
            break;
        default:
            sema_err(s, n->loc, "unexpected statement node");
            break;
    }
}

/* ---------- 函数体检查 ---------- */
/* 语句是否**一定**以 return/throw/无限循环结束（保守：不确定就返回 0，宁可不报） */
static int stmt_terminates(const struct mc_node *n);
static int loop_has_break_out(const struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_BREAK: return 1;
        /* 语句**列表**：逐条检查 —— 只递归第一条语句时，
         * `while (true) { ssize n = read(...); if (n <= 0) break; }` 漏掉 break
         * ⇒ 循环后的代码被误报「unreachable code」（stdlib 自检抓到） */
        case MCN_BLOCK: {
            for (const struct mc_node *st = ((const struct mc_block *)n)->body; st; st = st->next)
                if (loop_has_break_out(st)) return 1;
            return 0;
        }
        case MCN_IF: {
            const struct mc_if *i = (const struct mc_if *)n;
            return loop_has_break_out(i->then_body) || loop_has_break_out(i->else_body);
        }
        case MCN_TRY: {
            const struct mc_try *t = (const struct mc_try *)n;
            if (loop_has_break_out(t->body)) return 1;
            for (const struct mc_node *c = t->catches; c; c = c->next)
                if (c->kind == MCN_CATCH && loop_has_break_out(((const struct mc_catch *)c)->body))
                    return 1;
            return loop_has_break_out(t->finally_body);
        }
        default: return 0;   /* 嵌套循环/switch 的 break 属于它们自己 */
    }
}
static int stmt_terminates(const struct mc_node *n)
{
    if (!n) return 0;
    switch (n->kind) {
        case MCN_RETURN: case MCN_THROW: case MCN_BREAK: case MCN_CONTINUE: return 1;
        case MCN_BLOCK: {
            const struct mc_block *b = (const struct mc_block *)n;
            for (const struct mc_node *st = b->body; st; st = st->next)
                if (stmt_terminates(st)) return 1;
            return 0;
        }
        case MCN_IF: {
            const struct mc_if *i = (const struct mc_if *)n;
            return i->else_body && stmt_terminates(i->then_body) && stmt_terminates(i->else_body);
        }
        case MCN_WHILE: {
            const struct mc_while *w = (const struct mc_while *)n;
            int always = w->cond && w->cond->kind == MCN_BOOL_LIT &&
                         strcmp(((const struct mc_ident *)w->cond)->name, "true") == 0;
            return always && !loop_has_break_out(w->body);
        }
        case MCN_FOR: {
            const struct mc_for *f = (const struct mc_for *)n;
            int always = !f->cond ||
                         (f->cond->kind == MCN_BOOL_LIT &&
                          strcmp(((const struct mc_ident *)f->cond)->name, "true") == 0);
            return always && !loop_has_break_out(f->body);
        }
        default: return 0;
    }
}
static int is_void_ret(const struct mc_type *t)
{
    return !t || (t->tkind == MT_PRIMARY && t->name && strcmp(t->name, "void") == 0);
}
static void check_func_body(struct mc_sema *s, struct mc_node *params,
                            struct mc_node *body, struct mc_type *ret, mc_src_loc loc)
{
    struct mc_scope scope = {0};
    scope.parent = s->cur;
    s->cur = &scope;
    s->moved = NULL;   /* move 记账按函数隔离（本函数内已移出的 place 路径） */
    s->cur_ret = ret;
    for (const struct mc_node *p = params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        resolve_type(s, pa->type);
        if (pa->varargs && p->next)
            sema_err(s, pa->base.loc, "variadic parameter '%s' must be the last parameter (规范 6.4)",
                     pa->name ? pa->name : "?");
        struct mc_sym *sym = new_sym(SYM_VAR, pa->name);
        sym->is_param = 1;
        sym->decl_loc = pa->base.loc;
        /* 变参形参（规范 6.4）在函数体里就是 `T[]`（借用视图，由调用方在调用返回后释放） */
        sym->type = pa->varargs ? mk_array(pa->type) : pa->type;
        sym->owns = !pa->varargs && is_owning_type(s, pa->type);
        if (pa->is_final) sym->is_final = 1;   /* `final T& p`：不可变借用，只读 */
        add_sym(s->cur, sym);
    }
    {
        const struct mc_node *prev_body = s->cur_body;
        s->cur_body = body;
        check_body(s, body, ret);
        s->cur_body = prev_body;
    }
    /* 未使用的形参（--warnings）：名字以下划线开头视为有意忽略（惯例，不告警）
     * 接口方法声明（无方法体）不参与：形参是给实现类用的契约，天然"未使用" */
    for (struct mc_sym *ps = body ? scope.syms : NULL; ps; ps = ps->next) {
        if (!ps->is_param || ps->used || !ps->name) continue;
        if (ps->name[0] == '_') continue;
        sema_warn(s, ps->decl_loc, "unused parameter '%s'", ps->name);
    }
    /* 非 void 函数：保守判断「可达末尾仍无 return」→ 警告（缺 return 的返回值未定义）
     * **接口里的方法声明没有方法体**（规范 7.5：纯签名，由实现类提供），按「函数体缺 return」判会误报 ——
     * `public interface Collection<E> { usize size(); bool isEmpty(); }` 每个声明都会告警 */
    if (!is_void_ret(ret) && body) {
        const struct mc_node *bl = (body && body->kind == MCN_BLOCK)
                                 ? ((const struct mc_block *)body)->body : body;
        int falls = 1;
        for (const struct mc_node *st = bl; st; st = st->next)
            if (stmt_terminates(st)) { falls = 0; break; }
        if (falls) sema_warn(s, loc, "non-void function may fall off the end without returning a value");
    }
    scope_leave(s, &scope);
    while (s->moved) {   /* 释放本函数 move 记账 */
        struct mc_moved *m = s->moved;
        s->moved = m->next;
        free(m->path); free(m);
    }
    s->cur_ret = NULL;
}

static void check_func(struct mc_sema *s, struct mc_member *m)
{
    /* 泛型方法的类型参数与类的类型参数同时可见（方法体按声明形态检查） */
    struct mc_node *saved_tp = s->type_params;
    if (m->generics) s->type_params = param_chain_join(saved_tp, m->generics->params);
    /* iteration 的 `type` 是**元素类型**，实际返回的是它的数组：
     * 这里包一层，让 return 校验 / 所有权 / 逃逸分析都按 `T[]` 走 */
    struct mc_type *ret;
    if (m->base.kind == MCN_ITERATION && m->type) {
        struct mc_type *arr = (struct mc_type *)mk_node(MCN_TYPE);
        if (arr) {
            arr->tkind = MT_ARRAY;
            arr->elem = m->type;
            ret = arr;
        } else {
            ret = m->type;
        }
    } else {
        ret = m->type ? m->type : mk_primary("void");
    }
    int saved_vol = s->uses_volatile;
    s->uses_volatile = 0;
    int saved_static = s->in_static;
    s->in_static = (m->base.kind == MCN_METHOD && m->is_static) ? 1 : 0;
    resolve_type(s, ret);
    const char *pn = g_cur_fn_name, *pf = g_cur_fn_file;
    mc_src_loc pl = g_cur_fn_loc;
    /* 单态化实例的调用边用**声明名**（pick，非 pick$s32）：--gc 的名字级保留集合
     * 收的是类的成员名，实例名带 $实参 后缀匹配不上，实例体里的调用会被当死代码裁掉 */
    g_cur_fn_name = (s->inst_caller_name && s->inst_caller_name[0]) ? s->inst_caller_name
                  : (m->name && m->name[0]) ? m->name
                  : (m->base.kind == MCN_CONSTRUCTOR ? "<ctor>"
                  : (m->base.kind == MCN_DESTRUCTOR ? "<dtor>"
                  : (m->base.kind == MCN_TRANSFORM ? "transform"
                  : (m->base.kind == MCN_FROM ? "from" : "<fn>"))));
    g_cur_fn_file = (s->uctx && s->uctx->file) ? s->uctx->file : m->base.src_file;
    g_cur_fn_loc = m->base.loc;
    check_func_body(s, m->params, m->body, ret, m->base.loc);
    m->uses_volatile = s->uses_volatile;
    s->uses_volatile = saved_vol;
    s->in_static = saved_static;
    g_cur_fn_name = pn; g_cur_fn_file = pf; g_cur_fn_loc = pl;
    s->type_params = saved_tp;
}

/* 两个类型参数表拼接为只读链（浅拷贝节点）：泛型方法的约束/名字解析要同时看到
 * 类参数与自身参数；used 标记写在拷贝上（不对 --warnings 的类参数计数造成影响） */
static struct mc_node *param_chain_join(const struct mc_node *a, const struct mc_node *b)
{
    struct mc_node *head = NULL, **tail = &head;
    for (const struct mc_node *p = a; p; p = p->next) {
        if (p->kind != MCN_PARAM) continue;
        struct mc_param *n = (struct mc_param *)calloc(1, sizeof *n);
        if (!n) break;
        memcpy(n, p, sizeof *n);
        n->base.next = NULL;
        *tail = (struct mc_node *)n;
        tail = &n->base.next;
    }
    for (const struct mc_node *p = b; p; p = p->next) {
        if (p->kind != MCN_PARAM) continue;
        struct mc_param *n = (struct mc_param *)calloc(1, sizeof *n);
        if (!n) break;
        memcpy(n, p, sizeof *n);
        n->base.next = NULL;
        *tail = (struct mc_node *)n;
        tail = &n->base.next;
    }
    return head;
}

/* ---------- 泛型函数/方法的声明检查 ----------
 * 只查类型参数表与签名里的类型名；函数体留到实例化时按具体类型检查 */
static void check_generic_decl(struct mc_sema *s, struct mc_member *m)
{
    struct mc_node *saved_tp = s->type_params;
    if (m->generics) s->type_params = param_chain_join(saved_tp, m->generics->params);
    const char *fname = m->name ? m->name : "?";
    /* 入口不能带类型参数（不会有调用点能推断它） */
    if (!s->cur_class && m->name && strcmp(m->name, "main") == 0)
        sema_err(s, m->base.loc, "entry point 'main' cannot declare type parameters");
    /* 抽象/接口方法没有函数体 ⇒ 永远无法实例化 */
    if (!m->body)
        sema_err(s, m->base.loc,
                 "generic method '%s' must have a body (interface/abstract generic methods are not supported)",
                 fname);
    /* 方法类型参数与类类型参数同名：两者在同一方法体里同时可见，替换/约束无从区分
     * （泛型类的泛型方法：类参数在调用点由接收者绑定，方法参数由调用点绑定） */
    if (s->cur_class && s->cur_class->generics && m->generics)
        for (const struct mc_node *p = m->generics->params; p; p = p->next) {
            const struct mc_param *pa = (const struct mc_param *)p;
            if (pa->name && is_type_param_of_any(s->cur_class, pa->name)) {
                sema_err(s, pa->base.loc,
                         "type parameter '%s' of generic method '%s' shadows the type parameter of class "
                         "'%s' (rename one of them)", pa->name, fname,
                         s->cur_class->name ? s->cur_class->name : "?");
                m->generic_bad = 1;   /* 调用点只保留这条诊断，不再补推断失败 */
            }
        }
    /* 重复类型参数名（只看方法自己的参数表：类参数表在 check_class 里查） */
    if (m->generics)
        for (const struct mc_node *p1 = m->generics->params; p1; p1 = p1->next)
            for (const struct mc_node *p2 = p1->next; p2; p2 = p2->next)
                if (((const struct mc_param *)p1)->name && ((const struct mc_param *)p2)->name &&
                    strcmp(((const struct mc_param *)p1)->name, ((const struct mc_param *)p2)->name) == 0)
                    sema_err(s, p2->loc, "duplicate type parameter '%s' in function '%s'",
                             ((const struct mc_param *)p2)->name, fname);
    /* require 约束：名义类型、不重复、最多一个非接口要求（与泛型类同一口径） */
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        int non_iface = 0;
        struct mc_type *first_non_iface = NULL;
        for (const struct mc_node *b = pa->bounds; b; b = b->next) {
            struct mc_type *bt = (struct mc_type *)b;
            if (bt->tkind == MT_PTR || bt->tkind == MT_REF || bt->tkind == MT_ARRAY) {
                sema_err(s, bt->base.loc,
                         "requirement must be a class, interface, enum or basic type (got %s type)",
                         bt->tkind == MT_PTR ? "a pointer" : (bt->tkind == MT_REF ? "a reference" : "an array"));
                continue;
            }
            for (const struct mc_node *b2 = pa->bounds; b2 && b2 != b; b2 = b2->next) {
                const struct mc_type *bt2 = (const struct mc_type *)b2;
                if (bt2->tkind != MT_PRIMARY) continue;
                if (bound_nominal_same(s, bt, bt2)) {
                    sema_err(s, pa->base.loc, "duplicate requirement '%s' for type parameter '%s'",
                             bt->name, pa->name);
                    break;
                }
            }
            if (is_type_param(s, bt->name)) {
                sema_err(s, bt->base.loc,
                         "requirement '%s' is a type parameter; a requirement must be a named type "
                         "(class/interface/enum/basic type)", bt->name);
                continue;
            }
            struct mc_sym *cs = is_basic_name(bt->name) ? NULL : class_sym_of_type(s, bt);
            if (cs && cs->kind == SYM_CLASS) bt->resolved = (const struct mc_class *)cs->node;
            if (!is_basic_name(bt->name) && !cs) {
                sema_err(s, bt->base.loc, "unknown requirement '%s' for type parameter '%s'",
                         bt->name, pa->name);
                continue;
            }
            if (bound_is_iface(s, bt)) continue;
            if (non_iface) {
                char all[200];
                type_param_bounds_into(s, pa, all, sizeof all);
                sema_err(s, bt->base.loc,
                         "type parameter '%s' has more than one non-interface requirement ('%s' and '%s'); "
                         "at most one class/enum/basic type is allowed, interfaces are unlimited "
                         "(requirements: %s)",
                         pa->name, first_non_iface ? first_non_iface->name : "?", bt->name, all);
            } else {
                non_iface = 1;
                first_non_iface = bt;
            }
        }
    }
    /* 签名里的类型名：T 由 type_params 放行，其它未知类型在声明处报 */
    if (m->type) resolve_type(s, m->type);
    for (struct mc_node *p = m->params; p; p = p->next)
        resolve_type(s, ((struct mc_param *)p)->type);
    s->type_params = saved_tp;
}

static int annot_descends_from(struct mc_sema *s, const char *name, const char *builtin, int depth);
static struct mc_param *annot_param(struct mc_sema *s, const struct mc_annot_decl *ad, const char *pname, int depth);
static void check_annot_args(struct mc_sema *s, const struct mc_annot_decl *ad, const struct mc_annot_use *au);

/* ---------- 注解展开（@Getter / @Setter / @Data） ---------- */

/* 首字母大写（用于 getX / setX 命名） */
static char *capitalize(const char *s)
{
    size_t n = strlen(s);
    char *r = (char *)malloc(n + 1);
    for (size_t i = 0; i < n; i++) r[i] = s[i];
    r[0] = (char)toupper((unsigned char)r[0]);
    r[n] = '\0';
    return r;
}

/* 生成 getter：public <T> get<Name>() { return this.<field>; } */
static struct mc_member *make_getter(struct mc_member *field)
{
    struct mc_member *m = (struct mc_member *)mk_node(MCN_METHOD);
    m->base.loc = field->base.loc;
    m->access = MA_PUBLIC;
    m->type = field->type;
    char *cap = capitalize(field->name);
    size_t n = strlen(cap) + 4;
    m->name = (char *)malloc(n);
    snprintf(m->name, n, "get%s", cap);
    free(cap);

    struct mc_memberx *mem = (struct mc_memberx *)mk_node(MCN_MEMBER);
    mem->obj = mk_node(MCN_THIS);
    mem->name = field->name;
    struct mc_return *ret = (struct mc_return *)mk_node(MCN_RETURN);
    ret->value = (struct mc_node *)mem;
    struct mc_block *blk = (struct mc_block *)mk_node(MCN_BLOCK);
    blk->body = (struct mc_node *)ret;
    m->body = (struct mc_node *)blk;
    return m;
}

/* 生成 setter：public void set<Name>(<T> value) { this.<field> = value; } */
static struct mc_member *make_setter(struct mc_member *field)
{
    struct mc_member *m = (struct mc_member *)mk_node(MCN_METHOD);
    m->base.loc = field->base.loc;
    m->access = MA_PUBLIC;
    m->type = mk_primary("void");
    char *cap = capitalize(field->name);
    size_t n = strlen(cap) + 4;
    m->name = (char *)malloc(n);
    snprintf(m->name, n, "set%s", cap);
    free(cap);

    struct mc_param *p = (struct mc_param *)mk_node(MCN_PARAM);
    p->type = field->type;
    p->name = "value";
    m->params = (struct mc_node *)p;

    struct mc_memberx *mem = (struct mc_memberx *)mk_node(MCN_MEMBER);
    mem->obj = mk_node(MCN_THIS);
    mem->name = field->name;
    struct mc_ident *val = (struct mc_ident *)mk_node(MCN_IDENT);
    val->name = "value";
    struct mc_assign *as = (struct mc_assign *)mk_node(MCN_ASSIGN);
    as->l = (struct mc_node *)mem;
    as->r = (struct mc_node *)val;
    struct mc_stmtexpr *st = (struct mc_stmtexpr *)mk_node(MCN_EXPR_STMT);
    st->expr = (struct mc_node *)as;
    struct mc_block *blk = (struct mc_block *)mk_node(MCN_BLOCK);
    blk->body = (struct mc_node *)st;
    m->body = (struct mc_node *)blk;
    return m;
}

/* 检查类上的 @Getter/@Setter/@Data 注解，生成 getter/setter 附加到类成员末尾 */
static void expand_annotations(struct mc_sema *s, struct mc_class *c)
{
    int want_getter = 0, want_setter = 0;
    for (const struct mc_node *a = c->annot_uses; a; a = a->next) {
        struct mc_annot_use *au = (struct mc_annot_use *)a;
        if (!au->name || !annot_in_scope(s, au->name)) continue;
        /* 语义按**祖先链**判定（规范 15.1.1：extends 继承全部参数与语义） */
        if (annot_descends_from(s, au->name, "Getter", 0)) want_getter = 1;
        if (annot_descends_from(s, au->name, "Setter", 0)) want_setter = 1;
        if (annot_descends_from(s, au->name, "Data", 0)) { want_getter = 1; want_setter = 1; }
    }
    if (!want_getter && !want_setter) return;

    /* 找到成员链尾 */
    struct mc_node **tail = &c->members;
    while (*tail) tail = &(*tail)->next;

    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_FIELD) continue;
        struct mc_member *f = (struct mc_member *)m;
        if (want_getter) {
            struct mc_member *g = make_getter(f);
            *tail = (struct mc_node *)g; tail = &g->base.next;
        }
        if (want_setter && !f->is_final) {
            struct mc_member *st = make_setter(f);
            *tail = (struct mc_node *)st; tail = &st->base.next;
        }
    }
}

/* 成员形参类型 resolve 之后统一计算 sig_text
 * 泛型类按**声明**类型算（类型参数名参与签名，特化克隆原样复制），不按特化类型算
 * 这里的 resolve_type 是**静默**的（g_sema_quiet）：正式检查会在 check_func_body 里再解析
 * 一遍并在那一遍报诊断，同一个未知类型因此只报一次 */
static void compute_class_sigs(struct mc_sema *s, struct mc_class *c)
{
    struct mc_node *saved_tp = s->type_params;
    int saved_quiet = g_sema_quiet;
    s->type_params = c->generics ? c->generics->params : NULL;
    g_sema_quiet = 1;
    for (struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR) {
            struct mc_member *mm = (struct mc_member *)m;
            if (mm->sig_text) continue;
            struct mc_node *saved_mtp = s->type_params;
            if (mm->generics) s->type_params = param_chain_join(saved_mtp, mm->generics->params);
            for (struct mc_node *p = mm->params; p; p = p->next)
                resolve_type(s, ((struct mc_param *)p)->type);
            mm->sig_text = sig_key_of_params(mm->params);
            s->type_params = saved_mtp;
        } else if (m->kind == MCN_OVERRIDE) {
            struct mc_override *ov = (struct mc_override *)m;
            if (ov->sig_text) continue;
            for (struct mc_node *p = ov->params; p; p = p->next)
                resolve_type(s, ((struct mc_param *)p)->type);
            ov->sig_text = sig_key_of_params(ov->params);
        } else if (m->kind == MCN_ITERATION) {
            /* iteration 无用户形参：固定槽键 __iteration$0，签名文本按 "$0" 参与候选去重 */
            struct mc_member *im = (struct mc_member *)m;
            if (!im->sig_text) im->sig_text = strdup("$0");
        }
        /* 析构器至多一个、无参数：sig_text 保持 NULL（设计 §2 允许） */
    }
    g_sema_quiet = saved_quiet;
    s->type_params = saved_tp;
}

/* 全量签名预扫描（设计 §10.1）：check_top 按输入顺序逐类检查，而抽象实现/覆写/final/
 * 接口契约这些**跨类**判定需要祖先成员的 sig_text —— 子类先于祖先时祖先 sig 还是 NULL，
 * 当成通配则检查被绕过（顺序不同结果不同）；这里在 check_top 之前把所有本地类的
 * sig_text 算好：
 *  - 每个类按**自己的** base.src_file 切 unit ctx（可见性按声明文件解析）
 *  - 祖先先于子类（父类还没算完就等下一趟）；父链成环/父类未解析时直接算，不动点终止
 *  - 在注解展开之后调用（@Getter/@Setter 生成的方法也要有签名） */
static void inherit_parent_sigs(struct mc_sema *s, struct mc_class *c);

/* 预扫描里把泛型父类实参的类型解析盖章（静默）：父类视图的名字按类身份 mangle，
 * 解析前后取到的名字要一致，且后续算签名/对齐时父类实参已是解析结果 */
static void prescan_parent_args(struct mc_sema *s, struct mc_class *c)
{
    if (!c || !c->parent_generics) return;
    struct mc_node *saved_tp = s->type_params;
    int saved_quiet = g_sema_quiet;
    s->type_params = c->generics ? c->generics->params : NULL;
    g_sema_quiet = 1;
    for (struct mc_node *p = c->parent_generics->params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        if (pa->type) resolve_type(s, pa->type);
    }
    g_sema_quiet = saved_quiet;
    s->type_params = saved_tp;
}

static void prescan_signatures(struct mc_sema *s, const struct mc_node *root)
{
    int n = 0;
    for (const struct mc_node *it = root; it; it = it->next)
        if (it->kind == MCN_CLASS) n++;
    if (n == 0) return;
    struct mc_class **arr = (struct mc_class **)calloc((size_t)n, sizeof *arr);
    unsigned char *done = (unsigned char *)calloc((size_t)n, 1);
    if (!arr || !done) { free(arr); free(done); return; }
    int k = 0;
    for (const struct mc_node *it = root; it; it = it->next)
        if (it->kind == MCN_CLASS) arr[k++] = (struct mc_class *)it;
    struct unit_ctx *saved = s->uctx;
    int remaining = n;
    for (int pass = 0; pass <= n && remaining > 0; pass++) {
        int progress = 0;
        for (int i = 0; i < n; i++) {
            if (done[i]) continue;
            s->uctx = unit_get(s, &arr[i]->base, 0);
            struct mc_class *pc = class_parent(s, arr[i]);
            int wait = 0;
            if (arr[i]->parent && pc) {
                for (int j = 0; j < n; j++)
                    if (arr[j] == pc && !done[j]) { wait = 1; break; }
            }
            if (wait) continue;
            compute_class_sigs(s, arr[i]);
            prescan_parent_args(s, arr[i]);
            inherit_parent_sigs(s, arr[i]);
            done[i] = 1;
            remaining--;
            progress = 1;
        }
        if (!progress) break;   /* 成环：跳出后统一强制算完 */
    }
    for (int i = 0; i < n; i++) {   /* 环/相互依赖：直接算，保证没有 NULL 签名 */
        if (done[i]) continue;
        s->uctx = unit_get(s, &arr[i]->base, 0);
        compute_class_sigs(s, arr[i]);
        prescan_parent_args(s, arr[i]);
        inherit_parent_sigs(s, arr[i]);
    }
    s->uctx = saved;
    free(arr);
    free(done);
}

/* 两条 implements 项的类型实参列表是否相同（设计 §10.2 的「同一泛型接口多次实现」判定） */
static int iface_args_same(const struct mc_ident *a, const struct mc_ident *b)
{
    const struct mc_node *pa = (a && a->generics) ? a->generics->params : NULL;
    const struct mc_node *pb = (b && b->generics) ? b->generics->params : NULL;
    for (; pa && pb; pa = pa->next, pb = pb->next)
        if (!type_eq(((const struct mc_param *)pa)->type, ((const struct mc_param *)pb)->type))
            return 0;
    return !pa && !pb;
}

/* 设计 §10.6：签名上限（形参个数 / 签名文本长度）超限时**干净报错**
 * 签名缓冲是固定大小，超长会被截断成同一个键（静默错编）—— 这里在声明处拦住 */
#define SEMA_MAX_SIG_LEN 4096
static void check_signature_limits(struct mc_sema *s, struct mc_class *c)
{
    for (const struct mc_node *m = c->members; m; m = m->next) {
        const struct mc_node *params = NULL;
        if (m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR)
            params = ((const struct mc_member *)m)->params;
        else if (m->kind == MCN_OVERRIDE)
            params = ((const struct mc_override *)m)->params;
        else continue;
        int np = 0;
        for (const struct mc_node *p = params; p; p = p->next) np++;
        const char *sig = member_sig_text(m);
        if (np > SEMA_MAX_SIG_PARAMS)
            sema_err(s, m->loc, "method signature too long (%d parameters, limit %d)",
                     np, SEMA_MAX_SIG_PARAMS);
        else if (sig && strlen(sig) >= SEMA_MAX_SIG_LEN - 1)
            sema_err(s, m->loc, "method signature too long (%d bytes, limit %d)",
                     (int)strlen(sig), SEMA_MAX_SIG_LEN - 1);
    }
}

/* 成员声明检查：方法/构造器按 sig_text 允许重载
 * 字段、构造器、析构器、iteration、枚举常量与虚表槽仍须唯一
 * 注解生成的 getter/setter（expand_annotations 已先展开）与用户成员同等参与 */
static void check_member_uniqueness(struct mc_sema *s, struct mc_class *c)
{
    int niter = 0, ndtor = 0;
    const char *cn = c->name ? c->name : "?";
    /* 枚举类至多一个构造器（关联数据常量按它校验，枚举构造器不重载） */
    if (c->ckind == MCK_ENUM) {
        int nctor = 0;
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_CONSTRUCTOR && ++nctor > 1)
                sema_err(s, m->loc, "enum '%s' declares more than one constructor: "
                                    "enum constructors cannot be overloaded", cn);
    }
    for (struct mc_node *a = c->members; a; a = a->next) {
        if (a->kind == MCN_ITERATION) {
            if (++niter > 1)
                sema_err(s, a->loc,
                         "class '%s' declares more than one 'iteration' (a class can be iterated in exactly "
                         "one way; use one iteration returning an array of a composite element type)", cn);
            continue;
        }
        if (a->kind == MCN_DESTRUCTOR) {
            if (++ndtor > 1)
                sema_err(s, a->loc, "class '%s' declares more than one destructor (规范 7.6：一个类至多一个析构器)",
                         cn);
            continue;
        }
        if (a->kind == MCN_CONSTRUCTOR) {
            /* 构造器可重载；同参数列表（同 sig_text）仍重复声明 —— 符号相同 */
            for (struct mc_node *b = a->next; b; b = b->next) {
                if (b->kind != MCN_CONSTRUCTOR) continue;
                if (!sig_key_eq(member_sig_text(a), member_sig_text(b))) continue;
                sema_err(s, b->loc, "duplicate constructor in class '%s': "
                                    "the same parameter types are declared twice", cn);
                break;
            }
            continue;
        }
        if (a->kind != MCN_FIELD && a->kind != MCN_METHOD && a->kind != MCN_OVERRIDE &&
            a->kind != MCN_ENUM_CONST) continue;
        const char *an = cls_member_name(a);
        const char *ai = cls_member_iface_method(a);
        if ((!an || !an[0]) && !ai) continue;
        for (struct mc_node *b = a->next; b; b = b->next) {
            if (b->kind != MCN_FIELD && b->kind != MCN_METHOD && b->kind != MCN_OVERRIDE &&
                b->kind != MCN_ENUM_CONST) continue;
            const char *bn = cls_member_name(b);
            const char *bi = cls_member_iface_method(b);
            /* 枚举常量：同名即重复（原文案）；与字段/方法同名也算成员名冲突 */
            if ((a->kind == MCN_ENUM_CONST || b->kind == MCN_ENUM_CONST) &&
                an && bn && strcmp(an, bn) == 0) {
                if (a->kind == MCN_ENUM_CONST && b->kind == MCN_ENUM_CONST)
                    sema_err(s, b->loc, "duplicate enum constant '%s' in enum '%s'", bn, cn);
                else
                    sema_err(s, b->loc, "duplicate member '%s' in enum '%s'", bn, cn);
                break;
            }
            /* 字段 × 方法/override：不许同名（方法的调用名包括实现名与接口方法名） */
            int a_meth = (a->kind == MCN_METHOD || a->kind == MCN_OVERRIDE);
            int b_meth = (b->kind == MCN_METHOD || b->kind == MCN_OVERRIDE);
            int a_fld = (a->kind == MCN_FIELD), b_fld = (b->kind == MCN_FIELD);
            if ((a_fld && b_meth) || (b_fld && a_meth)) {
                const char *fname = a_fld ? an : bn;
                const char *mn = a_fld ? bn : an;
                const char *mi = a_fld ? bi : ai;
                if (fname && ((mn && strcmp(fname, mn) == 0) || (mi && strcmp(fname, mi) == 0))) {
                    sema_err(s, (a_fld ? b : a)->loc,
                             "duplicate member name '%s' in class '%s': a field and a method cannot share a name",
                             fname, cn);
                    break;
                }
                continue;
            }
            if (a_fld && b_fld) {
                if (an && bn && strcmp(an, bn) == 0) {
                    sema_err(s, b->loc, "duplicate field '%s' in class '%s'", bn, cn);
                    break;
                }
                continue;
            }
            /* 两条 override 实现**同一接口方法**（同 iface_method 同签名）：独占「twice」文案，
             * 不再叠加 duplicate method / virtual slot conflict */
            if (a->kind == MCN_OVERRIDE && b->kind == MCN_OVERRIDE && ai && bi &&
                strcmp(ai, bi) == 0 && sig_key_eq(member_sig_text(a), member_sig_text(b))) {
                const struct mc_override *ovb = (const struct mc_override *)b;
                if (ovb->iface)
                    sema_err(s, b->loc, "class '%s' implements interface method '%s::%s' twice "
                                        "(at most one 'override' per interface method)", cn, ovb->iface, bi);
                else
                    sema_err(s, b->loc, "class '%s' implements interface method '%s' twice "
                                        "(at most one 'override' per interface method)", cn, bi);
                break;
            }
            /* 静态方法 × 实例方法/override：同名一律禁止（不区分签名；含接口方法名） */
            {
                int a_st = (a->kind == MCN_METHOD && ((const struct mc_member *)a)->is_static);
                int b_st = (b->kind == MCN_METHOD && ((const struct mc_member *)b)->is_static);
                int a_inst = (a->kind == MCN_METHOD && !a_st) || a->kind == MCN_OVERRIDE;
                int b_inst = (b->kind == MCN_METHOD && !b_st) || b->kind == MCN_OVERRIDE;
                if ((a_st || b_st) && (a_inst || b_inst)) {
                    int clash = (an && bn && strcmp(an, bn) == 0) ||
                                (an && bi && strcmp(an, bi) == 0) ||
                                (ai && bn && strcmp(ai, bn) == 0) ||
                                (ai && bi && strcmp(ai, bi) == 0);
                    if (clash) {
                        sema_err(s, b->loc,
                                 "duplicate member name '%s' in class '%s': a static method and an instance "
                                 "method cannot share a name (even with different parameter types)",
                                 a_st ? (an ? an : "?") : (bn ? bn : "?"), cn);
                        break;
                    }
                }
            }
            /* 方法 × 方法/override：同名且同签名 = 重复声明（返回类型不参与签名） */
            if (an && bn && strcmp(an, bn) == 0 &&
                sig_key_eq(member_sig_text(a), member_sig_text(b))) {
                sema_err(s, b->loc, "duplicate method '%s' in class '%s': the same parameter types are "
                                    "declared twice (return type is not part of the overload signature)",
                         bn, cn);
                break;
            }
            /* 槽键重复（例：普通方法 f(s32) 与 override I::f g(s32) 占同一虚表槽） */
            {
                char *ka = member_slot_key(a), *kb = member_slot_key(b);
                int clash = (ka && kb && strcmp(ka, kb) == 0);
                if (clash) sema_err(s, a->loc, "virtual slot conflict in class '%s': '%s' is declared twice",
                                    cn, ka);
                free(ka); free(kb);
                if (clash) break;
            }
        }
    }
}

/* ---------- 类检查 ---------- */
/* 规范 7.10：`super(...)` 是**构造器**第一条语句（普通方法里 `super.m()` 不受此约束）
 * 不写时隐式调用父类无参构造器；父类没有可访问的无参构造器时编译期报错
 * 在字段初始化式插入之前调用（见下方 check_class 里的合成处）；合成出的
 * `this.<字段> = <初值>;` 会被当作首句而误报 */
static void check_ctor_super(struct mc_sema *s, struct mc_class *c, struct mc_member *ctor)
{
    struct mc_class *pc = class_parent_view(s, c);
    struct mc_call *sc = ctor_first_super(ctor->body);
    struct mc_call *late = ctor_late_super(ctor->body);
    if (late && (!sc || (struct mc_node *)late != (struct mc_node *)sc)) {
        sema_err(s, late->base.loc, "'super(...)' must be the first statement of the constructor");
        return;
    }
    if (!sc && pc) {
        /* 隐式 super()：父类有**可访问的无参构造器**（父类未声明构造器 = 隐式无参）
         * 父类可重载，按 sig_text == "$0" 找那个无参构造器（未算过的就地按形参个数判） */
        int ndecl = 0, found = 0;
        const struct mc_member *found_ctor = NULL;
        for (const struct mc_node *mm = pc->members; mm; mm = mm->next) {
            if (mm->kind != MCN_CONSTRUCTOR) continue;
            ndecl++;
            if (!member_visible_from(s, pc, mm)) continue;
            const struct mc_member *cm = (const struct mc_member *)mm;
            int no_args;
            if (cm->sig_text) no_args = (strcmp(cm->sig_text, "$0") == 0);
            else no_args = (cm->params == NULL);
            if (no_args) { found = 1; found_ctor = cm; break; }
        }
        if (found_ctor) ((struct mc_member *)found_ctor)->used = 1;   /* 隐式 super() 调用父类构造器 */
        if (ndecl > 0 && !found)
            sema_err(s, ctor->base.loc,
                     "base class '%s' has no default (no-argument) constructor; call 'super(...)' explicitly",
                     pc->name);
    }
}

/* `this.<field> = …` 是否出现在语句链里（构造器对 final 字段的初始化检查用
 * 保守判定：任意分支里出现一次就算已初始化——只抓「完全没写」这类真错误） */
static int expr_assigns_this_field(const struct mc_node *e, const char *field)
{
    if (!e || e->kind != MCN_ASSIGN) return 0;
    const struct mc_assign *a = (const struct mc_assign *)e;
    if (!a->l || a->l->kind != MCN_MEMBER) return 0;
    const struct mc_memberx *lm = (const struct mc_memberx *)a->l;
    return lm->obj && lm->obj->kind == MCN_THIS && lm->name && strcmp(lm->name, field) == 0;
}

static int stmt_assigns_this_field(const struct mc_node *n, const char *field)
{
    for (; n; n = n->next) {
        switch (n->kind) {
            case MCN_ASSIGN:
                if (expr_assigns_this_field(n, field)) return 1;
                break;
            case MCN_EXPR_STMT:
                if (expr_assigns_this_field(((const struct mc_stmtexpr *)n)->expr, field)) return 1;
                break;
            case MCN_BLOCK:
                if (stmt_assigns_this_field(((const struct mc_block *)n)->body, field)) return 1;
                break;
            case MCN_IF: {
                const struct mc_if *i = (const struct mc_if *)n;
                if (stmt_assigns_this_field(i->then_body, field)) return 1;
                if (stmt_assigns_this_field(i->else_body, field)) return 1;
                break;
            }
            case MCN_WHILE:
                if (stmt_assigns_this_field(((const struct mc_while *)n)->body, field)) return 1;
                break;
            case MCN_FOR: {
                const struct mc_for *f = (const struct mc_for *)n;
                if (stmt_assigns_this_field(f->init, field)) return 1;
                if (stmt_assigns_this_field(f->body, field)) return 1;
                if (stmt_assigns_this_field(f->step, field)) return 1;
                break;
            }
            case MCN_FOREACH:
                if (stmt_assigns_this_field(((const struct mc_foreach *)n)->body, field)) return 1;
                break;
            case MCN_SWITCH: {
                const struct mc_switch *sw = (const struct mc_switch *)n;
                for (const struct mc_node *c = sw->cases; c; c = c->next)
                    if (c->kind == MCN_CASE &&
                        stmt_assigns_this_field(((const struct mc_case *)c)->body, field))
                        return 1;
                break;
            }
            case MCN_TRY: {
                const struct mc_try *t = (const struct mc_try *)n;
                if (stmt_assigns_this_field(t->body, field)) return 1;
                for (const struct mc_node *c = t->catches; c; c = c->next)
                    if (c->kind == MCN_CATCH &&
                        stmt_assigns_this_field(((const struct mc_catch *)c)->body, field))
                        return 1;
                if (stmt_assigns_this_field(t->finally_body, field)) return 1;
                break;
            }
            default: break;
        }
    }
    return 0;
}

/* 字段初始化式 → 构造器体开头的 `this.<字段> = <初值>;` 语句链（规范未定义字段初始化式
 * 「类至多一个构造器」时期整条链只建一份就插进唯一构造器）
 * 方法/构造器可重载后**每个构造器各需一份独立链** —— 共享同一条链会让前一个构造器的
 * `next` 被后一个覆盖，语句落到错误的构造器里；f->init 表达式节点可复用，语句节点重建 */
static struct mc_node *build_field_init_stores(struct mc_class *c)
{
    struct mc_node *stores = NULL, *stail = NULL;
    for (const struct mc_node *fm = c->members; fm; fm = fm->next) {
        if (fm->kind != MCN_FIELD) continue;
        struct mc_member *f = (struct mc_member *)fm;
        if (!f->init) continue;
        struct mc_memberx *lhs = (struct mc_memberx *)mk_node(MCN_MEMBER);
        lhs->base.loc = f->base.loc;
        lhs->obj = mk_node(MCN_THIS);
        lhs->name = f->name;
        struct mc_assign *asn = (struct mc_assign *)mk_node(MCN_ASSIGN);
        asn->base.loc = f->base.loc;
        asn->op = OP_ASSIGN;
        asn->l = (struct mc_node *)lhs;
        asn->r = f->init;
        /* 语句级赋值在 AST 里包一层 MCN_EXPR_STMT（parser 就是这么做表达式语句的） */
        struct mc_stmtexpr *ex = (struct mc_stmtexpr *)mk_node(MCN_EXPR_STMT);
        ex->base.loc = f->base.loc;
        ex->expr = (struct mc_node *)asn;
        if (stail) stail->next = (struct mc_node *)ex; else stores = (struct mc_node *)ex;
        stail = (struct mc_node *)ex;
    }
    return stores;
}

/* 父类实参是否满足父类类型参数的要求：具体类型走 type_arg_satisfies
 * 当前上下文的类型参数 T 按其 require 列表判定（T require Derived 满足父类的 require Base） */
static int parent_type_arg_ok(struct mc_sema *s, const struct mc_class *child,
                              const struct mc_type *at, const struct mc_type *bt)
{
    if (type_arg_satisfies(s, at, bt)) return 1;
    if (!at || !at->name || !type_has_active_type_param(s, at) || !is_type_param(s, at->name)) return 0;
    const struct mc_param *cp = NULL;
    for (const struct mc_node *p = child && child->generics ? child->generics->params : NULL; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (pa->name && strcmp(pa->name, at->name) == 0) { cp = pa; break; }
    }
    if (!cp) return 0;
    for (const struct mc_node *b = cp->bounds; b; b = b->next) {
        const struct mc_type *cb = (const struct mc_type *)b;
        if (!cb || !cb->name || !bt || !bt->name) continue;
        if (strcmp(cb->name, bt->name) == 0) return 1;
        if (cb->resolved && bt->resolved && cb->resolved == bt->resolved) return 1;
        if (is_subclass(s, cb->name, bt->name)) return 1;
        if (implements_interface(s, cb->name, bt->name)) return 1;
        struct mc_sym *bc = class_sym_of_type(s, bt);
        struct mc_sym *ccs = class_sym_of_type(s, cb);
        if (bc && bc->kind == SYM_CLASS && ccs && ccs->kind == SYM_CLASS &&
            ((const struct mc_class *)bc->node)->ckind == MCK_INTERFACE &&
            ((const struct mc_class *)ccs->node)->ckind == MCK_INTERFACE &&
            iface_extends(s, (struct mc_class *)ccs->node, bt->name, 0)) return 1;
    }
    return 0;
}

/* 两个形参表的类型是否一致（覆盖匹配用；varargs 标记须相同） */
static int params_types_equal(const struct mc_node *a, const struct mc_node *b)
{
    for (; a && b; a = a->next, b = b->next) {
        const struct mc_param *pa = (const struct mc_param *)a;
        const struct mc_param *pb = (const struct mc_param *)b;
        if (pa->varargs != pb->varargs) return 0;
        /* 类身份也参与比较：`a::Box<s32>` 与 `b::Box<s32>` 同名不同类，不能当同一签名 */
        if (!type_identical(pa->type, pb->type)) return 0;
    }
    return !a && !b;
}

/* 覆写父类方法时沿用父类的声明签名键：泛型父类 `Base<U>` 的 `set(U)` 与子类
 * `Child<T> extends Base<T>` 的 `set(T)` 在替换后类型相同，但声明里的类型参数名不同
 * 槽键/符号要跨父子对齐（与父类实例一致），子类方法采用父类声明的 sig_text */
static void inherit_parent_sigs(struct mc_sema *s, struct mc_class *c)
{
    if (!c || !c->parent) return;
    for (struct mc_node *mn = c->members; mn; mn = mn->next) {
        if (mn->kind != MCN_METHOD) continue;
        struct mc_member *m = (struct mc_member *)mn;
        if (m->is_static) continue;   /* 静态方法不继承、不参与父子槽键对齐 */
        if (!m->name || m->generics || m->is_generic_inst) continue;
        const struct mc_node *picked = NULL;
        for (const struct mc_class *k = class_parent_view(s, c); k && !picked; k = class_parent_view(s, k)) {
            for (const struct mc_node *pm = k->members; pm; pm = pm->next) {
                if (pm->kind != MCN_METHOD) continue;
                const struct mc_member *pmm = (const struct mc_member *)pm;
                if (pmm->is_static) continue;
                if (!pmm->name || strcmp(pmm->name, m->name) != 0) continue;
                if (pmm->generics) continue;
                if (!params_types_equal(pmm->params, m->params)) continue;
                picked = pm;
                break;
            }
        }
        if (!picked) continue;
        const char *psig = member_sig_text(picked);
        if (!psig) continue;
        if (!m->sig_text || strcmp(m->sig_text, psig) != 0) {
            free(m->sig_text);
            m->sig_text = strdup(psig);
        }
    }
}

/* 静态方法允许对象 / 修饰符组合的声明期校验（规范 §7.14）
 * 非法上下文报一条诊断后清掉 is_static（或冲突性质修饰符），后续按既有路径检查不叠级联 */
static void check_static_member_forms(struct mc_sema *s, struct mc_class *c)
{
    const char *cn = c->name ? c->name : "?";
    for (struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind == MCN_OVERRIDE) {
            struct mc_override *o = (struct mc_override *)m;
            if (o->is_static) {
                sema_err(s, m->loc, "'override' cannot be 'static' (static methods do not override "
                                    "interface or base methods)");
                o->is_static = 0;
            }
            continue;
        }
        if (m->kind != MCN_FIELD && m->kind != MCN_METHOD && m->kind != MCN_CONSTRUCTOR &&
            m->kind != MCN_DESTRUCTOR && m->kind != MCN_TRANSFORM && m->kind != MCN_FROM &&
            m->kind != MCN_ITERATION) continue;
        struct mc_member *mm = (struct mc_member *)m;
        if (!mm->is_static) continue;
        switch (m->kind) {
            case MCN_FIELD:
                sema_err(s, m->loc, "static data fields are not supported yet: '%s.%s' must be an "
                                    "instance field (only static methods are supported)",
                         cn, mm->name ? mm->name : "?");
                mm->is_static = 0;
                break;
            case MCN_CONSTRUCTOR:
                sema_err(s, m->loc, "constructors cannot be 'static'");
                mm->is_static = 0;
                break;
            case MCN_DESTRUCTOR:
                sema_err(s, m->loc, "destructors cannot be 'static'");
                mm->is_static = 0;
                break;
            case MCN_TRANSFORM:
                sema_err(s, m->loc, "'static' cannot be applied to a 'transform' method");
                mm->is_static = 0;
                break;
            case MCN_FROM:
                sema_err(s, m->loc, "'static' cannot be applied to a 'from' method");
                mm->is_static = 0;
                break;
            case MCN_ITERATION:
                sema_err(s, m->loc, "'static' cannot be applied to an 'iteration' declaration");
                mm->is_static = 0;
                break;
            case MCN_METHOD:
                if (c->ckind == MCK_INTERFACE) {
                    sema_err(s, m->loc, "static methods are not supported in interface '%s' yet "
                                        "(only class, copy class and abstract class methods)", cn);
                    mm->is_static = 0;
                    break;
                }
                if (c->ckind == MCK_ENUM) {
                    sema_err(s, m->loc, "static methods are not supported in enum '%s' yet "
                                        "(only class, copy class and abstract class methods)", cn);
                    mm->is_static = 0;
                    break;
                }
                if (c->generics) {
                    sema_err(s, m->loc, "static methods are not supported in generic class '%s' yet", cn);
                    mm->is_static = 0;
                    break;
                }
                if (mm->generics) {
                    sema_err(s, m->loc, "static method '%s' cannot declare type parameters "
                                        "(static methods cannot be generic)",
                             mm->name ? mm->name : "?");
                    mm->is_static = 0;
                    break;
                }
                if (mm->is_final) {
                    sema_err(s, m->loc, "static method '%s' cannot be 'final' (static methods are not virtual)",
                             mm->name ? mm->name : "?");
                    mm->is_final = 0;
                }
                if (mm->is_abstract || mm->abstract_explicit) {
                    sema_err(s, m->loc, "static method '%s' cannot be 'abstract' (static methods are not virtual)",
                             mm->name ? mm->name : "?");
                    mm->is_abstract = 0;
                    mm->abstract_explicit = 0;
                }
                break;
            default:
                break;
        }
    }
}

static void check_class(struct mc_sema *s, struct mc_class *c)
{
    check_static_member_forms(s, c);
    /* 抽象方法的**自身**校验（check_abstract_impls 只看祖先链）：
     *   - 只有 `abstract class` 才能含抽象方法；普通类含抽象方法时实例化后虚表槽为 0，
     *     调用即 SIGSEGV（`class A { abstract m(); } A a = new A(); a.m();` ⇒ rc=139）
     *   - 规范 §7.3：抽象方法**父类不提供实现体** ⇒ 带体是错误（体被静默忽略） */
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_METHOD) continue;
        struct mc_member *mm = (struct mc_member *)m;
        if (!mm->is_abstract) continue;
        if (mm->body)
            sema_err(s, m->loc, "abstract method '%s' must not have a body", mm->name);
        if (c->ckind == MCK_CLASS)
            sema_err(s, m->loc,
                     "class '%s' has abstract method '%s' and must be declared 'abstract'",
                     c->name, mm->name);
    }
    /* **用户转换的唯一性**与析构签名：重复 `transform <T>` / `from <T>` 在
     * `--check` 阶段能过，到码生才因**重复符号**（`<类>___transform` / `<类>___from`）
     * 失败；析构器带参数则被静默忽略；这里提前给出明确诊断 */
    {
        struct { const struct mc_type *t; const struct mc_node *loc; } trans[64], frm[64];
        int nt = 0, nf = 0;
        for (const struct mc_node *m = c->members; m; m = m->next) {
            if (m->kind == MCN_TRANSFORM && m->next != NULL) { /* 占位，下面统一处理 */ }
            if (m->kind == MCN_TRANSFORM) {
                struct mc_member *mm = (struct mc_member *)m;
                for (int i = 0; i < nt; i++)
                    if (type_eq(trans[i].t, mm->type)) {
                        sema_err(s, m->loc, "duplicate transform to type '%s' in class '%s'",
                                 type_str(mm->type), c->name);
                        break;
                    }
                if (nt < 64) { trans[nt].t = mm->type; trans[nt].loc = m; nt++; }
            } else if (m->kind == MCN_FROM) {
                struct mc_member *mm = (struct mc_member *)m;
                for (int i = 0; i < nf; i++)
                    if (type_eq(frm[i].t, mm->type)) {
                        sema_err(s, m->loc, "duplicate from source type '%s' in class '%s'",
                                 type_str(mm->type), c->name);
                        break;
                    }
                if (nf < 64) { frm[nf].t = mm->type; frm[nf].loc = m; nf++; }
            } else if (m->kind == MCN_DESTRUCTOR) {
                struct mc_member *mm = (struct mc_member *)m;
                if (mm->params)
                    sema_err(s, m->loc, "destructor must not have parameters");
            }
        }
    }
    /* 规范 7.2：接口方法**不带权限/性质修饰符**，隐式为 `public abstract`
     * `public s32 m();` / `final s32 m();` / `abstract s32 m();` 被
     * parser 解析后**静默忽略**（与"隐式 public abstract"冲突、也误导读者）
     * 注：接口方法**带实现体**是另一条已文档化的实现扩展（docs/05 §5.14），
     * 不在本条检查范围 */
    if (c->ckind == MCK_INTERFACE) {
        for (const struct mc_node *m = c->members; m; m = m->next) {
            if (m->kind != MCN_METHOD) continue;
            const struct mc_member *mm = (const struct mc_member *)m;
            if (!mm->name) continue;
            if (mm->access != MA_NONE)
                sema_err(s, m->loc,
                         "interface method '%s' must not have an access modifier (interface methods are implicitly public)",
                         mm->name);
            if (mm->is_final)
                sema_err(s, m->loc,
                         "interface method '%s' cannot be 'final' (interface methods are implicitly abstract)",
                         mm->name);
            if (mm->abstract_explicit)
                sema_err(s, m->loc,
                         "interface method '%s' must not be declared 'abstract' (it is implicitly abstract)",
                         mm->name);
        }
    }
    /* 规范 7.4 的枚举产生式没有类型参数：`enum E<T>` 不接受
     * （parser 允许、sema 不拦时 `enum Box<T> {...}` 静默通过） */
    if (c->ckind == MCK_ENUM && c->generics)
        sema_err(s, c->base.loc, "enum '%s' cannot declare type parameters (spec §7.4)", c->name);
    /* 签名键在声明唯一性/覆写/接口检查之前算好（设计 §3.2；预扫描已算过则无操作） */
    compute_class_sigs(s, c);
    check_signature_limits(s, c);
    check_member_uniqueness(s, c);
    /* final 字段被初始化（构造器里 `this.f = …`，或声明处初始值）：
     * 未初始化的 final 字段读到的是堆块里的旧数据（先释放再分配时非 0）
     * 有构造器 ⇒ 每个构造器都写一次；无构造器 ⇒ final 字段带初始值 */
    if (c->ckind != MCK_ENUM && !c->annot_uses) {   /* 注解会在之后合成构造器/初始化，跳过 */
        for (const struct mc_node *fm = c->members; fm; fm = fm->next) {
            if (fm->kind != MCN_FIELD) continue;
            const struct mc_member *fld = (const struct mc_member *)fm;
            if (!fld->is_final || fld->init || fld->annot_uses) continue;
            int has_ctor = 0, missing_ctor = 0;
            for (const struct mc_node *cm = c->members; cm; cm = cm->next) {
                if (cm->kind != MCN_CONSTRUCTOR) continue;
                has_ctor = 1;
                const struct mc_member *ctor = (const struct mc_member *)cm;
                if (!stmt_assigns_this_field(ctor->body, fld->name)) {
                    sema_err(s, cm->loc,
                             "final field '%s.%s' is not initialized in this constructor",
                             c->name ? c->name : "?", fld->name ? fld->name : "?");
                    missing_ctor = 1;
                }
            }
            if (!has_ctor)
                sema_err(s, fm->loc,
                         "final field '%s.%s' has no initializer and class '%s' has no constructor",
                         c->name ? c->name : "?", fld->name ? fld->name : "?", c->name ? c->name : "?");
            (void)missing_ctor;
        }
    }
    if (c->ckind == MCK_ENUM) prepare_enum(s, c);   /* 常量取值 + 合成 __value 字段与 transform */
    /* 泛型参数：设置类型参数作用域，验证约束存在 */
    struct mc_node *saved_tp = s->type_params;
    s->type_params = c->generics ? c->generics->params : NULL;
    /* 重复的类型参数名：`class G<T, T>` 静默通过时两个参数无法区分 ⇒ 拒绝 */
    for (const struct mc_node *p1 = s->type_params; p1; p1 = p1->next)
        for (const struct mc_node *p2 = p1->next; p2; p2 = p2->next)
            if (((struct mc_param *)p1)->name && ((struct mc_param *)p2)->name &&
                strcmp(((struct mc_param *)p1)->name, ((struct mc_param *)p2)->name) == 0)
                sema_err(s, p2->loc, "duplicate type parameter '%s' in class '%s'",
                         ((struct mc_param *)p2)->name, c->name);
    /* `require A & B` 的要求检查 ——
     * ① 要求是**名义**类型：类/接口/枚举/基础类型（指针/引用/数组、类型参数都非法）
     * ② 同一要求重复声明 → duplicate requirement
     * ③ 每参数最多一个**非接口**要求（类/枚举/基础类型），接口不限
     * 诊断位置：`require`（parser 已把要求节点 loc 盖成 require 处），重复要求落在类型参数名上 */
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        int non_iface = 0;
        struct mc_type *first_non_iface = NULL;
        for (const struct mc_node *b = pa->bounds; b; b = b->next) {
            struct mc_type *bt = (struct mc_type *)b;
            if (bt->tkind == MT_PTR || bt->tkind == MT_REF || bt->tkind == MT_ARRAY) {
                sema_err(s, bt->base.loc,
                         "requirement must be a class, interface, enum or basic type (got %s type)",
                         bt->tkind == MT_PTR ? "a pointer" : (bt->tkind == MT_REF ? "a reference" : "an array"));
                continue;
            }
            for (const struct mc_node *b2 = pa->bounds; b2 && b2 != b; b2 = b2->next) {
                const struct mc_type *bt2 = (const struct mc_type *)b2;
                if (bt2->tkind != MT_PRIMARY) continue;
                if (bound_nominal_same(s, bt, bt2)) {
                    sema_err(s, pa->base.loc, "duplicate requirement '%s' for type parameter '%s'",
                             bt->name, pa->name);
                    break;
                }
            }
            if (is_type_param(s, bt->name)) {
                sema_err(s, bt->base.loc,
                         "requirement '%s' is a type parameter; a requirement must be a named type "
                         "(class/interface/enum/basic type)", bt->name);
                continue;
            }
            struct mc_sym *cs = is_basic_name(bt->name) ? NULL : class_sym_of_type(s, bt);
            /* 盖章解析结果：codegen 按 bounds 找成员时退回源码名会撞（同名类跨 namespace） */
            if (cs && cs->kind == SYM_CLASS) bt->resolved = (const struct mc_class *)cs->node;
            if (!is_basic_name(bt->name) && !cs) {
                sema_err(s, bt->base.loc, "unknown requirement '%s' for type parameter '%s'",
                         bt->name, pa->name);
                continue;
            }
            if (bound_is_iface(s, bt)) continue;
            if (non_iface) {
                char all[200];
                type_param_bounds_into(s, pa, all, sizeof all);
                sema_err(s, bt->base.loc,
                         "type parameter '%s' has more than one non-interface requirement ('%s' and '%s'); "
                         "at most one class/enum/basic type is allowed, interfaces are unlimited "
                         "(requirements: %s)",
                         pa->name, first_non_iface ? first_non_iface->name : "?", bt->name, all);
            } else {
                non_iface = 1;
                first_non_iface = bt;
            }
        }
    }
    c->parent_resolved = class_parent(s, c);   /* 盖章：codegen 不按名猜父类 */
    if (c->parent && !c->parent_resolved)
        sema_err(s, c->base.loc, "unknown base class '%s%s%s'%s", c->parent_ns ? c->parent_ns : "",
                 c->parent_ns ? "::" : "", c->parent,
                 c->parent_ns ? " (qualified name did not resolve: is that namespace imported?)" : "");
    else if (c->parent) {
        struct mc_class *pdecl = (struct mc_class *)c->parent_resolved;
        struct mc_class *pc = pdecl;
        int parent_ok = 1;
        /* 泛型父类：实参个数/类型/约束校验；通过后按实参取父类检查视图 */
        if (pdecl && pdecl->generics) {
            int want = 0, got = 0;
            for (const struct mc_node *p = pdecl->generics->params; p; p = p->next) want++;
            for (const struct mc_node *p = c->parent_generics ? c->parent_generics->params : NULL;
                 p; p = p->next) got++;
            if (!c->parent_generics) {
                sema_err(s, c->base.loc,
                         "generic base class '%s' requires type arguments (write 'extends %s<...>')",
                         c->parent, c->parent);
                parent_ok = 0;
            } else if (got != want) {
                sema_err(s, c->base.loc,
                         "generic base class '%s' expects %d type argument(s), got %d",
                         c->parent, want, got);
                parent_ok = 0;
            } else if (pdecl->base.is_external) {
                /* 库里的泛型类：只能用已预编译的实例（元数据没有泛型方法体） */
                int active = 0;
                for (const struct mc_node *p = c->parent_generics->params; p; p = p->next) {
                    struct mc_type *at = ((const struct mc_param *)p)->type;
                    if (at) resolve_type(s, at);
                    if (at && type_has_active_type_param(s, at)) active = 1;
                }
                if (active) {
                    sema_err(s, c->base.loc,
                             "generic base class '%s' from library metadata cannot be materialized here "
                             "(the enclosing type parameter is not concrete yet)", c->parent);
                    parent_ok = 0;
                } else {
                    char ikey[512];
                    struct mc_type tmp = {0};
                    tmp.base.kind = MCN_TYPE;
                    tmp.tkind = MT_PRIMARY;
                    tmp.name = c->parent;
                    tmp.ns_qual = c->parent_ns;
                    tmp.generics = c->parent_generics;
                    mangle_inst_key(&tmp, ikey, sizeof ikey, 0, pdecl->base.src_file);
                    struct mc_class *inst = find_class_by_name(s, ikey);
                    if (!inst && pdecl->symname) {
                        char qkey[1024];
                        snprintf(qkey, sizeof qkey, "%s", pdecl->symname);
                        for (const struct mc_node *a = c->parent_generics->params; a; a = a->next) {
                            char t[256];
                            mangle_inst_key(((const struct mc_param *)a)->type, t, sizeof t, 1,
                                            pdecl->base.src_file);
                            strncat(qkey, "$", sizeof qkey - strlen(qkey) - 1);
                            strncat(qkey, t, sizeof qkey - strlen(qkey) - 1);
                        }
                        inst = find_class_by_symname(s, qkey);
                    }
                    if (inst) {
                        c->parent_resolved = inst;
                        c->parent_generics = NULL;
                        pc = inst;
                    } else {
                        sema_err(s, c->base.loc,
                                 "library metadata has generic class '%s' but no precompiled instance for these "
                                 "type arguments; instantiate it inside the library (e.g. 'instance %s<...>;') "
                                 "or compile the library source together with this unit",
                                 c->parent, c->parent);
                        parent_ok = 0;
                    }
                }
            } else {
                /* 本单元源码父类：逐个解析实参并按声明的 require 校验 */
                const struct mc_node *pp = pdecl->generics->params;
                const struct mc_node *ap = c->parent_generics->params;
                for (; pp && ap; pp = pp->next, ap = ap->next) {
                    const struct mc_param *gpp = (const struct mc_param *)pp;
                    struct mc_type *at = ((const struct mc_param *)ap)->type;
                    if (!at) continue;
                    resolve_type(s, at);
                    for (const struct mc_node *b = gpp->bounds; b; b = b->next) {
                        struct mc_type *bt = (struct mc_type *)b;
                        if (!bt->name) continue;
                        if (!bt->resolved && !bt->from_external && !is_basic_name(bt->name)) {
                            int savedq = g_sema_quiet;
                            g_sema_quiet = 1;
                            resolve_type(s, bt);
                            g_sema_quiet = savedq;
                        }
                        if (!parent_type_arg_ok(s, c, at, bt))
                            sema_err(s, at->base.loc,
                                     "type argument '%s' for type parameter '%s' does not satisfy "
                                     "its requirement '%s'",
                                     type_str(at), gpp->name ? gpp->name : "?", type_str(bt));
                    }
                }
            }
        } else if (c->parent_generics) {
            sema_err(s, c->base.loc, "base class '%s' is not generic (remove the type arguments)",
                     c->parent);
            c->parent_generics = NULL;
            parent_ok = 0;
        }
        if (!parent_ok) {
            /* 实参不合法：断开父链，后续成员/超类匹配不再沿未定义的基类产生级联诊断
             * （parent_resolved 保留：超类语句已报过不重复） */
            c->parent = NULL;
            c->parent_ns = NULL;
        } else if (pdecl && pdecl->generics && !pdecl->base.is_external) {
            pc = class_parent_view(s, c);
        }
        if (pc) {
            /* 规范 7.1：`final` 类不可继承 */
            if (pc->is_final)
                sema_err(s, c->base.loc, "cannot inherit from 'final' class '%s'", pc->name);
            /* 规范 7.4：枚举不可被继承（枚举的 extends 只能指向另一个枚举） */
            if (pc->ckind == MCK_ENUM && c->ckind != MCK_ENUM)
                sema_err(s, c->base.loc, "enum '%s' cannot be extended (only enums may extend an enum)", pc->name);
            /* 规范 7.5：`implements` 不用于接口类，接口之间只用 `extends` —— 反之普通类不 extends 接口 */
            if (pc->ckind == MCK_INTERFACE && c->ckind != MCK_INTERFACE)
                sema_err(s, c->base.loc,
                         "class '%s' cannot extend interface '%s' (use 'implements' instead)", c->name, pc->name);
            /* 跨 .lib 继承：**允许**（codegen 的 register_external_method_slots 已把库的方法槽号
             * 预登记进全局槽表，子类虚表因此与库兼容 —— 覆写占据同一槽、继承方法直接引用库的符号）
             * 子类的字段布局也取自元数据的绝对偏移（build_class_layout 复制外部基类字段） */
            if (pc->base.is_external && !(pdecl && pdecl->generics))
                c->parent_resolved = pc;   /* 外部基类：确保 codegen 用解析结果，不用源码名 */
        }
        /* **继承链深度上限**：码生的布局/虚表/函数生成对父链是超线性的
         * （`--obj`：250 层 0.2s、500 层 1.2s、1000 层 8s、2000 层 60s ⇒
         * 近立方），深到几百层后编译时间不可接受；512 足够宽裕 */
        {
            /* 继承成环（`class E extends E` / `A extends B, B extends A`）：按深度
             * 计数会把自环当成"513 层"⇒ 误导性诊断，且每层重复解析父类 ⇒
             * 编译 10s 仍未结束（fuzz 2027 种子）；这里先查重，环立即报错 */
            struct mc_class *seen[516];
            int nseen = 0;
            int depth = 0;
            for (struct mc_class *w = c; w; w = class_parent(s, w)) {
                int cyc = 0;
                for (int i = 0; i < nseen; i++)
                    if (seen[i] == w) { cyc = 1; break; }
                if (cyc) {
                    sema_err(s, c->base.loc,
                             "cyclic inheritance: class '%s' extends itself directly or indirectly "
                             "('%s' reappears in its own base chain)",
                             c->name, w->name ? w->name : "?");
                    /* 断开环：环上的父链是 **未定义** 的（sema 已经报错），而后续还有
                     * 十几处「沿 class_parent 走链」的分析（is_subclass / 虚表槽 /
                     * 字段布局…）都没做环保护 —— 不断开时死循环（互继承 5s 超时
                     * 仍不结束）；把重复出现的那个类的父链置空即可让所有遍历终止 */
                    w->parent_resolved = NULL;
                    w->parent = NULL;
                    break;
                }
                if (nseen < (int)(sizeof seen / sizeof seen[0])) seen[nseen++] = w;
                if (++depth > 512) {
                    if (!s->inh_depth_reported) {
                        s->inh_depth_reported = 1;
                        sema_err(s, c->base.loc,
                                 "inheritance chain too deep (%d levels, limit 512)", depth);
                    }
                    break;
                }
            }
        }
    }
    inherit_parent_sigs(s, c);
    for (const struct mc_node *im = c->implements; im; im = im->next) {
        const char *in = ((struct mc_ident *)im)->name;
        struct mc_class *icls = class_of_iface_ref(s, im);
        if (icls) ((struct mc_ident *)im)->iface_resolved = icls;   /* 盖章：codegen 发接口虚表指针 */
        /* 泛型接口 `implements I<s32>`：实参个数/类型是具体类型
         * 泛型类内部用类型参数实现泛型接口暂不支持（需要把 implements 列表一并特化） */
        if (icls && icls->generics) {
            struct mc_ident *imi = (struct mc_ident *)im;
            int want = 0, got = iface_entry_arg_count(im);
            for (const struct mc_node *p = icls->generics->params; p; p = p->next) want++;
            if (!imi->generics)
                sema_err(s, im->loc,
                         "interface '%s' is generic: implement it with type arguments (implements %s<...>)",
                         icls->name, icls->name);
            else if (got != want)
                sema_err(s, im->loc,
                         "interface '%s' expects %d type argument(s), got %d", icls->name, want, got);
            else
                for (const struct mc_node *p = imi->generics->params; p; p = p->next) {
                    struct mc_param *pa = (struct mc_param *)p;
                    if (!pa->type) continue;
                    if (pa->type->tkind == MT_PRIMARY && pa->type->name &&
                        is_type_param(s, pa->type->name)) {
                        /* 泛型上下文（`class G<T> implements I<T>` / `interface C<T> extends I<T>`）：
                         * 实参是类型参数，特化时由 codegen 的 clone 替换 */
                        if (!c->generics)
                            sema_err(s, p->loc,
                                     "generic interface '%s' implemented with a type parameter outside a "
                                     "generic declaration (use a concrete type)", icls->name);
                        continue;
                    }
                    resolve_type(s, pa->type);
                }
        } else if (icls && ((struct mc_ident *)im)->generics) {
            sema_err(s, im->loc, "interface '%s' is not generic (remove the type arguments)", icls->name);
        }
        if (!icls)
            sema_err(s, im->loc, "unknown interface '%s'%s", in,
                     ((const struct mc_ident *)im)->ns_qual ? " (qualified name did not resolve)"
                                                            : " (not visible here? import its namespace, or qualify it)");
        /* 设计 §10.2：同一个泛型接口不得用**不同类型实参**实现两次（本类或祖先已实现过）
         * 单一虚表槽无法映射两个实现；跨库/跨特化时更是 ABI 错误 */
        if (icls && icls->generics) {
            const struct mc_ident *cur = (const struct mc_ident *)im;
            int conflict = 0;
            for (const struct mc_node *prev = c->implements; prev && prev != im && !conflict;
                 prev = prev->next)
                if (((const struct mc_ident *)prev)->iface_resolved == icls &&
                    !iface_args_same((const struct mc_ident *)prev, cur))
                    conflict = 1;
            for (const struct mc_class *k = class_parent_view(s, c); k && !conflict; k = class_parent_view(s, k))
                for (const struct mc_node *prev = k->implements; prev && !conflict; prev = prev->next)
                    if (((const struct mc_ident *)prev)->iface_resolved == icls &&
                        !iface_args_same((const struct mc_ident *)prev, cur))
                        conflict = 1;
            if (conflict)
                sema_err(s, im->loc,
                         "class '%s' implements interface '%s' with more than one type argument list",
                         c->name, icls->name);
        }
        /* 库导出的接口也可以实现：方法槽号已由元数据预登记（见 codegen），实现方按名字占用同一槽 */
    }
    /* 接口**成环**（`interface A extends B` + `B extends A` / 自环）：静默
     * 通过时方法与 override 解析都沿父接口链递归（`find_iface_method_deep`
     * 有深度上限，但「实现者要满足哪些方法」等遍历没有环保护），环属于结构
     * 未定义 ⇒ 明确拒绝并断开环上父链（与类继承环同处理） */
    if (c->ckind == MCK_INTERFACE) {
        for (const struct mc_node *im0 = c->implements; im0 && !s->inh_cycle_broken; im0 = im0->next) {
            struct mc_class *direct = class_of_iface_ref(s, im0);
            if (!direct) continue;
            struct mc_class *stack[128];
            struct mc_class *seen[128];
            int sp = 0, nsn = 0;
            stack[sp++] = direct;
            while (sp > 0) {
                struct mc_class *node = stack[--sp];
                int dup = 0;
                for (int i = 0; i < nsn; i++)
                    if (seen[i] == node) { dup = 1; break; }
                if (dup) {
                    sema_err(s, c->base.loc,
                             "cyclic interface inheritance: interface '%s' extends itself directly or "
                             "indirectly ('%s' reappears in its parent chain)",
                             c->name, node->name ? node->name : "?");
                    node->implements = NULL;   /* 断开环：后续父链遍历终止（sema 已报错） */
                    s->inh_cycle_broken = 1;   /* 只报一次（多个环成员都会走到这里） */
                    break;
                }
                if (nsn < (int)(sizeof seen / sizeof seen[0])) seen[nsn++] = node;
                for (const struct mc_node *pn = node->implements; pn; pn = pn->next) {
                    struct mc_class *pc = class_of_iface_ref(s, pn);
                    if (pc && sp < (int)(sizeof stack / sizeof stack[0])) stack[sp++] = pc;
                }
            }
        }
    }
    /* 规范 7.10 的 super 规则：在字段初始化式合成之前判定
     * 合成会把 `this.<字段> = <初值>;` 前插到显式 `super(...)` 之前 ⇒ 事后才判定时，
     * 插进去的 store 会被当成「第一条语句」而误报
     * `class D extends Base { self s32 f = 1; D() { super(3); } }`
     * 会被错拒为「'super(...)' must be the first statement」 */
    if (c->parent) {
        for (const struct mc_node *cm = c->members; cm; cm = cm->next)
            if (cm->kind == MCN_CONSTRUCTOR) check_ctor_super(s, c, (struct mc_member *)cm);
    }
    /* 规范未定义字段初始化式（`s32 x = 5;`）：只做类型检查、**不求值**时字段静默保持 0
     * 这里把它落成构造器体开头的 `this.<字段> = <初值>;`：
     *   - 有构造器的类：插入每个构造器体之前（连显式 `super(...)` 之前；规范未规定顺序，取可预期的一种）
     *   - 没有构造器的类：合成一个 **public 无参构造器**承接（`new C` / `new C()` 因而也走构造器路径）
     * 走既有赋值路径 → 类型兼容、所有权转移、拥有字段的掩码位都由既有逻辑负责 */
    if (c->ckind != MCK_INTERFACE) {   /* 接口没有字段；class / abstract / enum 都要 */
        int any_ctor = 0;
        for (const struct mc_node *cm = c->members; cm; cm = cm->next) {
            if (cm->kind != MCN_CONSTRUCTOR) continue;
            any_ctor = 1;
            struct mc_member *ct = (struct mc_member *)cm;
            struct mc_node *stores = build_field_init_stores(c);
            if (!stores) continue;
            struct mc_node *stail = stores;
            while (stail->next) stail = stail->next;
            /* 保留 MCN_BLOCK 包装：check_body 按块遍历语句链 */
            if (ct->body && ct->body->kind == MCN_BLOCK) {
                stail->next = ((struct mc_block *)ct->body)->body;
                ((struct mc_block *)ct->body)->body = stores;
            } else {
                stail->next = ct->body;  /* 插到**该**构造器体开头 */
                ct->body = stores;
            }
        }
        if (!any_ctor) {
            struct mc_node *stores = build_field_init_stores(c);
            if (stores) {
                struct mc_member *nc = (struct mc_member *)mk_node(MCN_CONSTRUCTOR);
                nc->name = c->name;
                nc->access = MA_PUBLIC;      /* 与「没有构造器的类可任意 new」的既有行为一致 */
                /* 设计 §10.1：合成的默认构造器显式带签名键（预扫描时它还不存在） */
                nc->sig_text = strdup("$0");
                nc->body = stores;
                struct mc_node **tail = &c->members;
                while (*tail) tail = &(*tail)->next;
                *tail = (struct mc_node *)nc;
            }
        }
    }
    s->cur_class = c;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        s->in_ctor = (m->kind == MCN_CONSTRUCTOR);
        switch (m->kind) {
            case MCN_FIELD: {
                struct mc_member *mb = (struct mc_member *)m;
                resolve_type(s, mb->type);
                /* 多维数组（`T[a][b]`）尚未实现（同 `new T[a][b]` 与局部声明处的报错）
                 * 字段版静默通过时码生只为最外层分配、内层指针未初始化 ⇒
                 * 下标访问即段错误（`self s32[2][3] a;` ⇒ exit 139） */
                if (mb->type && mb->type->tkind == MT_ARRAY && mb->type->elem && mb->type->elem->tkind == MT_ARRAY)
                    sema_err(s, mb->base.loc, "multidimensional arrays are not supported yet");
                /* 规范 10.4：复制类型的字段只能是内建标量 / 其它 copy class / 裸指针
                 * 拥有类字段会让两个副本共享同一对象（改动互相可见且不再释放）
                 * 数组字段的拷贝语义规范尚未定义；二者都直接报错 */
                if (c->is_copy && mb->type) {
                    if (mb->type->tkind == MT_ARRAY)
                        sema_err(s, mb->base.loc,
                                 "copy class '%s' cannot have array field '%s' (array copy semantics undefined)",
                                 c->name, mb->name);
                    else if (mb->type->tkind == MT_REF)
                        sema_err(s, mb->base.loc,
                                 "copy class '%s' cannot have reference field '%s'", c->name, mb->name);
                    else if (mb->type->tkind == MT_PRIMARY && !is_basic_name(mb->type->name)) {
                        struct mc_class *fc = mb->type->resolved
                            ? (struct mc_class *)mb->type->resolved
                            : find_class_by_name(s, mb->type->name);
                        if (fc && !fc->is_copy)
                            sema_err(s, mb->base.loc,
                                     "copy class '%s' cannot have owning class field '%s' of type '%s'",
                                     c->name, mb->name, mb->type->name);
                    }
                }
                if (mb->init) {
                    /* 字段初始化式会被合成进构造器（见上方 stores 插入），其中的调用**运行时属于构造器**：
                     * 给调用边一个合成 caller（类名）；`--gc` 的「从 main 可达」看不到这条边，
                     * 会把初始化式调用的文件局部函数误删（field_init 报 assemble undefined） */
                    const char *pn = g_cur_fn_name, *pf = g_cur_fn_file;
                    mc_src_loc pl = g_cur_fn_loc;
                    g_cur_fn_name = c->name;
                    g_cur_fn_file = c->base.src_file;
                    g_cur_fn_loc = c->base.loc;
                    struct mc_type *it = check_expr(s, mb->init);
                    g_cur_fn_name = pn;
                    g_cur_fn_file = pf;
                    g_cur_fn_loc = pl;
                    if (it && !type_compatible(s, mb->type, it))
                        sema_err(s, mb->init->loc, "field '%s' initializer type mismatch", mb->name);
                }
                break;
            }
            case MCN_ITERATION: {
                /* `iteration T { ... }`
                 *   ① 实现体 return T[]（元素类型严格为 T，不做隐式收窄）
                 *   ② 只有**接口**允许无体声明（`iteration T;`）—— 实现类提供实现
                 *   ③ `override iteration T { ... }` 用于覆盖父类/接口的实现
                 *   ④ 体内 `v` 即 this（与 transform 一致） */
                struct mc_member *mb = (struct mc_member *)m;
                resolve_type(s, mb->type);
                if (mb->type && mb->type->tkind == MT_ARRAY)
                    sema_err(s, mb->base.loc,
                             "iteration declares the ELEMENT type (write 'iteration %s', not 'iteration %s[]'); "
                             "the implementation returns an array of it",
                             type_str(mb->type->elem), type_str(mb->type->elem));
                if (c->ckind != MCK_INTERFACE && !mb->body) {
                    sema_err(s, mb->base.loc,
                             "iteration of class '%s' needs a body returning %s[] "
                             "(only interfaces may declare 'iteration %s;' without a body)",
                             c->name, type_str(mb->type), type_str(mb->type));
                    break;
                }
                if (c->ckind == MCK_INTERFACE && mb->body) {
                    sema_err(s, mb->base.loc,
                             "interface '%s' cannot provide a body for iteration "
                             "(interface iteration is a pure declaration; implement it in the class)",
                             c->name);
                    break;
                }
                if (!mb->body) break;   /* 接口纯声明：没有体可查 */
                {
                    struct mc_scope scope = {0};
                    scope.parent = s->cur;
                    s->cur = &scope;
                    struct mc_sym *vs = new_sym(SYM_VAR, "v");
                    vs->type = mk_primary(c->name);
                    vs->used = 1;
                    add_sym(s->cur, vs);
                    int saved_iter = s->in_iteration;
                    s->in_iteration = 1;      /* 体里允许 `return arr, len;` */
                    check_func(s, mb);
                    s->in_iteration = saved_iter;
                    scope_leave(s, &scope);
                }
                break;
            }
            case MCN_METHOD: {
                struct mc_member *mm = (struct mc_member *)m;
                if (mm->is_generic_inst) break;   /* 实例已在生成时检查过 */
                if (is_generic_fn(mm)) check_generic_decl(s, mm);
                else check_func(s, mm);
                break;
            }
            case MCN_CONSTRUCTOR: {
                /* 规范 7.10 的 super 规则已由 `check_ctor_super` 在**字段初始化式合成之前**
                 * 统一检查（调用点见 check_class 里合成块之前的循环）—— 此处只做函数体检查 */
                check_func(s, (struct mc_member *)m);
                break;
            }
            case MCN_DESTRUCTOR:
                check_func(s, (struct mc_member *)m);
                break;
            case MCN_TRANSFORM: {
                /* 规范 7.11：transform 体内 `v` 即 this */
                struct mc_scope scope = {0};
                scope.parent = s->cur;
                s->cur = &scope;
                struct mc_sym *vs = new_sym(SYM_VAR, "v");
                vs->type = mk_primary(c->name);
                vs->used = 1;
                add_sym(s->cur, vs);
                check_func(s, (struct mc_member *)m);
                scope_leave(s, &scope);
                break;
            }
            case MCN_FROM: {
                struct mc_member *mb = (struct mc_member *)m;
                struct mc_type *cls_ret = mk_primary(c->name);
                struct mc_scope scope = {0};
                int saved_vol = s->uses_volatile;
                s->uses_volatile = 0;
                if (type_any_volatile(mb->type)) s->uses_volatile = 1;
                scope.parent = s->cur;
                s->cur = &scope;
                if (mb->from_var) {
                    struct mc_sym *sym = new_sym(SYM_VAR, mb->from_var);
                    sym->type = mb->type;
                    sym->used = 1;
                    add_sym(s->cur, sym);
                }
                s->cur_ret = cls_ret;
                s->in_from = 1;
                check_body(s, mb->body, cls_ret);
                mb->uses_volatile = s->uses_volatile;
                s->uses_volatile = saved_vol;
                s->in_from = 0;
                scope_leave(s, &scope);
                s->cur_ret = NULL;
                break;
            }
            case MCN_OVERRIDE: {
                struct mc_override *o = (struct mc_override *)m;
                int saved_vol = s->uses_volatile;
                s->uses_volatile = 0;
                resolve_type(s, o->type);
                {
                    const char *pn = g_cur_fn_name, *pf = g_cur_fn_file;
                    mc_src_loc pl = g_cur_fn_loc;
                    g_cur_fn_name = o->name ? o->name : "<override>";
                    g_cur_fn_file = (s->uctx && s->uctx->file) ? s->uctx->file : o->base.src_file;
                    g_cur_fn_loc = o->base.loc;
                    check_func_body(s, o->params, o->body, o->type, o->base.loc);
                    o->uses_volatile = s->uses_volatile;
                    s->uses_volatile = saved_vol;
                    g_cur_fn_name = pn; g_cur_fn_file = pf; g_cur_fn_loc = pl;
                }
                break;
            }
            default:
                break;
        }
    }
    s->cur_class = NULL;
    /* 规范 7.1：`final`（不可被继承）与 `abstract`（不可直接实例化）互斥，同时出现为编译错误 */
    if (c->is_final && c->ckind == MCK_ABSTRACT)
        sema_err(s, c->base.loc, "class '%s' cannot be both 'final' and 'abstract' (规范 7.1)", c->name);
    /* 类型参数作用域保持到这几项检查之后：泛型类里 `override Bag<T>::add ...` 的类型实参
     * 要按本类的类型参数解析（resolve_type 依赖 s->type_params） */
    check_abstract_impls(s, c);
    check_interface_impls(s, c);
    check_override_signatures(s, c);
    check_final_override(s, c);
    s->type_params = saved_tp;
    /* 规范 10.4：复制类型不得拥有资源，因此**不定义析构函数** */
    if (c->is_copy)
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_DESTRUCTOR)
                sema_err(s, m->loc, "copy class '%s' cannot define a destructor "
                                    "(copy types must not own resources)", c->name);
    /* 规范 7.4：枚举的 `extends` 只能是枚举类 */
    if (c->ckind == MCK_ENUM && c->parent) {
        struct mc_class *pc2 = class_parent_view(s, c);
        if (pc2 && pc2->ckind != MCK_ENUM)
            sema_err(s, c->base.loc, "enum '%s' can only extend another enum (got '%s')", c->name, pc2->name);
    }
}

/* ---------- 收集各文件的 package / namespace / import 上下文（规范 4、5） ---------- */
static struct import_ent *new_import(enum import_kind k)
{
    struct import_ent *e = (struct import_ent *)calloc(1, sizeof *e);
    e->kind = k;
    return e;
}

static void collect_units(struct mc_sema *s, const struct mc_node *root)
{
    for (const struct mc_node *it = root; it; it = it->next) {
        struct unit_ctx *u = unit_get(s, it, 1);
        switch (it->kind) {
            case MCN_PACKAGE: {
                struct mc_lexpath *lp = (struct mc_lexpath *)it;
                char *p = join_segs(lp->segs, lp->nsegs);
                if (u->pkg && (!p || strcmp(u->pkg, p) != 0))
                    sema_err(s, it->loc, "file '%s' declares two different packages ('%s' and '%s')",
                             u->file, u->pkg, p ? p : "");
                else if (!u->pkg) u->pkg = p;
                break;
            }
            case MCN_NAMESPACE: {
                struct mc_ident *id = (struct mc_ident *)it;
                set_unit_ns(s, u, id->name, it->loc);
                break;
            }
            case MCN_LIBRARY: {
                /* `library namespace <名>;`：本文件的 namespace 是 <名>，且该 namespace 是**库命名空间**
                 * 库路径（元数据里的库身份）= `package + "." + namespace`（无 package 时为 namespace 名） */
                struct mc_lexpath *lp = (struct mc_lexpath *)it;
                u->is_library = 1;
                u->lib_loc = it->loc;
                if (lp->nsegs >= 1 && lp->segs && lp->segs[0])
                    set_unit_ns(s, u, lp->segs[0], it->loc);
                break;
            }
            case MCN_IMPORT_SIMPLE: case MCN_IMPORT_NS: case MCN_IMPORT_STAR2: {
                struct mc_lexpath *lp = (struct mc_lexpath *)it;
                struct import_ent *e;
                if (it->kind == MCN_IMPORT_STAR2) {
                    /* `import a.b.**;`：路径是**包前缀**，导入其下所有命名空间及其成员 */
                    e = new_import(IMP_PKG_ALL);
                    e->pkg = join_segs(lp->segs, lp->nsegs);
                } else if (lp->member) {
                    /* `import a.b.ns::m;`：显式成员导入 */
                    e = new_import(IMP_MEMBER);
                    e->pkg = join_segs(lp->segs, lp->nsegs - 1);
                    e->ns = lp->nsegs >= 1 ? strdup(lp->segs[lp->nsegs - 1]) : NULL;
                    e->member = strdup(lp->member);
                } else if (it->kind == MCN_IMPORT_NS) {
                    /* `import a.b.ns::*;`：导入命名空间下所有成员 */
                    e = new_import(IMP_MEMBERS);
                    e->pkg = join_segs(lp->segs, lp->nsegs - 1);
                    e->ns = lp->nsegs >= 1 ? strdup(lp->segs[lp->nsegs - 1]) : NULL;
                } else {
                    /* `import a.b.ns;`（点分）先记为待定型：可能是「导入命名空间 ns」，
                     * 也可能是「导入 a.b 的 ns 下的类成员 C」（规范 4.2 的 `import ...Widget;`）
                     * 解析要等全部声明收集完（见 resolve_imports） */
                    e = new_import(IMP_DOTTED);
                    e->segs = lp->segs;
                    e->nsegs = lp->nsegs;
                }
                e->loc = it->loc;
                e->next = u->imports;
                u->imports = e;
                break;
            }
            default: break;
        }
    }
}

/* 内置注解（规范 4.2/15.1）：包 `mortise.util.annotation` 的 namespace `data`，与普通成员一样需 import */
static void register_builtin_annotations(struct mc_sema *s)
{
    static const char *const names[3] = {"Getter", "Setter", "Data"};
    for (int i = 0; i < 3; i++) {
        struct mc_sym *y = new_sym(SYM_ANNOT, names[i]);
        y->pkg = "mortise.util.annotation";
        y->ns = "data";
        y->access = MA_PUBLIC;
        y->symname = names[i];
        add_sym(s->global, y);
    }
}

/* 注解在本文件是否可见（= 是否已 import） */
static struct mc_sym *annot_in_scope(struct mc_sema *s, const char *name)
{
    struct mc_sym *y = find_sym(s->cur, name);
    return (y && y->kind == SYM_ANNOT) ? y : NULL;
}

static int annot_is_builtin(const char *name)
{
    return name && (strcmp(name, "Getter") == 0 || strcmp(name, "Setter") == 0 || strcmp(name, "Data") == 0);
}

/* 注解父链解析：优先常规可见性（当前 namespace / import），**
 * 其次在已加载库的外部注解里按名字查找** —— 跨库父注解的源码里只写 `extends Base`，
 * 消费方通常只 import 子注解；父注解来自依赖库元数据（`ann`/`aparam` 行）
 * 多个同名外部注解 → 视为歧义（返回 NULL，由调用方报 unknown/ambiguous） */
static struct mc_sym *find_annotation_any(struct mc_sema *s, const char *name)
{
    if (!name) return NULL;
    struct mc_sym *y = find_sym(s->cur, name);
    if (y && y->kind == SYM_ANNOT) return y;
    struct mc_sym *hit = NULL;
    int n = 0;
    for (struct mc_sym *q = s->global ? s->global->syms : NULL; q; q = q->next) {
        if (q->kind != SYM_ANNOT) continue;
        if (!q->name || strcmp(q->name, name) != 0) continue;
        if (q != hit) { hit = q; n++; }
    }
    return n == 1 ? hit : NULL;
}

/* 注解的祖先链里是否有 `builtin`（规范 15.1.1：`extends` 继承全部参数与语义，
 * 所以 `annotation Data extends Getter, Setter {}` 也要生成 getter/setter） */
static int annot_descends_from(struct mc_sema *s, const char *name, const char *builtin, int depth)
{
    if (!name || depth > 8) return 0;
    if (strcmp(name, builtin) == 0) return 1;
    struct mc_sym *y = find_annotation_any(s, name);
    struct mc_annot_decl *ad = (y && y->kind == SYM_ANNOT) ? (struct mc_annot_decl *)y->node : NULL;
    if (!ad) return 0;
    for (int i = 0; i < ad->nextends; i++)
        if (annot_descends_from(s, ad->extends[i], builtin, depth + 1)) return 1;
    return 0;
}

/* 注解声明的某个参数（含继承来的父注解参数；depth 防环） */
static struct mc_param *annot_param(struct mc_sema *s, const struct mc_annot_decl *ad, const char *pname, int depth)
{
    if (!ad || depth > 8) return NULL;
    for (const struct mc_node *p = ad->params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        if (pa->name && pname && strcmp(pa->name, pname) == 0) return pa;
    }
    for (int i = 0; i < ad->nextends; i++) {
        struct mc_sym *y = find_annotation_any(s, ad->extends[i]);
        struct mc_annot_decl *pd = (y && y->kind == SYM_ANNOT) ? (struct mc_annot_decl *)y->node : NULL;
        if (!pd) continue;
        struct mc_param *hit = annot_param(s, pd, pname, depth + 1);
        if (hit) return hit;
    }
    return NULL;
}

/* 注解参数名拼写建议（含 extends 链，编辑距离 ≤2） */
static const char *annot_param_typo_hint(struct mc_sema *s, const struct mc_annot_decl *ad, const char *name,
                                         int depth)
{
    static char buf[256];
    if (!ad || !name || strlen(name) < 3 || depth > 8) return "";
    const char *best = NULL;
    int bestd = 3;
    for (const struct mc_node *p = ad->params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (!pa->name || strcmp(pa->name, name) == 0) continue;
        int d = edit_distance_capped(name, pa->name, 2);
        if (d < bestd) { bestd = d; best = pa->name; }
    }
    for (int i = 0; i < ad->nextends; i++) {
        struct mc_sym *y = find_annotation_any(s, ad->extends[i]);
        struct mc_annot_decl *pd = (y && y->kind == SYM_ANNOT) ? (struct mc_annot_decl *)y->node : NULL;
        if (!pd) continue;
        for (const struct mc_node *p = pd->params; p; p = p->next) {
            const struct mc_param *pa = (const struct mc_param *)p;
            if (!pa->name || strcmp(pa->name, name) == 0) continue;
            int d = edit_distance_capped(name, pa->name, 2);
            if (d < bestd) { bestd = d; best = pa->name; }
        }
    }
    if (!best || bestd > 2) return "";
    snprintf(buf, sizeof buf, " (did you mean '%s'?)", best);
    return buf;
}

/* 注解使用点的参数校验（规范 15.1.2）：命名实参匹配声明（含继承）的参数，
 * 参数类型相容；没有默认值的参数需要给出 */
/* 继承链上「没有默认值的参数给值」：父注解（含跨库 `aext`）声明的参数同样适用
 * 子注解若声明同名参数（遮蔽），只需校验一次（annot_param 返回链上第一个） */
static void annot_check_required(struct mc_sema *s, const struct mc_annot_decl *orig,
                                 const struct mc_annot_decl *cur, const struct mc_annot_use *au, int depth)
{
    if (!orig || !cur || depth > 8) return;
    for (const struct mc_node *p = cur->params; p; p = p->next) {
        const struct mc_param *pa = (const struct mc_param *)p;
        if (!pa->name || pa->default_value) continue;
        if (annot_param(s, orig, pa->name, 0) != pa) continue;   /* 被外层声明遮蔽：外层负责校验 */
        int given = 0;
        for (const struct mc_node *a = au->args; a && !given; a = a->next) {
            if (a->kind != MCN_ASSIGN) continue;
            struct mc_assign *as = (struct mc_assign *)a;
            if (as->l && as->l->kind == MCN_IDENT &&
                strcmp(((struct mc_ident *)as->l)->name, pa->name) == 0) given = 1;
        }
        if (!given)
            sema_err(s, au->base.loc, "annotation '@%s' parameter '%s' has no default and is missing",
                     au->name, pa->name);
    }
    for (int i = 0; i < cur->nextends; i++) {
        struct mc_sym *y = find_annotation_any(s, cur->extends[i]);
        struct mc_annot_decl *pd = (y && y->kind == SYM_ANNOT) ? (struct mc_annot_decl *)y->node : NULL;
        annot_check_required(s, orig, pd, au, depth + 1);
    }
}

static void check_annot_args(struct mc_sema *s, const struct mc_annot_decl *ad, const struct mc_annot_use *au)
{
    /* 注解未声明任何参数却给了实参：本地零参数注解**静默忽略**（内置注解走另一分支会报 ——
     * 同类漏检，特性 226）；这里补齐，文案与内置注解那条一致
     * **排除有父注解的情况**：`annotation Data2 extends Marked { }` 自身没有参数，
     * 但可以接收从父注解继承来的参数（特性 189）—— 只加 `!ad->params` 会把这个特性一起拒掉
     * （`test-lib-source` 的"父注解参数"断言会失败） */
    if (!ad->params && ad->nextends == 0 && au->args) {
        sema_err(s, au->base.loc, "annotation '@%s' takes no parameters", au->name);
        return;
    }
    for (const struct mc_node *a = au->args; a; a = a->next) {
        const char *pname = NULL;
        struct mc_node *val = NULL;
        if (a->kind == MCN_ASSIGN) {
            struct mc_assign *as = (struct mc_assign *)a;
            if (as->l && as->l->kind == MCN_IDENT) pname = ((struct mc_ident *)as->l)->name;
            val = as->r;
        } else {
            val = (struct mc_node *)a;   /* 位置实参（无参注解/单参） */
        }
        struct mc_param *pa = pname ? annot_param(s, ad, pname, 0) : NULL;
        if (pname && !pa) {
            sema_err(s, a->loc, "annotation '@%s' has no parameter '%s'%s", au->name, pname,
                     annot_param_typo_hint(s, ad, pname, 0));
            continue;
        }
        if (!pname && (ad->params || ad->nextends)) {
            sema_err(s, a->loc, "annotation '@%s' parameters must be given by name (name = value)", au->name);
            continue;
        }
        if (!pa) continue;
        struct mc_type *vt = check_expr(s, val);
        if (vt && pa->type && !type_compatible(s, pa->type, vt))
            sema_err(s, a->loc, "annotation parameter '%s' expects '%s', got '%s'",
                     pname, type_str(pa->type), type_str(vt));
    }
    /* 没有默认值的参数给值（含从父注解继承来的参数） */
    annot_check_required(s, ad, ad, au, 0);
}

/* 注解使用点检查（规范 4.2/15.1：注解是普通成员，需先 import） */
static void check_annot_uses(struct mc_sema *s, const struct mc_node *uses)
{
    for (const struct mc_node *a = uses; a; a = a->next) {
        const struct mc_annot_use *au = (const struct mc_annot_use *)a;
        if (!au->name || !au->name[0]) continue;
        struct mc_sym *asym = annot_in_scope(s, au->name);
        if (asym) {
            const struct mc_annot_decl *ad = (const struct mc_annot_decl *)asym->node;
            if (!ad) {
                if (au->args)
                    sema_err(s, a->loc, "annotation '@%s' takes no parameters", au->name);
            } else {
                check_annot_args(s, ad, au);
            }
            continue;
        }
        if (annot_is_builtin(au->name))
            sema_err(s, a->loc, "annotation '@%s' is not imported: add "
                                "`import mortise.util.annotation.data::%s;` (内置注解位于包 "
                                "mortise.util.annotation 的 namespace data —— 规范 4.2/15.1)",
                     au->name, au->name);
        else if (find_sym(s->cur, au->name))
            sema_err(s, a->loc, "'%s' is not an annotation", au->name);
        else
            /* 库元数据目前没有注解表：已加载库时把这一点说清楚，并给出可行做法 */
            if (mc_lib_loaded())
                sema_err(s, a->loc, "unknown annotation '@%s' (library metadata does not carry annotation "
                                    "declarations yet; compile the library source instead)",
                         au->name);
            else
                sema_err(s, a->loc, "unknown annotation '@%s'%s", au->name,
                         annot_name_typo_hint(s, au->name));
    }
}

/* 把已加载库（`--lib`，规范 15.4 阶段 2）的外部声明注册进全局符号表
 * 元数据里已经带**限定符号名**（`<pkg>$<ns>$<名字>`）、签名与可见性，故这里不做 mangle、
 * 不经过 `set_decl_namespace`（外部节点没有 unit 上下文）：直接按元数据登记
 * 于是 `import <pkg>.<ns>::m;` / `<ns>::m(...)` / `new <库里的类>(...)` 都能解析
 * 声明本身**不检查函数体**（库已编译过），`is_external` 让 codegen 也跳过发射 */
static void collect_external(struct mc_sema *s)
{
    for (int li = 0; li < mc_lib_count(); li++) {
        for (const struct mc_node *n = mc_lib_decls_of(li); n; n = n->next) {
            if (n->kind == MCN_METHOD) {
                const struct mc_member *m = (const struct mc_member *)n;
                if (!m->name || !m->decl_ns) continue;   /* 无 namespace = 库内文件局部，导不出来 */
                struct mc_sym *sym = new_sym(SYM_FUNC, m->name);
                sym->type = m->type;
                sym->params = m->params;
                sym->node = (struct mc_node *)n;
                sym->ns = m->decl_ns;
                sym->pkg = m->decl_pkg;
                sym->decl_file = n->src_file;
                sym->access = m->access;
                sym->symname = m->symname ? m->symname : m->name;
                /* 同一个符号被**两个库**导出（同名同 pkg/ns，或同一对象被以不同路径加载两次）：
                 * 报错；「按名查找」会静默取第一个，调用到另一个库的实现 */
                for (struct mc_sym *old = s->global->syms; old; old = old->next)
                    if (old->symname && strcmp(old->symname, sym->symname) == 0) {
                        sema_err(s, n->loc, "duplicate external symbol '%s' from library '%s' "
                                            "(loaded twice under different paths, or exported by two libraries)",
                                 sym->symname, sym->decl_file ? sym->decl_file : "?");
                        break;
                    }
                add_sym(s->global, sym);
            } else if (n->kind == MCN_GLOBAL) {
                const struct mc_global *g = (const struct mc_global *)n;
                if (!g->name || !g->decl_ns) continue;   /* 无 namespace 不在 var 行里 */
                struct mc_sym *sym = new_sym(SYM_VAR, g->name);
                sym->type = g->type;
                sym->node = (struct mc_node *)n;
                sym->ns = g->decl_ns;
                sym->pkg = g->decl_pkg;
                sym->decl_file = n->src_file;
                sym->access = g->access;
                sym->symname = g->symname ? g->symname : g->name;
                for (struct mc_sym *old = s->global->syms; old; old = old->next)
                    if (old->symname && strcmp(old->symname, sym->symname) == 0) {
                        sema_err(s, n->loc, "duplicate external symbol '%s' from library '%s' "
                                            "(loaded twice under different paths, or exported by two libraries)",
                                 sym->symname, sym->decl_file ? sym->decl_file : "?");
                        break;
                    }
                add_sym(s->global, sym);
            } else if (n->kind == MCN_ANNOT_DECL) {
                /* 库导出的注解（规范 15.1.2「使用前需先 import」同样适用于库里的注解）：
                 * 注册成 SYM_ANNOT，于是 `import <pkg>.<ns>::Name` / `::*` / `.**` 都能解析 */
                const struct mc_annot_decl *ad = (const struct mc_annot_decl *)n;
                if (!ad->name || !ad->decl_ns) continue;
                struct mc_sym *sym = new_sym(SYM_ANNOT, ad->name);
                sym->node = (struct mc_node *)n;
                sym->ns = ad->decl_ns;
                sym->pkg = ad->decl_pkg;
                sym->decl_file = n->src_file;
                sym->access = ad->access;
                sym->symname = ad->name;
                /* 与函数/类同样做「外部符号重复」检查：两个库导出同名注解时报错，
                 * 「按名查找」静默取第一个，注解参数校验会按错误的那份声明走 */
                for (struct mc_sym *old = s->global->syms; old; old = old->next)
                    if (old->kind == SYM_ANNOT && old->symname && strcmp(old->symname, sym->symname) == 0 &&
                        old->ns && sym->ns && strcmp(old->ns, sym->ns) == 0 &&
                        ((old->pkg && sym->pkg) ? strcmp(old->pkg, sym->pkg) == 0 : old->pkg == sym->pkg)) {
                        sema_err(s, n->loc, "duplicate external symbol '%s' from library '%s' "
                                            "(loaded twice under different paths, or exported by two libraries)",
                                 sym->symname, sym->decl_file ? sym->decl_file : "?");
                        break;
                    }
                add_sym(s->global, sym);
            } else if (n->kind == MCN_CLASS) {
                const struct mc_class *c = (const struct mc_class *)n;
                if (!c->name || !c->decl_ns) continue;
                struct mc_sym *sym = new_sym(SYM_CLASS, c->name);
                sym->node = (struct mc_node *)n;
                sym->ns = c->decl_ns;
                sym->pkg = c->decl_pkg;
                sym->decl_file = n->src_file;
                sym->access = c->access;
                sym->symname = c->symname ? c->symname : c->name;
                for (struct mc_sym *old = s->global->syms; old; old = old->next)
                    if (old->symname && strcmp(old->symname, sym->symname) == 0) {
                        sema_err(s, n->loc, "duplicate external symbol '%s' from library '%s' "
                                            "(loaded twice under different paths, or exported by two libraries)",
                                 sym->symname, sym->decl_file ? sym->decl_file : "?");
                        break;
                    }
                add_sym(s->global, sym);
            }
        }
    }
}

/* 把待定型的点分 import 解析成「命名空间导入」或「成员导入」，并检查所有 import 都能解析 */
static void resolve_imports(struct mc_sema *s, const struct mc_node *root)
{
    (void)root;
    for (struct unit_ctx *u = s->units; u; u = u->next) {
        for (struct import_ent *e = u->imports; e; e = e->next) {
            if (e->kind == IMP_DOTTED) {
                int n = e->nsegs;
                if (n < 1 || !e->segs) { e->kind = IMP_NS; continue; }
                char *pkg_ns = join_segs(e->segs, n - 1);
                const char *ns_nm = e->segs[n - 1];
                if (ns_exists(s, pkg_ns, ns_nm)) {
                    e->kind = IMP_NS; e->pkg = pkg_ns; e->ns = strdup(ns_nm);
                    continue;
                }
                if (n >= 2) {
                    char *pkg_m = join_segs(e->segs, n - 2);
                    const char *ns2 = e->segs[n - 2];
                    const char *mem = e->segs[n - 1];
                    if (ns_exists(s, pkg_m, ns2) && find_sym_q(s, pkg_m, ns2, mem)) {
                        e->kind = IMP_MEMBER; e->pkg = pkg_m;
                        e->ns = strdup(ns2); e->member = strdup(mem);
                        continue;
                    }
                    free(pkg_m);
                }
                free(pkg_ns);
                {
                    char ipath[200];
                    snprintf(ipath, sizeof ipath, "%s", join_segs(e->segs, n));
                    sema_err(s, e->loc,
                             "cannot resolve import '%s' (no such namespace or member in this unit)%s",
                             ipath, import_path_typo_hint(s, ipath));
                }
                e->kind = IMP_NS;   /* 已报错：退化为空导入，避免后续重复报错 */
                e->ns = strdup(ns_nm);
                continue;
            }
            /* 已定型的 import：确认目标存在 */
            if (e->kind == IMP_NS || e->kind == IMP_MEMBERS || e->kind == IMP_MEMBER) {
                if (!e->ns || !ns_exists(s, e->pkg, e->ns)) {
                    /* 命名空间存在但**包不同**时给出针对性提示（import 路径 = `<package>.<namespace>`） */
                    const char *other = NULL;
                    for (struct mc_sym *y = s->global->syms; y; y = y->next)
                        if (e->ns && y->ns && strcmp(y->ns, e->ns) == 0) { other = y->pkg; break; }
                    if (other || (e->ns && ns_exists(s, NULL, e->ns)))
                        sema_err(s, e->loc, "cannot resolve import: namespace '%s' is declared in package '%s', "
                                            "not '%s' (import path = <package>.<namespace>)",
                                 e->ns, other ? other : "<none>", e->pkg ? e->pkg : "<none>");
                    else
                        sema_err(s, e->loc, "cannot resolve import: namespace '%s' of package '%s' "
                                            "is not declared in this unit%s",
                                 e->ns ? e->ns : "?", e->pkg ? e->pkg : "<none>",
                                 ns_name_typo_hint(s, e->ns));
                } else if (e->kind == IMP_MEMBER && !find_sym_q(s, e->pkg, e->ns, e->member)) {
                    sema_err(s, e->loc, "cannot resolve import: namespace '%s' has no member '%s'%s",
                             e->ns, e->member ? e->member : "?",
                             ns_member_typo_hint(s, e->ns, e->member));
                }
            } else if (e->kind == IMP_PKG_ALL) {
                int found = 0;
                for (struct mc_sym *y = s->global->syms; y && !found; y = y->next)
                    if (y->ns && pkg_prefix(y->pkg, e->pkg)) found = 1;
                if (!found)
                    sema_err(s, e->loc, "cannot resolve import '%s.**' (no namespace under that package)",
                             e->pkg ? e->pkg : "");
            }
        }
    }
}

/* 未使用的私有成员 / 文件局部函数（--warnings）：只报确定没用到的，避免噪声 */
static void warn_unused_members(struct mc_sema *s, const struct mc_node *root)
{
    if (!g_warnings) return;
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind == MCN_CLASS) {
            const struct mc_class *c = (const struct mc_class *)n;
            /* 未使用的「文件局部 / private / self」类（含枚举、接口）：只报确定没被类型或值使用过的
             * 跳过：外部声明、泛型特化实例（名字含 '$'）、下划线前缀（有意忽略） */
            if (!c->base.is_external && c->name && c->name[0] != '_' && !strchr(c->name, '$') &&
                (!c->decl_ns || c->access == MA_PRIVATE || c->access == MA_SELF)) {
                for (struct mc_sym *y = s->global ? s->global->syms : NULL; y; y = y->next) {
                    if (y->kind != SYM_CLASS || y->node != (const struct mc_node *)c) continue;
                    if (!y->used) {
                        const char *kind = c->ckind == MCK_INTERFACE ? "interface"
                                         : c->ckind == MCK_ENUM ? "enum" : "class";
                        sema_warn(s, c->base.loc, "%s '%s' is never used", kind, c->name);
                    }
                    break;
                }
            }
            for (const struct mc_node *m = c->members; m; m = m->next) {
                if (m->kind == MCN_FIELD) {
                    const struct mc_member *f = (const struct mc_member *)m;
                    /* private 字段一律检查；文件局部/private/self 类**所有**字段都算「内部实现」，
                     * 未使用同样告警（这类类不会跨文件暴露） */
                    int internal_class = !c->decl_ns || c->access == MA_PRIVATE || c->access == MA_SELF;
                    if ((f->access == MA_PRIVATE || internal_class) && !f->used && f->name &&
                        f->name[0] != '_')
                        sema_warn(s, f->base.loc, "%s '%s.%s' is never used",
                                  f->access == MA_PRIVATE ? "private field" : "field",
                                  c->name ? c->name : "?", f->name);
                } else if (m->kind == MCN_METHOD) {
                    const struct mc_member *f = (const struct mc_member *)m;
                    if (f->generics || f->is_generic_inst) continue;   /* 模板不报未使用 */
                    if (f->access == MA_PRIVATE && f->body && !f->used && f->name && f->name[0] != '_')
                        sema_warn(s, f->base.loc, "private method '%s.%s' is never used",
                                  c->name ? c->name : "?", f->name);
                } else if ((m->kind == MCN_TRANSFORM || m->kind == MCN_FROM) && c->ckind != MCK_ENUM) {
                    /* 私有用户转换从未被任何转换点使用（枚举的 transform 是合成的，跳过） */
                    const struct mc_member *f = (const struct mc_member *)m;
                    if (f->access == MA_PRIVATE && f->body && !f->used)
                        sema_warn(s, f->base.loc, "private %s '%s -> %s' is never used",
                                  m->kind == MCN_TRANSFORM ? "transform" : "from",
                                  m->kind == MCN_TRANSFORM ? (c->name ? c->name : "?") : type_str(f->type),
                                  m->kind == MCN_TRANSFORM ? type_str(f->type) : (c->name ? c->name : "?"));
                }
            }
        } else if (n->kind == MCN_METHOD) {
            const struct mc_member *f = (const struct mc_member *)n;
            if (f->generics || f->is_generic_inst) continue;   /* 模板不报未使用 */
            if (f->decl_ns || !f->body || !f->name || strcmp(f->name, "main") == 0) continue;
            if (f->is_export) continue;   /* 外部调用入口，不按 Mortise 调用点判未使用 */
            if (f->name[0] == '_') continue;   /* 下划线前缀 = 有意忽略 */
            for (struct mc_sym *y = s->global ? s->global->syms : NULL; y; y = y->next) {
                if (y->kind == SYM_FUNC && y->node == n) {
                    if (!y->used) sema_warn(s, f->base.loc, "function '%s' is never used", f->name);
                    break;
                }
            }
        }
    }
}

/* 未使用 import 警告（--warnings）：在全部检查后，对没被解析路径命中的 import 项告警
 * 只告警已成功定型的 import（解析失败的已报错） */
static void warn_unused_imports(struct mc_sema *s)
{
    if (!g_warnings) return;
    for (struct unit_ctx *u = s->units; u; u = u->next)
        for (struct import_ent *e = u->imports; e; e = e->next) {
            if (e->used) continue;
            char name[512];
            if (e->segs && e->nsegs > 0) snprintf(name, sizeof name, "%s", join_segs(e->segs, e->nsegs));
            else if (e->member && e->ns) snprintf(name, sizeof name, "%s%s%s.%s", e->pkg ? e->pkg : "",
                                                  e->pkg ? "." : "", e->ns, e->member);
            else if (e->ns) snprintf(name, sizeof name, "%s%s%s", e->pkg ? e->pkg : "",
                                     e->pkg ? "." : "", e->ns);
            else snprintf(name, sizeof name, "%s.**", e->pkg ? e->pkg : "");
            sema_warn(s, e->loc, "unused import '%s'", name);
        }
}

/* 规范 5：共用同一 namespace 的文件，其 package 相同 */
static void check_ns_pkg(struct mc_sema *s)
{
    for (struct unit_ctx *u = s->units; u; u = u->next) {
        if (!u->ns) continue;
        for (struct unit_ctx *v = s->units; v; v = v->next) {
            if (v == u || !v->ns || strcmp(v->ns, u->ns) != 0) continue;
            if (v->unit_id <= u->unit_id) continue;   /* 每对文件只报一次（按文件序号定方向） */
            if (!pkgeq(v->pkg, u->pkg)) {
                /* 报在 v 文件的第一个顶层项上（比 line 0 col 0 可读） */
                mc_src_loc loc = (mc_src_loc){0, 0};
                for (const struct mc_node *n = s->root; n; n = n->next)
                    if (n->unit_id == v->unit_id) { loc = n->loc; break; }
                sema_err(s, loc,
                         "namespace '%s' is declared with different packages ('%s' in %s and '%s' in %s); "
                         "规范 5 requires the same package", u->ns,
                         u->pkg ? u->pkg : "", u->file, v->pkg ? v->pkg : "", v->file);
            }
        }
    }
}

/* 库单元检查（规范 15.4.1 + 作者决定）：
 *  - `library namespace X;` 声明的单元其 namespace 就是库的命名空间
 *  - `library` 声明的单元**不应含 `main`**（库无入口）→ 报错
 *  - 规范路径缺失时报错（导入方要靠它索引）
 *  - 无 `main` 且无 `library` 的单元按**隐式库**处理（规范 15.4.1「无 main 默认按 .lib 处理」），不算错误
 * 无 main 的单元在 `--elf`（可执行）模式下由 CLI 拒绝，见 main.c */
static void check_library_units(struct mc_sema *s, const struct mc_node *root)
{
    for (struct unit_ctx *u = s->units; u; u = u->next) {
        /* 隐式库：没有 main 也没有 library 声明 → 补一个规范路径（包 + 命名空间） */
        if (!u->is_library) {
            if (u->has_main) continue;
            u->is_library = 2;   /* 2 = 隐式库（元数据仍标注） */
        }
        if (!u->lib_path) {
            /* 库路径（规范 15.4.2 的「规范包路径」）：package + "." + namespace，无 package 时就是 namespace 名 */
            if (u->pkg && u->ns) {
                size_t n = strlen(u->pkg) + strlen(u->ns) + 2;
                char *p = (char *)malloc(n);
                snprintf(p, n, "%s.%s", u->pkg, u->ns);
                u->lib_path = p;
            } else if (u->ns) {
                u->lib_path = strdup(u->ns);
            } else if (u->pkg) {
                u->lib_path = strdup(u->pkg);
            }
        }
        if (!u->lib_path) {
            /* 隐式库（无 main、无 library 声明、也没有 package/namespace）：成员本来就是文件局部的，
             * 导不出任何东西，路径只用于元数据标识 → 用源文件名兜底，不报错 */
            const char *base = u->file;
            for (const char *q = u->file; *q; q++) if (*q == '/') base = q + 1;
            size_t n = strlen(base) + 1;
            char *p = (char *)malloc(n);
            snprintf(p, n, "%s", base);
            char *dot = strrchr(p, '.');
            if (dot && strcmp(dot, ".mortise") == 0) *dot = 0;
            u->lib_path = p;
        }
        if (u->has_main && u->is_library == 1) {
            mc_src_loc loc = u->lib_loc;
            for (const struct mc_node *n = root; n; n = n->next)
                if (n->unit_id == u->unit_id && n->kind == MCN_METHOD &&
                    ((struct mc_member *)n)->name && strcmp(((struct mc_member *)n)->name, "main") == 0) {
                    loc = n->loc; break;
                }
            sema_err(s, loc, "library unit '%s' must not define 'main' (a library has no entry point, "
                             "规范 15.4.1; remove the `library` declaration to build an executable)", u->file);
        }
    }
}

/* ---------- 收集顶层声明 ---------- */
static void collect_top(struct mc_sema *s, const struct mc_node *root)
{
    for (const struct mc_node *it = root; it; it = it->next) {
        struct unit_ctx *u = unit_get(s, it, 0);
        switch (it->kind) {
            case MCN_CLASS: {
                struct mc_class *c = (struct mc_class *)it;
                /* 类的身份是**限定符号名**（`mc_type.resolved` 把解析结果穿进类型，codegen 按
                 * 符号名查找）→ 与函数同规则：**不同 namespace 的同名类可以共存**
                 * 仍冲突的两种情形：① 同一 (pkg, namespace) 内重名（发射符号相同）
                 * ② 两个**文件局部**类重名 —— 类名不做文件前缀（见 3.5n），符号名仍是源码名 */
                struct mc_sym *sym = new_sym(SYM_CLASS, c->name);
                sym->node = (struct mc_node *)c;
                set_decl_namespace(s, sym, c->access);
                c->decl_pkg = sym->pkg; c->decl_ns = sym->ns; c->symname = sym->symname;
                c->decl_file = sym->decl_file;   /* 成员级访问修饰符判定用（规范 6.2） */
                for (struct mc_sym *old = s->global->syms; old; old = old->next) {
                    if (strcmp(old->name, c->name) != 0) continue;
                    if (old->kind == SYM_FUNC) {
                        sema_err(s, c->base.loc,
                                 "duplicate declaration of '%s' (already declared as a function)", c->name);
                        break;
                    }
                    if (old->kind == SYM_VAR && old->node && old->node->kind == MCN_GLOBAL &&
                        func_same_scope(old, sym)) {
                        sema_err(s, c->base.loc,
                                 "duplicate declaration of '%s' (already declared as global data)", c->name);
                        break;
                    }
                    if (old->kind != SYM_CLASS) continue;
                    if (old->symname && sym->symname && strcmp(old->symname, sym->symname) == 0) {
                        if (!sym->ns)
                            sema_err(s, c->base.loc,
                                     "duplicate declaration of class '%s': both declarations are file-local "
                                     "(no namespace), so they would emit the same symbol '%s'; give one of them "
                                     "a namespace (规范 5)", c->name, sym->symname);
                        else
                            sema_err(s, c->base.loc, "duplicate declaration of class '%s' in namespace '%s'",
                                     c->name, sym->ns);
                        break;
                    }
                }
                add_sym(s->global, sym);
                break;
            }
            case MCN_ANNOT_DECL: {
                /* 用户注解（规范 15.1.1）：按普通顶层成员登记（pkg/ns/可见性同函数），
                 * 使用前需 import；参数（含默认值）留在节点上供使用点校验 */
                struct mc_annot_decl *ad = (struct mc_annot_decl *)it;
                if (!ad->name) break;
                struct mc_sym *sym = new_sym(SYM_ANNOT, ad->name);
                sym->node = (struct mc_node *)ad;
                set_decl_namespace(s, sym, ad->access);
                /* 盖章到节点：codegen 的 `ann` 元数据行与跨单元注册都要用 */
                ad->decl_pkg = sym->pkg;
                ad->decl_ns = sym->ns;
                for (struct mc_sym *old = s->global->syms; old; old = old->next) {
                    /* 身份 = 限定符号名（同一 pkg/ns 内同名才是真重复；不同 namespace 可同名） */
                    if (old->kind == SYM_ANNOT && strcmp(old->name, ad->name) == 0 &&
                        old->symname && sym->symname && strcmp(old->symname, sym->symname) == 0) {
                        sema_err(s, ad->base.loc, "duplicate declaration of annotation '%s' in namespace '%s'",
                                 ad->name, sym->ns ? sym->ns : "(none)");
                        break;
                    }
                    if (old->kind == SYM_CLASS && strcmp(old->name, ad->name) == 0) {
                        sema_err(s, ad->base.loc,
                                 "duplicate declaration of '%s' (already declared as a class)", ad->name);
                        break;
                    }
                }
                add_sym(s->global, sym);
                break;
            }
            case MCN_METHOD: {
                struct mc_member *m = (struct mc_member *)it;
                if (m->name && strcmp(m->name, "main") == 0 && u && !m->is_extern) u->has_main = 1;
                struct mc_sym *sym = new_sym(SYM_FUNC, m->name);
                sym->type = m->type;
                sym->params = m->params;
                sym->node = (struct mc_node *)m;
                set_decl_namespace(s, sym, m->access);
                m->decl_pkg = sym->pkg; m->decl_ns = sym->ns; m->symname = sym->symname;
                /* 编译器内建声明：mortise.arch.x86_64 的 extern asm()/asmVoid() */
                if (m->is_extern && sym->pkg && strcmp(sym->pkg, "mortise.arch") == 0 &&
                    sym->ns && strcmp(sym->ns, "x86_64") == 0 && m->name &&
                    (strcmp(m->name, "asm") == 0 || strcmp(m->name, "asmVoid") == 0))
                    m->is_builtin_asm = 1;
                /* 函数之间的重名/重载/同签名重复需要
                 * **参数签名**，而签名要在类符号齐备之后才能算 ⇒ 这里只注册符号，
                 * 重复/重载判定推迟到 resolve_function_declarations()（collect_top 之后）
                 * 与类/枚举/接口同名的跨种类冲突不需要签名，保持注册时判定（顺序语义不变） */
                for (struct mc_sym *old = s->global->syms; old; old = old->next) {
                    if (strcmp(old->name, m->name) != 0) continue;
                    if (old->kind == SYM_CLASS) {
                        sema_err(s, m->base.loc, "duplicate declaration of '%s' "
                                 "(already declared as a class/enum/interface)", m->name);
                        break;
                    }
                    if (old->kind == SYM_VAR && old->node && old->node->kind == MCN_GLOBAL &&
                        func_same_scope(old, sym)) {
                        sema_err(s, m->base.loc, "duplicate declaration of '%s' "
                                 "(already declared as global data)", m->name);
                        break;
                    }
                }
                add_sym(s->global, sym);
                break;
            }
            case MCN_GLOBAL: {
                struct mc_global *g = (struct mc_global *)it;
                if (!g->name) break;
                struct mc_sym *sym = new_sym(SYM_VAR, g->name);
                sym->type = g->type;
                sym->node = (struct mc_node *)g;
                sym->is_final = g->is_final;
                set_decl_namespace(s, sym, g->access);
                g->decl_pkg = sym->pkg; g->decl_ns = sym->ns; g->decl_file = sym->decl_file;
                g->symname = sym->symname;
                for (struct mc_sym *old = s->global->syms; old; old = old->next) {
                    if (!old->name || strcmp(old->name, g->name) != 0) continue;
                    if (!func_same_scope(old, sym)) continue;
                    if (old->kind == SYM_VAR && old->node && old->node->kind == MCN_GLOBAL) {
                        if (g->is_extern && ((const struct mc_global *)old->node)->is_extern) {
                            sema_err(s, g->base.loc, "duplicate extern declaration of data '%s' in this unit (remove one of them)", g->name);
                        } else if (!g->is_extern && ((const struct mc_global *)old->node)->is_extern) {
                            sema_err(s, g->base.loc, "extern declaration of data '%s' conflicts with its definition in this unit (remove one of them)", g->name);
                        } else if (g->is_extern && !((const struct mc_global *)old->node)->is_extern) {
                            sema_err(s, g->base.loc, "extern declaration of data '%s' conflicts with its definition in this unit (remove one of them)", g->name);
                        } else if (g->decl_ns)
                            sema_err(s, g->base.loc, "duplicate declaration of global data '%s' in namespace '%s'", g->name, g->decl_ns);
                        else
                            sema_err(s, g->base.loc, "duplicate declaration of global data '%s' in this file (no namespace)", g->name);
                        break;
                    }
                    if (old->kind == SYM_FUNC) {
                        sema_err(s, g->base.loc, "duplicate declaration of '%s' (already declared as a function)", g->name);
                        break;
                    }
                    if (old->kind == SYM_CLASS || old->kind == SYM_ANNOT) {
                        sema_err(s, g->base.loc, "duplicate declaration of '%s' (already declared as a class/enum/interface/annotation)", g->name);
                        break;
                    }
                }
                add_sym(s->global, sym);
                break;
            }
            default:
                break;
        }
        (void)u;
    }
}

/* ---------- 顶层函数重载 ----------
 * 声明侧：签名（sig_text）、重载集合的发射符号后缀、重复声明与入口检查
 * 顺序：在 collect_top 之后（类符号已注册、import 已定型）才能解析形参类型
 * 且在 check_top 之前（调用点要用选择结果 resolved_decl / 符号） */


/* 全部顶层函数的签名键（本地 + 预编译库导出）；形参类型解析是**静默**的：
 * 正式的未知类型诊断仍由 check_top 的 check_func_body 报（同一条只出一次） */
static void compute_function_sigs(struct mc_sema *s, const struct mc_node *root)
{
    struct unit_ctx *saved = s->uctx;
    int saved_quiet = g_sema_quiet;
    g_sema_quiet = 1;
    for (const struct mc_node *it = root; it; it = it->next) {
        if (it->kind != MCN_METHOD) continue;
        struct mc_member *m = (struct mc_member *)it;
        if (m->sig_text) continue;
        s->uctx = unit_get(s, it, 0);
        struct mc_node *saved_tp = s->type_params;
        if (m->generics) s->type_params = param_chain_join(NULL, m->generics->params);
        for (struct mc_node *p = m->params; p; p = p->next)
            resolve_type(s, ((struct mc_param *)p)->type);
        m->sig_text = sig_key_of_params(m->params);
        s->type_params = saved_tp;
    }
    /* 预编译库导出的函数：元数据 fn 行加载的节点也补签名（其发射符号仍用元数据符号，不重算） */
    for (int li = 0; li < mc_lib_count(); li++) {
        for (const struct mc_node *n = mc_lib_decls_of(li); n; n = n->next) {
            if (n->kind != MCN_METHOD) continue;
            struct mc_member *m = (struct mc_member *)n;
            if (m->sig_text || !m->name) continue;
            for (struct mc_node *p = m->params; p; p = p->next)
                resolve_type(s, ((struct mc_param *)p)->type);
            m->sig_text = sig_key_of_params(m->params);
        }
    }
    g_sema_quiet = saved_quiet;
    s->uctx = saved;
}

/* 重载集合的发射符号：**同一作用域内同名且签名不同**的函数多于一个时，symname = 基础符号 + sig
 * 非重载函数符号完全不变（设计 §1）；main 不参与（保持裸名 main）
 * 同时把后缀写回节点（codegen 的 fn 定义/元数据都用 m->symname） */
static void finalize_function_symbols(struct mc_sema *s)
{
    for (struct mc_sym *a = s->global->syms; a; a = a->next) {
        if (a->kind != SYM_FUNC || !a->node || a->node->is_external) continue;
        if (!a->name || strcmp(a->name, "main") == 0) continue;
        const struct mc_member *ma = (const struct mc_member *)a->node;
        if (ma->is_builtin_asm) {
            /* 内建重载不进运行时符号表，但元数据 asmfn 需要唯一符号名 */
            if (a->symname && ma->sig_text && !strstr(a->symname, ma->sig_text)) {
                size_t n = strlen(a->symname) + strlen(ma->sig_text) + 1;
                char *nn = (char *)malloc(n);
                if (nn) {
                    snprintf(nn, n, "%s%s", a->symname, ma->sig_text);
                    a->symname = nn;
                    ((struct mc_member *)a->node)->symname = nn;
                }
            }
            continue;
        }
        if (ma->is_export || ma->is_extern) continue;   /* 简单名固定 */
        if (!ma->sig_text) continue;
        int total = 0, distinct = 0;
        const char *first_sig = NULL;
        for (struct mc_sym *b = s->global->syms; b; b = b->next) {
            if (b->kind != SYM_FUNC || !b->node || b->node->is_external) continue;
            if (!func_same_scope(a, b)) continue;
            total++;
            const char *bs = ((const struct mc_member *)b->node)->sig_text;
            if (!first_sig) first_sig = bs;
            else if (!sig_key_eq(bs, first_sig)) distinct = 1;
        }
        if (total < 2 || !distinct || !a->symname) continue;   /* 非重载集合：符号不变 */
        size_t n = strlen(a->symname) + strlen(ma->sig_text) + 1;
        char *nn = (char *)malloc(n);
        if (!nn) continue;
        snprintf(nn, n, "%s%s", a->symname, ma->sig_text);
        a->symname = nn;
        ((struct mc_member *)a->node)->symname = nn;
    }
}

/* 泛型声明的形参类型同一性：类型参数按**声明位置**编号比较（T 与 U 等价），
 * 用于「同名、同形但类型参数换名」的重复声明判定 */
static int type_param_index_of(const struct mc_node *gparams, const char *name)
{
    if (!name) return -1;
    int i = 0;
    for (const struct mc_node *p = gparams; p; p = p->next, i++)
        if (((const struct mc_param *)p)->name && strcmp(((const struct mc_param *)p)->name, name) == 0)
            return i;
    return -1;
}

static int generic_param_type_same(const struct mc_node *ga, const struct mc_type *a,
                                   const struct mc_node *gb, const struct mc_type *b)
{
    if (!a || !b) return a == b;
    if (a->tkind != b->tkind) return 0;
    if (a->tkind == MT_PRIMARY) {
        int ia = type_param_index_of(ga, a->name);
        int ib = type_param_index_of(gb, b->name);
        if (ia >= 0 || ib >= 0) return ia >= 0 && ib >= 0 && ia == ib;
        if (!a->name || !b->name || strcmp(a->name, b->name) != 0) return 0;
        const struct mc_node *pa = a->generics ? a->generics->params : NULL;
        const struct mc_node *pb = b->generics ? b->generics->params : NULL;
        for (; pa && pb; pa = pa->next, pb = pb->next)
            if (!generic_param_type_same(ga, ((const struct mc_param *)pa)->type,
                                         gb, ((const struct mc_param *)pb)->type))
                return 0;
        return !pa && !pb;
    }
    return generic_param_type_same(ga, a->elem, gb, b->elem);
}

static int generic_decl_same(const struct mc_member *a, const struct mc_member *b)
{
    if (!a->generics || !b->generics) return 0;
    const struct mc_node *ga = a->generics->params;
    const struct mc_node *gb = b->generics->params;
    for (const struct mc_node *pa = a->params, *pb = b->params; ; pa = pa->next, pb = pb->next) {
        if (!pa || !pb) return !pa && !pb;
        const struct mc_param *x = (const struct mc_param *)pa;
        const struct mc_param *y = (const struct mc_param *)pb;
        if (x->varargs != y->varargs) return 0;
        if (!generic_param_type_same(ga, x->type, gb, y->type)) return 0;
    }
}

/* 声明重复检查（设计 §2）：同作用域 + 同参数签名 = 重复；不同签名是重载
 * main 不可重载（任何第二个 main 都报重复入口）；诊断落在**后一个**声明处 */
static void check_function_declarations(struct mc_sema *s, const struct mc_node *root)
{
    int n = 0;
    for (const struct mc_node *it = root; it; it = it->next)
        if (it->kind == MCN_METHOD) n++;
    if (n == 0) return;
    const struct mc_member **fn = (const struct mc_member **)calloc((size_t)n, sizeof *fn);
    const struct mc_sym **sy = (const struct mc_sym **)calloc((size_t)n, sizeof *sy);
    if (!fn || !sy) { free(fn); free(sy); return; }
    int k = 0;
    for (const struct mc_node *it = root; it; it = it->next) {
        if (it->kind != MCN_METHOD) continue;
        const struct mc_member *m = (const struct mc_member *)it;
        if (!m->name) continue;
        const struct mc_sym *sym = NULL;
        for (struct mc_sym *y = s->global->syms; y; y = y->next)
            if (y->kind == SYM_FUNC && y->node == it) { sym = y; break; }
        if (!sym) continue;
        if (strcmp(m->name, "main") == 0) {
            for (int i = 0; i < k; i++)
                if (fn[i]->name && strcmp(fn[i]->name, "main") == 0) {
                    sema_err(s, m->base.loc,
                             "duplicate entry point 'main' (main cannot be overloaded)");
                    break;
                }
        } else {
            for (int i = 0; i < k; i++) {
                if (!func_same_scope(sy[i], sym)) continue;
                if (m->is_extern || fn[i]->is_extern) continue;   /* extern 与定义/声明的冲突由下方规则报 */
                if (!sig_key_eq(fn[i]->sig_text, m->sig_text) && !generic_decl_same(fn[i], m)) continue;
                if (sym->ns)
                    sema_err(s, m->base.loc,
                             "duplicate function '%s' with the same parameter types in namespace '%s' "
                             "(return type is not part of the overload signature)", m->name, sym->ns);
                else
                    sema_err(s, m->base.loc,
                             "duplicate function '%s' with the same parameter types "
                             "(return type is not part of the overload signature)", m->name);
                break;
            }
        }
        fn[k] = m;
        sy[k] = sym;
        k++;
    }
    /* 与**已加载库导出的函数**同作用域同名：重复定义（跨单元的同名重载集合无法协调符号后缀，
     * 拒绝）；这条同时兜住「用依赖库重建同名导出」的循环依赖构造 */
    for (int i = 0; i < k; i++) {
        if (!sy[i]->ns) continue;   /* 库只导出命名空间函数 */
        for (struct mc_sym *y = s->global->syms; y; y = y->next) {
            if (y->kind != SYM_FUNC || !y->node || !y->node->is_external) continue;
            if (!func_same_scope(y, sy[i])) continue;
            sema_err(s, fn[i]->base.loc,
                     "duplicate declaration of function '%s' in namespace '%s' "
                     "(the name is already exported by a loaded library)",
                     fn[i]->name, sy[i]->ns);
            break;
        }
    }
    /* 不同文件的两个**文件局部**函数最终发射同一符号（输入文件词干相同）：显式报错 */
    for (int i = 0; i < k; i++) {
        if (sy[i]->ns || !sy[i]->symname || (fn[i]->name && strcmp(fn[i]->name, "main") == 0)) continue;
        for (int j = 0; j < i; j++) {
            if (sy[j]->ns || !sy[j]->symname) continue;
            if (sy[i]->decl_file && sy[j]->decl_file &&
                strcmp(sy[i]->decl_file, sy[j]->decl_file) == 0) continue;
            if (strcmp(sy[i]->symname, sy[j]->symname) != 0) continue;
            sema_err(s, fn[i]->base.loc,
                     "duplicate declaration of function '%s' (both declarations are file-local "
                     "and would emit the same symbol '%s'; give one of them a namespace — 规范 5)",
                     fn[i]->name, sy[i]->symname);
            break;
        }
    }
    /* export / extern（规范 19）：简单符号名、重载、泛型、main 与同单元重名约束 */
    for (int i = 0; i < k; i++) {
        const struct mc_member *m = fn[i];
        if (!m || (!m->is_export && !m->is_extern)) continue;
        if (m->name && strcmp(m->name, "main") == 0) {
            sema_err(s, m->base.loc, m->is_export
                     ? "entry point 'main' cannot be exported (main already has the bare symbol 'main'; remove 'export')"
                     : "entry point 'main' cannot be declared 'extern' (main is the entry definition)");
            continue;
        }
        if (m->generics) {
            sema_err(s, m->base.loc, m->is_export
                     ? "exported function '%s' cannot be generic (remove 'export' or specialize the function)"
                     : "extern function '%s' cannot be generic (remove 'extern' or specialize the function)",
                     m->name);
            continue;
        }
        if (m->is_export && sy[i]) {
            for (int j = 0; j < k; j++) {
                if (j == i || !fn[j] || !sy[j] || !func_same_scope(sy[i], sy[j])) continue;
                if (fn[j]->is_extern) continue;   /* 与 extern 的冲突由 extern 规则报 */
                if (sig_key_eq(fn[i]->sig_text, fn[j]->sig_text) || generic_decl_same(fn[i], fn[j]))
                    continue;   /* 同签名重复由上面的重名检查负责 */
                sema_err(s, m->base.loc,
                         "exported function '%s' cannot be overloaded (export requires a unique simple symbol name)",
                         m->name);
                break;
            }
        }
        if (m->is_extern) {
            int conflict = 0;
            for (int j = 0; j < k && !conflict; j++) {
                if (j == i || !fn[j] || !fn[j]->name || !m->name) continue;
                if (strcmp(fn[j]->name, m->name) != 0) continue;
                if (!fn[j]->is_extern) {
                    sema_err(s, m->base.loc,
                             "extern declaration of function '%s' conflicts with its definition in this unit (remove one of them)",
                             m->name);
                    conflict = 1;
                }
            }
            if (!conflict && !m->is_builtin_asm)
                for (int j = 0; j < i; j++) {
                    if (!fn[j] || !fn[j]->is_extern || !fn[j]->name || !m->name) continue;
                    if (strcmp(fn[j]->name, m->name) != 0) continue;
                    sema_err(s, m->base.loc,
                             "duplicate extern declaration of function '%s' in this unit (remove one of them)", m->name);
                    break;
                }
        }
        /* 同单元内两个 export 的裸名重复（跨 namespace / 文件同样） */
        if (m->is_export && m->name) {
            for (int j = 0; j < i; j++) {
                if (!fn[j] || !fn[j]->is_export || !fn[j]->name) continue;
                if (strcmp(fn[j]->name, m->name) != 0) continue;
                if (sy[i] && sy[j] && func_same_scope(sy[i], sy[j])) continue;   /* 同作用域已按重载/重名处理 */
                sema_err(s, m->base.loc,
                         "duplicate exported symbol '%s' (export uses the simple function name; declare unique function names in this unit)",
                         m->name);
                break;
            }
        }
    }
    free(fn);
    free(sy);
}

static void resolve_function_declarations(struct mc_sema *s, const struct mc_node *root)
{
    compute_function_sigs(s, root);
    finalize_function_symbols(s);
    check_function_declarations(s, root);
}

/* 预扫描：给每个类的 `extends` / `implements` **盖章**（解析结果）
 * 在 check_top 之前跑：类型兼容性判定（如 `Kind k = item;`）可能在任何类被检查之前就用到它，
 * 而且 `implements` 的名字按**声明所在文件**的上下文解析（当前检查文件的上文不适用） */
static void stamp_super_refs(struct mc_sema *s, const struct mc_node *root)
{
    for (const struct mc_node *it = root; it; it = it->next) {
        if (it->kind != MCN_CLASS) continue;
        s->uctx = unit_get(s, it, 0);      /* 切到**声明文件**的上下文 */
        struct mc_class *c = (struct mc_class *)it;
        c->parent_resolved = class_parent(s, c);
        for (struct mc_node *im = c->implements; im; im = im->next)
            ((struct mc_ident *)im)->iface_resolved = class_of_iface_ref(s, im);
    }
    s->uctx = NULL;
}

/* ---------- 顶层全局数据（规范：全局数据） ---------- */
static char *sema_decode_string(const char *raw, int *out_len)
{
    int len = raw ? (int)strlen(raw) : 0;
    char *out = (char *)malloc((size_t)len + 1);
    if (!out) { if (out_len) *out_len = 0; return NULL; }
    int o = 0, i = 1;
    while (i < len - 1) {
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
    if (out_len) *out_len = o;
    return out;
}

static int const_global_eval(struct mc_sema *s, struct mc_node *n, long long *out, int depth);

static int const_global_eval_cast_ok(const struct mc_type *t)
{
    if (!t) return 0;
    if (t->tkind == MT_PTR) return 1;
    if (t->tkind == MT_PRIMARY && t->name)
        return is_integer_name(t->name) || strcmp(t->name, "bool") == 0;
    return 0;
}

/* 全局初值常量求值：整数/布尔/字符字面量、算术位运算、显式整数↔指针转换、
 * 对 final 标量全局常量的引用；失败返回 0（调用方报非恒定初值） */
static int const_global_eval(struct mc_sema *s, struct mc_node *n, long long *out, int depth)
{
    if (!n || depth > 64) return 0;
    switch (n->kind) {
        case MCN_INT_LIT: *out = ((struct mc_int_lit *)n)->value; return 1;
        case MCN_CHAR_LIT: {
            const char *t = ((struct mc_str_lit *)n)->text;
            if (!t || !t[0]) return 0;
            if (t[1] == '\\' && t[2]) {
                char e = t[2];
                if (e == 'x') {
                    int v = 0, k = 0;
                    for (const char *q = t + 3; *q && *q != '\'' && k < 2; q++, k++) {
                        int hv;
                        if (*q >= '0' && *q <= '9') hv = *q - '0';
                        else if (*q >= 'a' && *q <= 'f') hv = *q - 'a' + 10;
                        else if (*q >= 'A' && *q <= 'F') hv = *q - 'A' + 10;
                        else break;
                        v = v * 16 + hv;
                    }
                    *out = v;
                } else *out = (e == 'n') ? '\n' : (e == 't') ? '\t' : (e == 'r') ? '\r' : (e == '0') ? 0 : (unsigned char)e;
            } else *out = (unsigned char)t[1];
            return 1;
        }
        case MCN_BOOL_LIT: *out = strcmp(((struct mc_ident *)n)->name, "true") == 0; return 1;
        case MCN_NULL_LIT: *out = 0; return 1;
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            long long v = 0;
            if (!const_global_eval(s, u->operand, &v, depth + 1)) return 0;
            switch (u->op) {
                case OP_PLUS: *out = v; return 1;
                case OP_MINUS: *out = (long long)(0ULL - (unsigned long long)v); return 1;
                case OP_TILDE: *out = (long long)(~(unsigned long long)v); return 1;
                case OP_NOT: *out = !v; return 1;
                default: return 0;
            }
        }
        case MCN_BINARY: {
            struct mc_binary *b = (struct mc_binary *)n;
            long long x = 0, y = 0;
            if (b->op == OP_AND) {
                if (!const_global_eval(s, b->l, &x, depth + 1)) return 0;
                if (!x) { *out = 0; return 1; }
                if (!const_global_eval(s, b->r, &y, depth + 1)) return 0;
                *out = y != 0; return 1;
            }
            if (b->op == OP_OR) {
                if (!const_global_eval(s, b->l, &x, depth + 1)) return 0;
                if (x) { *out = 1; return 1; }
                if (!const_global_eval(s, b->r, &y, depth + 1)) return 0;
                *out = y != 0; return 1;
            }
            if (!const_global_eval(s, b->l, &x, depth + 1) ||
                !const_global_eval(s, b->r, &y, depth + 1)) return 0;
            unsigned long long ux = (unsigned long long)x, uy = (unsigned long long)y;
            switch (b->op) {
                case OP_PLUS: *out = (long long)(ux + uy); return 1;
                case OP_MINUS: *out = (long long)(ux - uy); return 1;
                case OP_STAR: *out = (long long)(ux * uy); return 1;
                case OP_SLASH: if (!y || (x == LLONG_MIN && y == -1)) return 0; *out = x / y; return 1;
                case OP_PERCENT: if (!y || (x == LLONG_MIN && y == -1)) return 0; *out = x % y; return 1;
                case OP_AMP: *out = (long long)(ux & uy); return 1;
                case OP_PIPE: *out = (long long)(ux | uy); return 1;
                case OP_CARET: *out = (long long)(ux ^ uy); return 1;
                case OP_SHL: if (y < 0 || y >= 64) return 0; *out = (long long)(ux << (unsigned)y); return 1;
                case OP_SHR:
                    if (y < 0 || y >= 64) return 0;
                    *out = x < 0 ? (x >> y) : (long long)(ux >> (unsigned)y); return 1;
                case OP_EQ: *out = x == y; return 1;
                case OP_NEQ: *out = x != y; return 1;
                case OP_LT: *out = x < y; return 1;
                case OP_LE: *out = x <= y; return 1;
                case OP_GT: *out = x > y; return 1;
                case OP_GE: *out = x >= y; return 1;
                default: return 0;
            }
        }
        case MCN_CAST: {
            struct mc_cast *c = (struct mc_cast *)n;
            if (!const_global_eval_cast_ok(c->type)) return 0;
            return const_global_eval(s, c->operand, out, depth + 1);
        }
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            long long cv = 0;
            if (!const_global_eval(s, t->cond, &cv, depth + 1)) return 0;
            return const_global_eval(s, cv ? t->a : t->b, out, depth + 1);
        }
        case MCN_IDENT: {
            struct mc_ident *id = (struct mc_ident *)n;
            if (id->ns_qual) return 0;
            s->ambiguous = 0;
            struct mc_sym *sym = find_sym(s->global, id->name);
            if (!sym || sym->kind != SYM_VAR || !sym->node || sym->node->kind != MCN_GLOBAL) return 0;
            struct mc_global *g = (struct mc_global *)sym->node;
            if (!g->is_final || g->is_extern) return 0;
            if (g->const_state == 1) return 0;
            if (g->const_state == 2) {
                if (g->const_kind != 1) return 0;
                *out = g->const_int; return 1;
            }
            if (!g->init) { g->const_kind = 0; g->const_state = 2; *out = 0; return 1; }
            if (!g->type || !(g->type->tkind == MT_PTR ||
                (g->type->tkind == MT_PRIMARY && g->type->name &&
                 (is_integer_name(g->type->name) || strcmp(g->type->name, "bool") == 0)))) return 0;
            g->const_state = 1;
            long long v = 0;
            int ok = const_global_eval(s, g->init, &v, depth + 1);
            g->const_state = 0;
            if (!ok) return 0;
            g->const_int = v; g->const_kind = 1; g->const_state = 2;
            *out = v; return 1;
        }
        default: return 0;
    }
}

/* 全局数据类型限定：标量 / 裸指针 / 数组（元素同限）/ copy class；带析构拥有类型拒绝 */
static int global_type_allowed(struct mc_sema *s, const struct mc_type *t, int is_elem)
{
    if (!t) return 0;
    if (t->tkind == MT_PTR) return 1;
    if (t->tkind == MT_REF) {
        sema_err(s, t->base.loc, "global data cannot have a reference type '%s' (use a pointer 'T*')", type_str(t));
        return 0;
    }
    if (t->tkind == MT_ARRAY) {
        if (is_elem) {
            sema_err(s, t->base.loc, "multidimensional global arrays are not supported yet");
            return 0;
        }
        if (!t->elem) return 0;
        return global_type_allowed(s, t->elem, 1);
    }
    if (t->tkind == MT_PRIMARY && t->name) {
        if (strcmp(t->name, "void") == 0) {
            sema_err(s, t->base.loc, "global data cannot have type 'void'");
            return 0;
        }
        if (is_basic_name(t->name)) return 1;
        struct mc_sym *cs = class_sym_of_type(s, t);
        if (cs && cs->kind == SYM_CLASS) {
            const struct mc_class *c = (const struct mc_class *)cs->node;
            if (c->ckind == MCK_ENUM || c->is_copy) return 1;
            sema_err(s, t->base.loc,
                     "global data of owning class type '%s' is not allowed "
                     "(use 'copy class', a pointer, or omit a destructor; no startup destruction exists)",
                     t->name);
            return 0;
        }
        return 1;   /* 未解析类型：resolve_type 已报错 */
    }
    return 1;
}

static void resolve_global_declarations(struct mc_sema *s, const struct mc_node *root)
{
    for (const struct mc_node *it = root; it; it = it->next) {
        if (it->kind != MCN_GLOBAL) continue;
        struct mc_global *g = (struct mc_global *)it;
        s->uctx = unit_get(s, it, 0);
        int before = s->errors;
        resolve_type(s, g->type);
        if (!g->type) continue;
        if (!global_type_allowed(s, g->type, 0)) { g->is_readonly = type_any_readonly(g->type); continue; }
        g->is_readonly = type_any_readonly(g->type);
        struct mc_type *t = g->type;
        if (t->tkind == MT_ARRAY) {
            long long explicit_len = -1;
            if (t->size) {
                struct mc_type *st = check_expr(s, t->size);
                if (st && !is_integer_name(st->name)) {
                    sema_err(s, t->size->loc, "global array size must be an integer, got '%s'", type_str(st));
                }
                long long n = 0;
                if (!const_global_eval(s, t->size, &n, 0) || n < 0) {
                    sema_err(s, t->size->loc, "global array size must be a non-negative constant integer");
                } else if (n > (1LL << 24)) {
                    sema_err(s, t->size->loc, "global array is too large (%lld elements)", n);
                } else {
                    explicit_len = n;
                }
            }
            int char_elem = t->elem && t->elem->tkind == MT_PRIMARY && t->elem->name &&
                            strcmp(t->elem->name, "char") == 0;
            if (g->init && g->init->kind == MCN_STRING_LIT && char_elem) {
                int slen = 0;
                char *str = sema_decode_string(((struct mc_str_lit *)g->init)->text, &slen);
                if (explicit_len >= 0 && slen > explicit_len) {
                    sema_err(s, g->init->loc,
                             "string initializer (%d characters) does not fit in global array of length %lld",
                             slen, explicit_len);
                }
                if (explicit_len >= 0 && explicit_len > (1LL << 24)) explicit_len = -1;
                g->const_kind = 2;
                g->const_str = str;
                g->const_len = slen;
                g->array_len = explicit_len >= 0 ? (int)explicit_len : slen;
                if (!t->size) {
                    struct mc_int_lit *lit = (struct mc_int_lit *)calloc(1, sizeof *lit);
                    lit->base.kind = MCN_INT_LIT;
                    lit->base.loc = g->base.loc;
                    lit->value = g->array_len;
                    t->size = (struct mc_node *)lit;
                }
            } else if (g->init) {
                sema_err(s, g->init->loc,
                         "global array initializer must be a string literal for a 'char[]' array "
                         "(or omit the initializer for zero-initialization)");
            } else if (explicit_len < 0) {
                if (!g->is_extern)
                    sema_err(s, g->base.loc, "global array declaration requires an explicit size or a string initializer");
            } else {
                g->array_len = (int)explicit_len;
                if (t->size && (t->size->kind != MCN_INT_LIT || ((struct mc_int_lit *)t->size)->value != explicit_len)) {
                    struct mc_int_lit *lit = (struct mc_int_lit *)calloc(1, sizeof *lit);
                    lit->base.kind = MCN_INT_LIT;
                    lit->base.loc = g->base.loc;
                    lit->value = explicit_len;
                    t->size = (struct mc_node *)lit;
                }
            }
            continue;
        }
        /* 标量 / 裸指针 / copy class */
        if (g->init) {
            if (g->is_extern) continue;   /* parser 已报 */
            if (t->tkind == MT_PRIMARY && !is_basic_name(t->name)) {
                struct mc_sym *cs = class_sym_of_type(s, t);
                if (cs && cs->kind == SYM_CLASS && ((const struct mc_class *)cs->node)->is_copy) {
                    sema_err(s, g->init->loc,
                             "global 'copy class' initializer is not supported yet (omit the initializer for zero-initialization)");
                    continue;
                }
            }
            struct mc_type *vt = check_expr(s, g->init);
            if (vt && !type_compatible(s, t, vt)) {
                sema_err(s, g->init->loc, "global initializer type mismatch: cannot initialize '%s' with '%s'",
                         type_str(t), type_str(vt));
            }
            if (vt && is_float_type(vt)) {
                sema_err(s, g->init->loc,
                         "floating-point global initializers are not supported yet (use zero-initialization)");
                continue;
            }
            if (vt) check_const_fits(s, t, g->init, "initializer");
            if (g->const_state == 2) {
                if (g->const_kind != 1)
                    sema_err(s, g->init->loc, "global initializer is not a constant expression");
            } else {
                g->const_state = 1;
                long long v = 0;
                int ok = const_global_eval(s, g->init, &v, 0);
                g->const_state = 0;
                if (!ok) {
                    sema_err(s, g->init->loc, "global initializer is not a constant expression");
                } else {
                    g->const_int = v;
                    g->const_kind = 1;
                    g->const_state = 2;
                }
            }
        } else {
            g->const_kind = 0;
            g->const_state = 2;
        }
        (void)before;
    }
    /* 导出 / extern 数据符号与同单元函数/数据简单名冲突（跨 namespace / 文件同样） */
    for (struct mc_sym *a = s->global->syms; a; a = a->next) {
        if (a->kind != SYM_VAR || !a->node || a->node->kind != MCN_GLOBAL) continue;
        const struct mc_global *ga = (const struct mc_global *)a->node;
        if (!ga->is_export && !ga->is_extern) continue;
        if (!a->symname) continue;
        for (struct mc_sym *b = s->global->syms; b; b = b->next) {
            if (b == a) continue;
            if (!b->symname || strcmp(a->symname, b->symname) != 0) continue;
            if (b->kind == SYM_FUNC && b->node && b->node->kind == MCN_METHOD) {
                const struct mc_member *fm = (const struct mc_member *)b->node;
                if (!fm->is_export && !fm->is_extern) continue;
                if (func_same_scope(a, b)) continue;
                sema_err(s, ga->base.loc,
                         "duplicate external symbol '%s' (export/extern uses the simple name; "
                         "a function in this unit already uses it)", a->symname);
                break;
            }
            if (b->kind == SYM_VAR && b->node && b->node->kind == MCN_GLOBAL) {
                const struct mc_global *gb = (const struct mc_global *)b->node;
                if (!gb->is_export && !gb->is_extern) continue;
                if (func_same_scope(a, b)) continue;
                if (ga->base.loc.line > gb->base.loc.line) continue;
                sema_err(s, ga->base.loc,
                         "duplicate external symbol '%s' (export/extern uses the simple name; "
                         "declare unique names in this unit)", a->symname);
                break;
            }
        }
    }
    s->uctx = NULL;
}

static void check_top(struct mc_sema *s, const struct mc_node *root)
{
    for (const struct mc_node *it = root; it; it = it->next) {
        s->uctx = unit_get(s, it, 0);   /* 按文件切换解析上下文（规范 4/5） */
        switch (it->kind) {
            case MCN_CLASS: check_class(s, (struct mc_class *)it); break;
            case MCN_METHOD: {
                struct mc_member *tm = (struct mc_member *)it;
                if (tm->is_generic_inst) break;   /* 实例已在生成时检查过 */
                if (tm->is_extern && is_generic_fn(tm)) break;   /* 已在声明检查报错 */
                if (is_generic_fn(tm)) check_generic_decl(s, tm);
                else check_func(s, tm);
                break;
            }
            /* `instance Holder<u64>;`（规范 9.3）：只在库单元合法，类型校验复用 resolve_type */
            case MCN_INSTANCE_DECL: {
                struct mc_instance *ins = (struct mc_instance *)it;
                if (!s->uctx || !s->uctx->is_library) {
                    sema_err(s, it->loc,
                             "'instance' declarations are only valid in library units ('library namespace')");
                    break;
                }
                int before = s->errors;
                resolve_type(s, ins->type);
                if (s->errors != before) break;   /* 未知类型 / 缺实参 / 实参过多 / 上界不满足：已报 */
                struct mc_type *t = ins->type;
                /* 判据是「类型**实参**存在且已解析到类」：外部模板 + 依赖库已预编译的实例时
                 * resolve_type 会把 resolved 指向实例类（无 generics 表），不因此判非泛型 */
                if (!t || t->tkind != MT_PRIMARY || !t->generics || !t->resolved)
                    sema_err(s, it->loc, "'%s' is not a generic class", type_str(t));
                break;
            }
            /* library namespace <名>; / namespace <名>;：强制同名 namespace 统一为 library */
            case MCN_LIBRARY: {
                struct mc_lexpath *lp = (struct mc_lexpath *)it;
                /* 同一个 namespace 的所有文件**统一**为 library（或统一为普通声明）——见下方 MCN_NAMESPACE 分支 */
                if (lp->nsegs >= 1 && lp->segs && lp->segs[0]) {
                    const char *nm = lp->segs[0];
                    struct nsrec *r = find_nsrec(s, nm);
                    if (r && !r->is_library) {
                        sema_err(s, it->loc, "namespace '%s' 声明冲突：既作普通 namespace 又作 library", nm);
                        break;
                    }
                    if (!r) add_nsrec(s, nm, 1); else r->is_library = 1;
                }
                break;
            }
            case MCN_NAMESPACE: {
                struct mc_ident *id = (struct mc_ident *)it;
                struct nsrec *r = find_nsrec(s, id->name);
                if (r && r->is_library)
                    sema_err(s, it->loc, "namespace '%s' 声明冲突：library namespace 不能再作普通 namespace 声明", id->name);
                else if (!r)
                    add_nsrec(s, id->name, 0);
                break;
            }
            default: break;
        }
    }
    s->uctx = NULL;
}

/* 注解预扫描：在任何函数体被检查之前统一展开
 * 就地展开时先检查的文件看不到后检查的类里由注解生成的方法（顺序敏感）
 * 可见性按各文件自己的 import 判定（规范 4.2/15.1），逐节点设置单元上下文 */
static void expand_annotations_all(struct mc_sema *s, const struct mc_node *root)
{
    for (const struct mc_node *it = root; it; it = it->next) {
        s->uctx = unit_get(s, it, 0);
        if (it->kind == MCN_CLASS) {
            struct mc_class *c = (struct mc_class *)it;
            check_annot_uses(s, c->annot_uses);
            expand_annotations(s, c);
        } else if (it->kind == MCN_METHOD) {
            check_annot_uses(s, ((struct mc_member *)it)->annot_uses);
        } else if (it->kind == MCN_ANNOT_DECL) {
            /* 父注解存在且确实是注解（规范 15.1.1）——放在 import 解析之后检查 */
            struct mc_annot_decl *ad = (struct mc_annot_decl *)it;
            for (int i = 0; i < ad->nextends; i++) {
                struct mc_sym *y = find_annotation_any(s, ad->extends[i]);
                if (!y || y->kind != SYM_ANNOT)
                    sema_err(s, ad->base.loc, "annotation '%s' extends unknown annotation '%s'%s",
                             ad->name ? ad->name : "?", ad->extends[i],
                             (y && y->kind != SYM_ANNOT) ? " (that name is not an annotation)" : "");
            }
            /* 规范 15.1.1：注解参数是**编译期常量类型**（`char[]` 字符串或标量）
             * 完全不校验时 `annotation A { SomeClass o; }` 能通过（这种参数在
             * 使用点无法给出常量实参，声明了一个永远填不上的参数） */
            for (const struct mc_node *p = ad->params; p; p = p->next) {
                const struct mc_param *pf = (const struct mc_param *)p;
                if (!pf->type || !pf->name) continue;
                int ok = 0;
                if (pf->type->tkind == MT_PRIMARY && pf->type->name) {
                    ok = is_integer_name(pf->type->name) || is_float_name(pf->type->name) ||
                         strcmp(pf->type->name, "bool") == 0 || strcmp(pf->type->name, "char") == 0;
                } else if (pf->type->tkind == MT_ARRAY && pf->type->elem &&
                           pf->type->elem->tkind == MT_PRIMARY && pf->type->elem->name &&
                           strcmp(pf->type->elem->name, "char") == 0) {
                    ok = 1;                    /* `char[]`：字符串常量 */
                }
                if (!ok)
                    sema_err(s, p->loc,
                             "annotation parameter '%s' must have a compile-time constant type "
                             "(char[] string or scalar), got '%s'",
                             pf->name, type_str(pf->type));
                /* 默认值**完全不校验**时：`annotation A { s32 x = "str"; }` 能通过 ——
                 * 省略实参时会用这个错误类型的默认值；这里按使用点同样的规则
                 * （type_compatible）校验一次 */
                if (pf->default_value && ok) {
                    struct mc_type *vt = check_expr(s, pf->default_value);
                    if (vt && !type_compatible(s, pf->type, vt))
                        sema_err(s, pf->default_value->loc,
                                 "annotation parameter '%s' default value type mismatch: expected '%s', got '%s'",
                                 pf->name, type_str(pf->type), type_str(vt));
                }
            }
        }
    }
    s->uctx = NULL;
}

/* --warnings：未使用的枚举常量（仅 private/self 枚举：公开枚举可能被外部单元使用） */
static void warn_unused_enum_consts(struct mc_sema *s, const struct mc_node *root)
{
    if (!g_warnings) return;
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind != MCN_CLASS) continue;
        const struct mc_class *cl = (const struct mc_class *)n;
        if (cl->ckind != MCK_ENUM) continue;
        if (cl->decl_ns && cl->access != MA_PRIVATE && cl->access != MA_SELF) continue;
        for (const struct mc_node *m = cl->members; m; m = m->next) {
            if (m->kind != MCN_ENUM_CONST) continue;
            const struct mc_enum_const *ec = (const struct mc_enum_const *)m;
            if (ec->used) continue;
            if (ec->name && ec->name[0] == '_') continue;   /* 下划线前缀 = 有意忽略 */
            sema_warn(s, m->loc, "enum constant '%s.%s' is never used",
                      cl->name ? cl->name : "?", ec->name ? ec->name : "?");
        }
    }
}

/* --warnings：未使用的泛型类型参数（类级；仅当类有泛型参数） */
static void warn_unused_type_params(struct mc_sema *s, const struct mc_node *root)
{
    if (!g_warnings) return;
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind != MCN_CLASS) continue;
        const struct mc_class *cl = (const struct mc_class *)n;
        if (!cl->generics) continue;
        for (const struct mc_node *p = cl->generics->params; p; p = p->next) {
            const struct mc_param *pa = (const struct mc_param *)p;
            if (pa->used) continue;
            if (pa->name && pa->name[0] == '_') continue;   /* 下划线前缀 = 有意忽略 */
            sema_warn(s, p->loc, "type parameter '%s' of class '%s' is never used",
                      pa->name ? pa->name : "?", cl->name ? cl->name : "?");
        }
    }
}

/* 父类检查视图里被用到的成员回标到声明成员：--gc 的私有成员裁剪与 --warnings
 * 读的是**声明类**的 used 标记，视图成员是新克隆，不回标会把仍被使用的父私有成员裁掉 */
static int view_member_matches(const struct mc_node *a, const struct mc_node *b)
{
    if (!a || !b || a->kind != b->kind) return 0;
    const char *an = cls_member_name(a), *bn = cls_member_name(b);
    if ((an && bn) ? strcmp(an, bn) != 0 : (an != bn)) return 0;
    const char *as = member_sig_text(a), *bs = member_sig_text(b);
    if ((as && bs) ? strcmp(as, bs) != 0 : (as != bs)) return 0;
    return 1;
}

static void propagate_view_used(void)
{
    for (struct class_view_ent *e = g_class_views; e; e = e->next) {
        struct mc_class *v = e->view;
        const struct mc_class *decl = v ? v->inst_of : NULL;
        if (!decl) continue;
        for (const struct mc_node *vm = v->members; vm; vm = vm->next) {
            const struct mc_member *vmm = (const struct mc_member *)vm;
            if (!vmm->used) continue;
            for (const struct mc_node *dm = decl->members; dm; dm = dm->next) {
                struct mc_member *dmm = (struct mc_member *)dm;
                if (dmm->used) continue;
                if (!view_member_matches(vm, dm)) continue;
                dmm->used = 1;
                break;
            }
        }
    }
}

/* ---------- 入口 ---------- */
int mc_sema_check(const struct mc_node *root)
{
    if (g_collect_refs) mc_sema_free_refs();
    if (g_collect_refs || g_collect_calls) mc_sema_free_calls();
    g_warn_count = 0;
    struct mc_sema s = {0};
    s.root = root;
    struct mc_scope global = {0};
    global.owner = &s;          /* 全局作用域的顶层查找走命名空间感知路径 */
    s.global = &global;
    s.cur = &global;
    collect_units(&s, root);
    register_builtin_annotations(&s);   /* 内置注解：可被 import（规范 4.2/15.1） */
    collect_external(&s);       /* `--lib` 的外部声明（在 collect_top 之前：import 解析要用） */
    collect_top(&s, root);
    check_ns_pkg(&s);
    resolve_imports(&s, root);
    resolve_function_declarations(&s, root);   /* 函数签名 / 重载符号 / 重复与入口检查 */
    check_library_units(&s, root);
    stamp_super_refs(&s, root);   /* 先盖章 extends/implements，供后续类型判定使用 */
    expand_annotations_all(&s, root);   /* 注解在检查函数体之前全部展开（含生成的方法） */
    prescan_signatures(&s, root);       /* 设计 §10.1：跨类签名判定前把所有本地类的 sig_text 算好 */
    resolve_global_declarations(&s, root);   /* 全局数据：类型 / 常量初值 / 段信息前置 */
    check_top(&s, root);
    propagate_view_used();
    warn_unused_members(&s, root);
    warn_unused_enum_consts(&s, root);
    warn_unused_type_params(&s, root);
    warn_unused_imports(&s);
    return s.errors;
}
