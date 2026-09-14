/* sema.c — Mortise 语义 / 类型检查器实现 */
#include "sema.h"

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

/* ---------- 符号表 ---------- */
enum mc_sym_kind { SYM_VAR, SYM_FUNC, SYM_CLASS, SYM_NS };

/* 变量状态（所有权/借用） */
enum mc_var_state { VS_ALIVE, VS_MOVED, VS_BORROWED_MUT, VS_BORROWED_IMMUT, VS_UNINIT };

struct mc_sym {
    enum mc_sym_kind kind;
    const char *name;
    struct mc_type *type;      /* 变量类型 / 函数返回类型 */
    struct mc_node *params;    /* 函数参数（mc_param 链） */
    struct mc_node *node;      /* 对应 AST 节点（mc_class / mc_member） */
    enum mc_var_state state;   /* SYM_VAR 的所有权/借用状态 */
    int owns;                  /* SYM_VAR：是否拥有其对象（拥有类变量由所有权来源初始化时为 1；
                                * 形参按值接收所有权 → 1；foreach/catch/引用变量等借用内容 → 0，不可按值移出）；
                                * 数组变量：是否拥有其**元素**（元素为拥有类且来自 new/拥有数组 move） */
    int arr_own;               /* SYM_VAR（数组）：是否拥有数组**块**（来自 new / 返回堆数组的调用 / 拥有数组 move） */
    int is_final;              /* SYM_VAR：`final` 只读（规范 3.7：一旦赋值不可再修改） */
    struct mc_sym *next;
};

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
};

/* 命名空间"是否库"记录：用于强制"所有同名 namespace 必须统一为 library"的检查 */
struct nsrec { char *name; int is_library; struct nsrec *next; };

struct mc_sema {
    int errors;
    struct mc_scope *global;
    struct mc_scope *cur;
    struct mc_class *cur_class;   /* 当前类（this / 成员解析） */
    struct mc_type *cur_ret;      /* 当前函数返回类型 */
    struct mc_node *type_params;  /* 当前类的泛型类型参数（mc_param 链） */
    struct nsrec *namespaces;     /* 已见命名空间及其库属性 */
    struct mc_moved *moved;       /* 本函数内已 move 出的 place 路径（见 mc_moved） */
    const struct mc_node *root;   /* 翻译单元 AST 根（数组所有权分析用） */
    const struct mc_node *cur_body; /* 当前函数体（数组所有权分析用） */
};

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
static void sema_err(struct mc_sema *s, mc_src_loc loc, const char *fmt, ...)
{
    s->errors++;
    fprintf(stderr, "sema error: line %u col %u: ", loc.line, loc.col);
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fprintf(stderr, "\n");
}

/* ---------- 类型工具 ---------- */
static struct mc_node *mk_node(enum mc_node_kind k)
{
    size_t sz = sizeof(struct mc_node);
    switch (k) {
        case MCN_METHOD: case MCN_FIELD: case MCN_CONSTRUCTOR:
        case MCN_DESTRUCTOR: case MCN_TRANSFORM: case MCN_FROM:
            sz = sizeof(struct mc_member); break;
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
    return t && t->tkind == MT_PRIMARY && strcmp(t->name, "void") == 0;
}

static int is_integer_name(const char *n)
{
    static const char *ints[] = {"u8","u16","u32","u64","s8","s16","s32","s64",
                                 "usize","ssize","char", NULL};
    for (int i = 0; ints[i]; i++) if (strcmp(n, ints[i]) == 0) return 1;
    return 0;
}
static int is_float_name(const char *n)
{ return strcmp(n, "f32") == 0 || strcmp(n, "f64") == 0; }
static int is_basic_name(const char *n)
{ return strcmp(n, "void") == 0 || strcmp(n, "bool") == 0 || is_integer_name(n) || is_float_name(n); }

static int is_numeric_type(const struct mc_type *t)
{ return t && t->tkind == MT_PRIMARY && (is_integer_name(t->name) || is_float_name(t->name)); }
static int is_float_type(const struct mc_type *t)
{ return t && t->tkind == MT_PRIMARY && is_float_name(t->name); }
static int is_bool_type(const struct mc_type *t)
{ return t && t->tkind == MT_PRIMARY && strcmp(t->name, "bool") == 0; }

static void type_str_into(const struct mc_type *t, char *buf, size_t n)
{
    if (!t) { snprintf(buf, n, "<none>"); return; }
    if (t->tkind == MT_PRIMARY) { snprintf(buf, n, "%s", t->name); return; }
    char inner[64];
    type_str_into(t->elem, inner, sizeof inner);
    if (t->tkind == MT_PTR) snprintf(buf, n, "%s*", inner);
    else if (t->tkind == MT_REF) snprintf(buf, n, "%s&", inner);
    else snprintf(buf, n, "%s[]", inner);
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

/* 结构相等 */
static int type_eq(const struct mc_type *a, const struct mc_type *b)
{
    if (!a || !b) return 0;
    if (a->tkind != b->tkind) return 0;
    if (a->tkind == MT_PRIMARY)
        return a->name && b->name && strcmp(a->name, b->name) == 0;
    return type_eq(a->elem, b->elem);
}

/* 赋值兼容：dst = src 是否合法 */
static struct mc_class *find_class_by_name(struct mc_sema *s, const char *name);

/* 具体（非 abstract / 非 interface / 非 enum）类必须实现祖先链上的所有抽象方法（规范 7.3）
 * 虚表槽位为 0，运行期调用即跳到地址 0 —— 这里在编译期拦住 */
static void check_abstract_impls(struct mc_sema *s, struct mc_class *c)
{
    if (!c->parent) return;
    if (c->ckind != MCK_CLASS) return;              /* abstract / interface 允许留空 */
    /* 收集祖先链上的抽象方法名 */
    struct { const char *name; int line, col; int seen; } abs[64];
    int n = 0;
    for (struct mc_class *k = find_class_by_name(s, c->parent); k && n < 64; k = k->parent ? find_class_by_name(s, k->parent) : NULL) {
        for (const struct mc_node *m = k->members; m; m = m->next) {
            if (m->kind != MCN_METHOD) continue;
            struct mc_member *mm = (struct mc_member *)m;
            if (!mm->is_abstract || !mm->name) continue;
            int dup = 0;
            for (int i = 0; i < n; i++) if (strcmp(abs[i].name, mm->name) == 0) { dup = 1; break; }
            if (dup) continue;
            abs[n].name = mm->name; abs[n].line = k->base.loc.line; abs[n].col = k->base.loc.col;
            abs[n].seen = 0; n++;
        }
    }
    for (int i = 0; i < n; i++) {
        /* 从本类向上找**最近**的同名方法声明：具体实现才算实现 */
        for (struct mc_class *k = c; k; k = k->parent ? find_class_by_name(s, k->parent) : NULL) {
            for (const struct mc_node *m = k->members; m; m = m->next) {
                if (m->kind == MCN_METHOD) {
                    struct mc_member *mm = (struct mc_member *)m;
                    if (mm->name && strcmp(mm->name, abs[i].name) == 0) {
                        if (!mm->is_abstract) abs[i].seen = 1;
                        goto next_abs;
                    }
                } else if (m->kind == MCN_OVERRIDE) {
                    const char *on = ((struct mc_override *)m)->name;
                    if (on && strcmp(on, abs[i].name) == 0) { abs[i].seen = 1; goto next_abs; }
                }
            }
        }
    next_abs:
        if (!abs[i].seen)
            sema_err(s, c->base.loc,
                     "class '%s' must implement inherited abstract method '%s' (or be declared 'abstract')",
                     c->name, abs[i].name);
    }
}

/* 规范 6.3：`final` 方法不允许被子类重写（覆写会静默改变经基类的分派结果） */
static void check_final_override(struct mc_sema *s, struct mc_class *c)
{
    if (!c->parent) return;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_METHOD) continue;
        struct mc_member *mm = (struct mc_member *)m;
        if (!mm->name) continue;
        for (const struct mc_class *k = find_class_by_name(s, c->parent); k;
             k = k->parent ? find_class_by_name(s, k->parent) : NULL) {
            for (const struct mc_node *q = k->members; q; q = q->next) {
                if (q->kind != MCN_METHOD) continue;
                struct mc_member *om = (struct mc_member *)q;
                if (om->name && om->is_final && strcmp(om->name, mm->name) == 0)
                    sema_err(s, mm->base.loc, "cannot override 'final' method '%s' of class '%s'",
                             mm->name, k->name);
            }
        }
    }
}

/* 覆写（同名方法）必须签名一致（规范 7.5/7.10 的 Java 式覆写）
 * 虚表槽是**按方法名**分配的：同名不同签名会让子类方法静默劫持槽位 ——
 * `A a = new B(); a.f(5)` 会分派到 `B.f(s32,s32)`（第二个实参是垃圾值），结果静默错误 */
static void check_override_signatures(struct mc_sema *s, struct mc_class *c)
{
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind != MCN_METHOD) continue;
        struct mc_member *mm = (struct mc_member *)m;
        if (!mm->name || mm->is_abstract) continue;
        /* 收集祖先（类链 + implements 接口链，含接口 extends）里的同名方法 */
        for (const struct mc_class *k = c; k; k = k->parent ? find_class_by_name(s, k->parent) : NULL) {
            for (const struct mc_node *q = k->members; q; q = q->next) {
                if (q->kind != MCN_METHOD || q == m) continue;
                struct mc_member *om = (struct mc_member *)q;
                if (!om->name || strcmp(om->name, mm->name) != 0) continue;
                int n1 = 0, n2 = 0;
                for (const struct mc_node *p = mm->params; p; p = p->next) n1++;
                for (const struct mc_node *p = om->params; p; p = p->next) n2++;
                if (n1 != n2) {
                    sema_err(s, mm->base.loc,
                             "method '%s' overrides an inherited method with a different parameter count "
                             "(%d vs %d) — overriding must keep the signature", mm->name, n1, n2);
                    break;
                }
                const struct mc_node *p1 = mm->params, *p2 = om->params;
                for (; p1 && p2; p1 = p1->next, p2 = p2->next) {
                    struct mc_type *t1 = ((struct mc_param *)p1)->type;
                    struct mc_type *t2 = ((struct mc_param *)p2)->type;
                    if (!type_eq(t1, t2)) {
                        sema_err(s, mm->base.loc,
                                 "method '%s' overrides an inherited method with different parameter types", mm->name);
                        break;
                    }
                }
            }
        }
        /* 接口方法（含接口 extends 链） */
        for (const struct mc_class *k = c; k; k = k->parent ? find_class_by_name(s, k->parent) : NULL) {
            for (const struct mc_node *im = k->implements; im; im = im->next) {
                const char *inm = ((const struct mc_ident *)im)->name;
                for (struct mc_class *ic = find_class_by_name(s, inm); ic;
                     ic = ic->parent ? find_class_by_name(s, ic->parent) : NULL) {
                    for (const struct mc_node *q = ic->members; q; q = q->next) {
                        if (q->kind != MCN_METHOD) continue;
                        struct mc_member *om = (struct mc_member *)q;
                        if (!om->name || strcmp(om->name, mm->name) != 0) continue;
                        int n1 = 0, n2 = 0;
                        for (const struct mc_node *p = mm->params; p; p = p->next) n1++;
                        for (const struct mc_node *p = om->params; p; p = p->next) n2++;
                        if (n1 != n2)
                            sema_err(s, mm->base.loc,
                                     "method '%s' does not match interface method '%s::%s' (parameter count %d vs %d)",
                                     mm->name, inm, om->name, n1, n2);
                    }
                }
            }
        }
    }
}

/* 类（或祖先）是否提供了名为 mname 的方法实现（普通方法名，或 override 的实现名/接口方法名） */
static int class_has_method_impl(struct mc_sema *s, const struct mc_class *c, const char *mname)
{
    for (const struct mc_class *k = c; k; k = k->parent ? find_class_by_name(s, k->parent) : NULL)
        for (const struct mc_node *m = k->members; m; m = m->next) {
            if (m->kind == MCN_METHOD) {
                struct mc_member *mm = (struct mc_member *)m;
                if (mm->is_abstract) continue;
                if (mm->name && strcmp(mm->name, mname) == 0) return 1;
            } else if (m->kind == MCN_OVERRIDE) {
                struct mc_override *ov = (struct mc_override *)m;
                if (ov->iface_method && strcmp(ov->iface_method, mname) == 0) return 1;
                if (ov->name && strcmp(ov->name, mname) == 0) return 1;
            }
        }
    return 0;
}

/* 具体类必须实现它（及其祖先）声明的**所有接口方法**（规范 7.5）
 * 未实现的接口方法在虚表里是 0 槽 —— 经接口调用即 `call 0` 崩溃 */
static void check_interface_impls(struct mc_sema *s, struct mc_class *c)
{
    if (c->ckind != MCK_CLASS) return;              /* abstract/interface/enum 允许留空 */
    for (const struct mc_class *k = c; k; k = k->parent ? find_class_by_name(s, k->parent) : NULL) {
        for (const struct mc_node *im = k->implements; im; im = im->next) {
            const char *inm = ((const struct mc_ident *)im)->name;
            struct mc_class *ic = find_class_by_name(s, inm);
            for (struct mc_class *q = ic; q; q = q->parent ? find_class_by_name(s, q->parent) : NULL) {
                for (const struct mc_node *mm = q->members; mm; mm = mm->next) {
                    if (mm->kind != MCN_METHOD) continue;
                    struct mc_member *meth = (struct mc_member *)mm;
                    if (!meth->name) continue;   /* 接口里每个方法都是必须实现的契约（不看 is_abstract） */
                    if (!class_has_method_impl(s, c, meth->name))
                        sema_err(s, c->base.loc,
                                 "class '%s' does not implement interface method '%s::%s' "
                                 "(add 'override %s::%s ...' or a same-named method, or declare the class 'abstract')",
                                 c->name, inm, meth->name, inm, meth->name);
                }
            }
        }
    }
}

/* 该类型是否为「参与自动内存管理的普通类型」（普通 class 实例）
 * 规范第 3.3 节：`&`/`*` 对普通类型是 Rust 借用语义，对基础类型（裸数据）是 C 裸指针语义 */
static int is_managed_class_name(struct mc_sema *s, const char *name)
{
    if (!name || is_basic_name(name)) return 0;
    struct mc_class *c = find_class_by_name(s, name);
    return c && !c->is_copy;
}
/* 判断 sub 是否为 base 的子类（沿继承链） */
static int is_subclass(struct mc_sema *s, const char *sub, const char *base)
{
    struct mc_class *c = find_class_by_name(s, sub);
    while (c) {
        if (c->parent && strcmp(c->parent, base) == 0) return 1;
        c = c->parent ? find_class_by_name(s, c->parent) : NULL;
    }
    return 0;
}

/* 判断 cls 是否实现接口 iface（含继承） */
static int implements_interface(struct mc_sema *s, const char *cls, const char *iface)
{
    struct mc_class *c = find_class_by_name(s, cls);
    while (c) {
        for (const struct mc_node *im = c->implements; im; im = im->next)
            if (strcmp(((struct mc_ident *)im)->name, iface) == 0) return 1;
        c = c->parent ? find_class_by_name(s, c->parent) : NULL;
    }
    return 0;
}

/* 是否存在**用户定义转换**（规范第 7.11 节）：
 *  - src 是类且声明了 `transform <dst>`  → src → dst
 *  - dst 是类且声明了 `from <src>`       → src → dst */
static int user_conv_exists(struct mc_sema *s, const struct mc_type *dst, const struct mc_type *src)
{
    if (!dst || !src) return 0;
    if (src->tkind == MT_PRIMARY && src->name) {
        struct mc_class *sc = find_class_by_name(s, src->name);
        for (struct mc_class *c = sc; c; c = c->parent ? find_class_by_name(s, c->parent) : NULL)
            for (const struct mc_node *m = c->members; m; m = m->next)
                if (m->kind == MCN_TRANSFORM && type_eq(((struct mc_member *)m)->type, dst)) return 1;
    }
    if (dst->tkind == MT_PRIMARY && dst->name) {
        struct mc_class *dc = find_class_by_name(s, dst->name);
        for (struct mc_class *c = dc; c; c = c->parent ? find_class_by_name(s, c->parent) : NULL)
            for (const struct mc_node *m = c->members; m; m = m->next)
                if (m->kind == MCN_FROM && type_eq(((struct mc_member *)m)->type, src)) return 1;
    }
    return 0;
}

static int type_compatible(struct mc_sema *s, const struct mc_type *dst, const struct mc_type *src)
{
    if (!dst || !src) return 0;
    /* null 可赋给类 / 指针 / 引用 / 数组 */
    if (src->tkind == MT_PRIMARY && strcmp(src->name, "null") == 0)
        return dst->tkind == MT_PTR || dst->tkind == MT_REF ||
               dst->tkind == MT_ARRAY || dst->tkind == MT_PRIMARY;
    /* 隐式用户定义转换（transform / from）：适用于任意形状（含 char[] ↔ String） */
    if (user_conv_exists(s, dst, src)) return 1;
    if (dst->tkind == MT_PRIMARY && src->tkind == MT_PRIMARY) {
        const char *dn = dst->name, *sn = src->name;
        if (strcmp(dn, sn) == 0) return 1;
        if (is_integer_name(dn) && is_integer_name(sn)) return 1;
        if (is_float_name(dn) && is_float_name(sn)) return 1;
        if (is_float_name(dn) && is_integer_name(sn)) return 1;
        /* 子类可赋给基类；实现类可赋给接口 */
        if (is_subclass(s, sn, dn)) return 1;
        if (implements_interface(s, sn, dn)) return 1;
        return 0;
    }
    /* 指针与引用在 ABI 上同为 8 字节地址：允许 T* 与 T& 互相赋值
     * `&x` 的静态形态取决于操作数是否为类实例（类 → T& 借用，基础类型 → T* 取地址），
     * 但二者语义一致（都是指向 x 的非拥有别名），故这里放行 */
    if ((dst->tkind == MT_PTR && src->tkind == MT_REF) ||
        (dst->tkind == MT_REF && src->tkind == MT_PTR))
        return type_eq(dst->elem, src->elem);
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
        return (struct mc_type *)t;
    }
    struct mc_type *ne = subst_type(t->elem, params, args);
    struct mc_type *r = (struct mc_type *)calloc(1, sizeof *r);
    r->base.kind = MCN_TYPE;
    r->tkind = t->tkind;
    r->elem = ne;
    return r;
}

/* ---------- 符号表操作 ---------- */
static struct mc_sym *find_sym(struct mc_scope *s, const char *name)
{
    for (; s; s = s->parent)
        for (struct mc_sym *sym = s->syms; sym; sym = sym->next)
            if (strcmp(sym->name, name) == 0) return sym;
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

/* 在类中查找字段/方法 */
/* 按类名查找类声明（全局作用域） */
static struct mc_class *find_class_by_name(struct mc_sema *s, const char *name)
{
    struct mc_sym *cs = find_sym(s->global, name);
    if (cs && cs->kind == SYM_CLASS) return (struct mc_class *)cs->node;
    return NULL;
}

/* 类成员访问器：MCN_OVERRIDE 是独立结构体（mc_override），不能按 mc_member 解释 */
static const char *cls_member_name(const struct mc_node *m)
{
    if (!m) return NULL;
    if (m->kind == MCN_OVERRIDE) return ((const struct mc_override *)m)->name;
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
    return m && (m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE);
}

/* 查找类成员（字段/方法/override 实现）
 * `override Iface::m fn() {}` 的成员此前**完全查不到**（只匹配 FIELD/METHOD）→
 * 调用 `obj.fn()` 报 "class has no method 'fn'" */
static struct mc_node *find_class_member(struct mc_sema *s, const struct mc_class *c, const char *name)
{
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind == MCN_FIELD || m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE) {
            const char *mn = cls_member_name(m);
            if (mn && strcmp(mn, name) == 0) return (struct mc_node *)m;
            const char *im = cls_member_iface_method(m);   /* 也允许按接口方法名调用 */
            if (im && strcmp(im, name) == 0) return (struct mc_node *)m;
        }
    }
    if (c->parent) {
        struct mc_class *base = find_class_by_name(s, c->parent);
        if (base) return find_class_member(s, base, name);
    }
    return NULL;
}

/* ---------- 所有权 / 借用 ---------- */

/* 是否为所有权类型（普通 class，非 copy class / 基础类型 / 指针 / 引用 / 数组） */
static int is_owning_type(struct mc_sema *s, const struct mc_type *t)
{
    if (!t || t->tkind != MT_PRIMARY) return 0;
    if (is_basic_name(t->name)) return 0;
    /* 枚举常量是模块级单例（编译期发射的静态对象），枚举值**不拥有**、不析构 */
    {
        struct mc_class *ec = find_class_by_name(s, t->name);
        if (ec && ec->ckind == MCK_ENUM) return 0;
    }
    struct mc_sym *cs = find_sym(s->global, t->name);
    if (cs && cs->kind == SYM_CLASS) {
        struct mc_class *c = (struct mc_class *)cs->node;
        return !c->is_copy;
    }
    return 0;
}

/* ---------- 枚举类（规范 7.4） ---------- */

/* 在枚举类里查找常量；返回常量节点 */
static struct mc_enum_const *find_enum_const(struct mc_class *c, const char *name)
{
    for (const struct mc_node *m = c ? c->members : NULL; m; m = m->next)
        if (m->kind == MCN_ENUM_CONST && strcmp(((struct mc_enum_const *)m)->name, name) == 0)
            return (struct mc_enum_const *)m;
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

/* 关联数据常量 `Name(args)` 的实参必须是**编译期常量字面量**：码生会在程序启动时
 * （`_start` 调 `main` 之前，见 `__enum_init`）用这些实参调用枚举构造器来初始化单例，
 * 因此不能依赖运行期求值 */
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
    /* 合成 __value 字段与 transform（仅当存在纯值常量时；关联数据常量另论） */
    struct mc_member *vf = (struct mc_member *)mk_node(MCN_FIELD);
    vf->name = (char *)"__value";
    vf->access = MA_PRIVATE;
    vf->type = mk_primary("s32");
    vf->base.next = c->members;
    c->members = (struct mc_node *)vf;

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
        if (sym && sym->kind == SYM_VAR) {
            if (sym->state == VS_BORROWED_MUT || sym->state == VS_BORROWED_IMMUT)
                sema_err(s, n->loc, "cannot move '%s' while borrowed", id->name);
            else if (sym->state == VS_ALIVE)
                sym->state = VS_MOVED;
        }
    }
}

/* 检查读取一个变量（rvalue）：已移动 / 未初始化则报错 */
static void check_read(struct mc_sema *s, struct mc_node *n)
{
    if (n && n->kind == MCN_IDENT) {
        struct mc_ident *id = (struct mc_ident *)n;
        struct mc_sym *sym = find_sym(s->cur, id->name);
        if (sym && sym->kind == SYM_VAR) {
            if (sym->state == VS_MOVED) sema_err(s, n->loc, "use of moved value '%s'", id->name);
            else if (sym->state == VS_UNINIT)
                sema_err(s, n->loc, "use of possibly-uninitialized value '%s'", id->name);
        }
    }
}

/* 作用域退出：恢复本作用域创建的借用 */
static void scope_leave(struct mc_sema *s, struct mc_scope *scope)
{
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
 * 设计思想（Rust 式）：按值使用一个 place（变量 / 字段 / 元素）即把所有权**移出**该位置；
 * 想只借用必须显式写 `&`（引用类型 `T&`）。移出后该位置不得再被读取，除非重新赋值 */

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

/* place 的静态路径（"w.inner.f" / "this.value" / "es[0]"）
 * 根必须是标识符或 this，下标必须是整数字面量；返回 0（调用方退化为保守处理） */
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
 *  - 块所有权（`arr_own`）：数组块由本变量释放（`new T[e]` 堆块；定长栈数组不 __free 但其元素随本变量释放）；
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

/* 数组块所有权移交（`s32[] b = a;` / `b = a;`）：只有**拥有块**的变量才移交（源随之失效）；
 * 数组形参 / 字段 / 字面量 / 下标是借用视图，不发生移交（保持「共享数组」模式） */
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
        case MCN_CAST: return expr_yields_ownership(s, ((struct mc_cast *)n)->operand);
        default: return 0;   /* 字面量 / `&expr` / 运算结果 … */
    }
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
            /* 非拥有（foreach / catch 变量、引用变量、非所有权来源初始化）→ 借用内容，不可移出；
             * 未初始化情形已由 check_read 报错，不重复报 */
            if (sym->state != VS_UNINIT && !expr_yields_ownership(s, n)) {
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

/* ---------- 前向声明 ---------- */
static struct mc_type *check_expr(struct mc_sema *s, struct mc_node *n);
static void check_stmt(struct mc_sema *s, struct mc_node *n);
static void check_stmt_list(struct mc_sema *s, struct mc_node *stmts);
static void check_func_body(struct mc_sema *s, struct mc_node *params,
                            struct mc_node *body, struct mc_type *ret);

/* 检查赋值左侧（lvalue）：不检查 moved（允许移动后重新赋值）；重新赋值即重新初始化，取消 move 标记 */
static struct mc_type *check_lvalue(struct mc_sema *s, struct mc_node *n)
{
    if (!n) return NULL;
    switch (n->kind) {
        case MCN_IDENT: {
            struct mc_ident *id = (struct mc_ident *)n;
            struct mc_sym *sym = find_sym(s->cur, id->name);
            if (!sym) { sema_err(s, n->loc, "undefined identifier '%s'", id->name); return NULL; }
            if (sym->kind != SYM_VAR) { sema_err(s, n->loc, "'%s' is not assignable", id->name); return NULL; }
            /* 规范 3.7：`final` 变量一旦赋值不可再修改（含复合赋值与自增自减，它们都走 check_lvalue） */
            if (sym->is_final) { sema_err(s, n->loc, "cannot assign to 'final' variable '%s'", id->name); return NULL; }
            if (sym->state == VS_BORROWED_MUT || sym->state == VS_BORROWED_IMMUT)
                sema_err(s, n->loc, "cannot assign to '%s' while borrowed", id->name);
            if (sym->state == VS_MOVED || sym->state == VS_UNINIT) sym->state = VS_ALIVE;   /* 赋值 = 初始化 */
            clear_moved_subtree(s, id->name);                       /* 该变量之下的 place 全部重新初始化 */
            return sym->type;
        }
        case MCN_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            /* `Color.Red`：成员访问的对象是**枚举类名**而不是值（规范 7.4） */
            if (m->obj && m->obj->kind == MCN_IDENT) {
                const char *tn2 = ((struct mc_ident *)m->obj)->name;
                struct mc_sym *cs2 = find_sym(s->cur, tn2);
                if (cs2 && cs2->kind == SYM_CLASS) {
                    struct mc_class *ec = (struct mc_class *)cs2->node;
                    if (ec && ec->ckind == MCK_ENUM) {
                        struct mc_enum_const *kc = find_enum_const(ec, m->name);
                        if (!kc) {
                            sema_err(s, n->loc, "enum '%s' has no constant '%s'", tn2, m->name);
                            return NULL;
                        }
                        return mk_primary(ec->name);      /* 常量的类型就是该枚举 */
                    }
                }
            }
            struct mc_type *ot = check_expr(s, m->obj);
            if (!ot) return NULL;
            struct mc_type *tt = ref_target(ot);
            if (tt->tkind != MT_PRIMARY) { sema_err(s, n->loc, "member access on non-class"); return NULL; }
            struct mc_sym *cs = find_sym(s->global, tt->name);
            if (!cs || cs->kind != SYM_CLASS) { sema_err(s, n->loc, "'%s' is not a class", ot->name); return NULL; }
            struct mc_class *cls = (struct mc_class *)cs->node;
            struct mc_node *mb = find_class_member(s, cls, m->name);
            if (!mb) { sema_err(s, n->loc, "class '%s' has no member '%s'", ot->name, m->name); return NULL; }
            { char path[256];                                       /* 重新赋值该字段 = 重新初始化 */
              if (place_path(n, path, sizeof path)) clear_moved_subtree(s, path); }
            if (cls_member_is_method(mb))
                sema_err(s, n->loc, "class '%s' has no field '%s'", ot->name, m->name);
            return cls_member_type(mb);
        }
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            struct mc_type *ot = check_expr(s, x->obj);
            check_expr(s, x->idx);
            if (!ot) return NULL;
            if (ot->tkind == MT_PTR) return ot->elem;   /* `p[i] = v`（规范 3.3 C 语义） */
            if (ot->tkind != MT_ARRAY) { sema_err(s, n->loc, "indexing a non-array"); return NULL; }
            { char path[256];                                       /* 重新赋值该元素 = 重新初始化 */
              if (place_path(n, path, sizeof path)) clear_moved_subtree(s, path); }
            return ot->elem;
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            if (u->op == OP_STAR) {          /* `*p = v`：通过裸指针写回 */
                struct mc_type *pt = check_expr(s, u->operand);
                if (pt && pt->tkind == MT_PTR) return pt->elem;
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
        if (pa->name && strcmp(pa->name, name) == 0) return 1;
    }
    return 0;
}

static void resolve_type(struct mc_sema *s, struct mc_type *t)
{
    if (!t) return;
    if (t->tkind == MT_PRIMARY) {
        if (is_type_param(s, t->name)) return;   /* 泛型参数：有效 */
        if (!is_basic_name(t->name)) {
            struct mc_sym *cs = find_sym(s->global, t->name);
            if (!cs || cs->kind != SYM_CLASS)
                sema_err(s, t->base.loc, "unknown type '%s'", t->name);
            else if (t->generics) {
                /* 泛型使用：验证类型参数数量匹配 */
                int want = 0, got = 0;
                struct mc_class *gc = (struct mc_class *)cs->node;
                if (gc->generics) for (struct mc_node *p = gc->generics->params; p; p = p->next) want++;
                for (struct mc_node *a = t->generics->params; a; a = a->next) { got++; resolve_type(s, ((struct mc_param *)a)->type); }
                if (want != got)
                    sema_err(s, t->base.loc, "generic type '%s' expects %d type argument(s), got %d",
                             t->name, want, got);
            }
        }
    } else {
        resolve_type(s, t->elem);
    }
}

/* ---------- 实参检查 ---------- */
static void check_call_args(struct mc_sema *s, struct mc_node *params,
                            struct mc_node *args, mc_src_loc loc,
                            const struct mc_node *gparams, const struct mc_node *gargs)
{
    int np = 0, na = 0;
    for (struct mc_node *p = params; p; p = p->next) np++;
    for (struct mc_node *a = args; a; a = a->next) na++;
    if (np != na) {
        sema_err(s, loc, "function expects %d argument(s), got %d", np, na);
        return;
    }
    struct mc_node *p = params, *a = args;
    struct mc_borrow *temp[16]; int nt = 0;
    for (; p && a; p = p->next, a = a->next) {
        struct mc_param *pa = (struct mc_param *)p;
        struct mc_type *pt = pa->type;
        if (gparams && gargs) pt = subst_type(pt, gparams, gargs);
        struct mc_type *at = check_expr(s, a);
        if (at && !type_compatible(s, pt, at))
            sema_err(s, a->loc, "argument type mismatch: expected '%s', got '%s'",
                     type_str(pt), type_str(at));
        /* 显式 `&var` 实参传给引用形参：临时借用（调用结束恢复） */
        if (a->kind == MCN_UNARY) {
            struct mc_unary *au = (struct mc_unary *)a;
            if (au->op == OP_AMP && au->operand->kind == MCN_IDENT && nt < 16) {
                struct mc_borrow *b = mark_borrow(s, au->operand, 0);
                if (b) temp[nt++] = b;
            }
        }
        /* 数组形参是**借用视图**（规范第 10 章：数组是值、T[]* 才是裸指针）：把 `new T[n]` / 返回堆数组的
         * 调用这类**临时量**按值传进去，临时量无人释放（泄漏），且被调方留存视图即悬空 → 编译期拒绝 */
        if (pt && pt->tkind == MT_ARRAY && mc_expr_is_fresh_heap_array(s->root, s->cur_body, a, 4))
            sema_err(s, a->loc,
                     "temporary array cannot be passed to an array parameter (array parameters are borrowed views); "
                     "bind it to a variable first");
        /* 形参为所有权类型且实参为 place → 所有权移出（变量/成员/下标，见 move_place） */
        if (is_owning_type(s, pt))
            move_place(s, a);
    }
    /* 调用结束：恢复引用实参的临时借用 */
    for (int i = 0; i < nt; i++) unborrow(s, temp[i]);
}

/* 语句链里查找 `super(...)` 调用（skip_first 时跳过第一条语句）
 * 函数/构造器体是 MCN_BLOCK（内含语句链），不是语句链本身 */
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

/* 构造器体**第一条语句**是否为 `super(args);`（规范 7.10 要求它必须是第一条语句）
 * 只看第一条语句本身，不能整链搜索（「后面某条是 super」会被误判为已满足） */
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

/* ---------- 调用 ---------- */
static struct mc_type *check_call(struct mc_sema *s, struct mc_call *c)
{
    struct mc_node *fn = c->fn;
    struct mc_type *ret = NULL;
    struct mc_node *params = NULL;
    const struct mc_node *gparams = NULL, *gargs = NULL;

    if (fn->kind == MCN_IDENT) {
        struct mc_ident *id = (struct mc_ident *)fn;
        struct mc_sym *sym = find_sym(s->cur, id->name);
        if (!sym) { sema_err(s, fn->loc, "undefined function '%s'", id->name); return NULL; }
        if (sym->kind == SYM_CLASS) {
            /* 构造器调用语法 `Type(args)`（规范：`throw <异常类型>(参数)`；与 `construct` 同一语义） */
            struct mc_class *cc = (struct mc_class *)sym->node;
            struct mc_node *cparams = NULL;
            for (struct mc_node *mm = cc->members; mm; mm = mm->next)
                if (mm->kind == MCN_CONSTRUCTOR) { cparams = ((struct mc_member *)mm)->params; break; }
            check_call_args(s, cparams, c->args, c->fn->loc, NULL, NULL);
            return mk_primary(id->name);
        }
        if (sym->kind != SYM_FUNC) { sema_err(s, fn->loc, "'%s' is not a function", id->name); return NULL; }
        ret = sym->type; params = sym->params;
    } else if (fn->kind == MCN_MEMBER) {
        struct mc_memberx *m = (struct mc_memberx *)fn;
        struct mc_type *ot = check_expr(s, m->obj);
        if (!ot) return NULL;
        struct mc_type *ott = ref_target(ot);
        if (ott->tkind != MT_PRIMARY) { sema_err(s, fn->loc, "method call on non-class"); return NULL; }
        struct mc_sym *cs = find_sym(s->global, ott->name);
        if (!cs || cs->kind != SYM_CLASS) { sema_err(s, fn->loc, "'%s' is not a class", ot->name); return NULL; }
        struct mc_class *cls = (struct mc_class *)cs->node;
        struct mc_node *mb = find_class_member(s, cls, m->name);
        if (!cls_member_is_method(mb)) {
            sema_err(s, fn->loc, "class '%s' has no method '%s'", ot->name, m->name);
            return NULL;
        }
        ret = cls_member_type(mb); params = cls_member_params(mb);
        /* 泛型实例的方法调用：替换类型参数 */
        if (ot->generics && cls->generics) {
            gparams = cls->generics->params;
            gargs = ot->generics->params;
            if (ret) ret = subst_type(ret, gparams, gargs);
        }
    } else if (fn->kind == MCN_NS_MEMBER) {
        /* `ns::f(...)`：命名空间限定调用。当前符号表是扁平的（namespace 尚未参与解析），
         * 故按**末段名**在全局作用域查找 —— 于是规范里的 `service::createWindow(...)` /
         * `memory::alloc(n)` 这类写法在合并编译的单元里可以直接工作 */
        struct mc_memberx *nm = (struct mc_memberx *)fn;
        struct mc_sym *sym = find_sym(s->global, nm->name);
        if (!sym) { sema_err(s, fn->loc, "undefined namespace member '%s'", nm->name); return NULL; }
        if (sym->kind == SYM_CLASS) {
            struct mc_class *cc = (struct mc_class *)sym->node;
            struct mc_node *cparams = NULL;
            for (struct mc_node *mm = cc->members; mm; mm = mm->next)
                if (mm->kind == MCN_CONSTRUCTOR) { cparams = ((struct mc_member *)mm)->params; break; }
            check_call_args(s, cparams, c->args, fn->loc, NULL, NULL);
            return mk_primary(nm->name);
        }
        if (sym->kind != SYM_FUNC) { sema_err(s, fn->loc, "'%s' is not a function", nm->name); return NULL; }
        ret = sym->type; params = sym->params;
    } else if (fn->kind == MCN_SUPER) {
        /* `super(args)`：子类构造器调用父类构造器（规范 7.10）。只允许出现在构造器里 */
        if (!s->cur_class) { sema_err(s, fn->loc, "'super(...)' used outside a class"); return NULL; }
        if (!s->cur_class->parent) { sema_err(s, fn->loc, "class '%s' has no base class for 'super(...)'", s->cur_class->name); return NULL; }
        struct mc_class *pc = find_class_by_name(s, s->cur_class->parent);
        if (!pc) { sema_err(s, fn->loc, "unknown base class '%s'", s->cur_class->parent); return NULL; }
        struct mc_node *cparams = NULL;
        for (struct mc_node *mm = pc->members; mm; mm = mm->next)
            if (mm->kind == MCN_CONSTRUCTOR) { cparams = ((struct mc_member *)mm)->params; break; }
        if (!cparams && c->args)
            sema_err(s, fn->loc, "base class '%s' has no constructor accepting arguments", pc->name);
        check_call_args(s, cparams, c->args, fn->loc, NULL, NULL);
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
    switch (n->kind) {
        case MCN_INT_LIT:   return mk_primary("s32");
        case MCN_FLOAT_LIT: return mk_primary("f64");
        case MCN_CHAR_LIT:  return mk_primary("char");
        case MCN_STRING_LIT: return mk_array(mk_primary("char"));
        case MCN_BOOL_LIT:  return mk_primary("bool");
        case MCN_NULL_LIT:  return mk_primary("null");
        case MCN_THIS: {
            if (!s->cur_class) { sema_err(s, n->loc, "'this' used outside a class"); return NULL; }
            return mk_primary(s->cur_class->name);
        }
        case MCN_SUPER: {
            if (!s->cur_class) { sema_err(s, n->loc, "'super' used outside a class"); return NULL; }
            return mk_primary(s->cur_class->parent ? s->cur_class->parent : s->cur_class->name);
        }
        case MCN_IDENT: {
            struct mc_ident *id = (struct mc_ident *)n;
            struct mc_sym *sym = find_sym(s->cur, id->name);
            if (!sym) { sema_err(s, n->loc, "undefined identifier '%s'", id->name); return NULL; }
            if (sym->kind == SYM_VAR || sym->kind == SYM_FUNC) {
                check_read(s, n);
                return sym->type;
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
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
                case OP_AND: case OP_OR:
                    return mk_primary("bool");
                default: break;
            }
            /* 裸指针算术（规范 3.3 C 语义）：`p ± n` / `n + p` → 同型指针（码生按元素宽度缩放）；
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
            if (is_numeric_type(l) && is_numeric_type(r))
                return (is_float_type(l) || is_float_type(r)) ? mk_primary("f64") : mk_primary("s32");
            sema_err(s, n->loc, "binary operator requires numeric operands");
            return NULL;
        }
        case MCN_UNARY: {
            struct mc_unary *u = (struct mc_unary *)n;
            struct mc_type *t = check_expr(s, u->operand);
            if (!t) return NULL;
            if (u->op == OP_NOT) return mk_primary("bool");
            if (u->op == OP_AMP) {
                /* 规范第 3.3 节：`&x` 对**普通类型（类实例）**是 Rust 借用 → `T&`；
                 * 对**基础类型/指针/数组**是 C 取地址 → `T*`（此前一律产生 `T&`，
                 * 于是 `s32* p = &x;` 报类型不匹配，裸指针语法完全不可用） */
                struct mc_type *bt = ref_target(t);
                if (bt && bt->tkind == MT_PRIMARY && is_managed_class_name(s, bt->name)) return mk_ref(bt);
                return mk_ptr(bt);
            }
            if (u->op == OP_STAR) {
                /* 裸指针/引用解引用：`*p` 的类型是被指向类型 */
                struct mc_type *bt = ref_target(t);
                if (bt && (bt->tkind == MT_PTR || bt->tkind == MT_REF)) return bt->elem;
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
            if (u->op == OP_TILDE)
                if (!is_numeric_type(t))
                    sema_err(s, n->loc, "cannot apply '~' to non-numeric type '%s'", type_str(t));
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
            /* 通过引用直接赋值（`T& r; r = v;`）不支持：`T&` 在本实现里是「指向对象/数据」的
             * 非拥有别名，写它会就地覆盖被引用的对象（对类/枚举会破坏单例）
             * 给出针对性提示：普通数据用裸指针 `T*` + `*p = v`；类的成员直接写字段 */
            if (a->l->kind == MCN_IDENT) {
                struct mc_sym *ls0 = find_sym(s->cur, ((struct mc_ident *)a->l)->name);
                /* 把**未初始化**的引用变量首次赋值是「绑定引用」（合法，
                 * 既有回归 own_call_ret_own 就依赖 `Pt& keep; ... keep = &p;`）；
                 * 只有对**已绑定**的引用赋值才是「通过引用赋值」 */
                if (ls0 && ls0->kind == SYM_VAR && ls0->type && ls0->type->tkind == MT_REF &&
                    ls0->state != VS_UNINIT)
                    sema_err(s, a->l->loc,
                             "cannot assign through reference '%s' (%s): use a pointer 'T*' and '*p = v' "
                             "for plain data, or assign a field of the referenced object",
                             ((struct mc_ident *)a->l)->name, type_str(ls0->type));
            }
            struct mc_type *l = check_lvalue(s, a->l);
            struct mc_type *r = check_expr(s, a->r);
            if (!l || !r) return NULL;
            if (!type_compatible(s, l, r))
                sema_err(s, n->loc, "assignment type mismatch: cannot assign '%s' to '%s'",
                         type_str(r), type_str(l));
            /* 右侧为所有权类型的 place → 所有权移出；目标必须由「交出所有权」的来源赋值 */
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
            return l;
        }
        case MCN_CALL: return check_call(s, (struct mc_call *)n);
        case MCN_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            /* `Color.Red`：成员访问的对象是**枚举类名**而不是值（规范 7.4） */
            if (m->obj && m->obj->kind == MCN_IDENT) {
                const char *en2 = ((struct mc_ident *)m->obj)->name;
                struct mc_sym *es2 = find_sym(s->cur, en2);
                if (es2 && es2->kind == SYM_CLASS) {
                    struct mc_class *ec2 = (struct mc_class *)es2->node;
                    if (ec2 && ec2->ckind == MCK_ENUM) {
                        struct mc_enum_const *kc2 = find_enum_const(ec2, m->name);
                        if (!kc2) {
                            sema_err(s, n->loc, "enum '%s' has no constant '%s'", en2, m->name);
                            return NULL;
                        }
                        return mk_primary(ec2->name);
                    }
                }
            }
            struct mc_type *ot = check_expr(s, m->obj);
            if (!ot) return NULL;
            struct mc_type *tt = ref_target(ot);
            if (tt->tkind != MT_PRIMARY) { sema_err(s, n->loc, "member access on non-class"); return NULL; }
            struct mc_sym *cs = find_sym(s->global, tt->name);
            if (!cs || cs->kind != SYM_CLASS) { sema_err(s, n->loc, "'%s' is not a class", ot->name); return NULL; }
            struct mc_class *cls = (struct mc_class *)cs->node;
            struct mc_node *mb = find_class_member(s, cls, m->name);
            if (!mb) { sema_err(s, n->loc, "class '%s' has no member '%s'", ot->name, m->name); return NULL; }
            check_place_read(s, n, n->loc);   /* 该字段已被 move 出 → 报错 */
            if (cls_member_is_method(mb))
                sema_err(s, n->loc, "class '%s' has no field '%s'", ot->name, m->name);
            return cls_member_type(mb);
        }
        case MCN_NS_MEMBER: {
            struct mc_memberx *m = (struct mc_memberx *)n;
            struct mc_sym *sym = find_sym(s->global, m->name);
            if (!sym) { sema_err(s, n->loc, "undefined namespace member '%s'", m->name); return NULL; }
            return sym->type;
        }
        case MCN_INDEX: {
            struct mc_index *x = (struct mc_index *)n;
            struct mc_type *ot = check_expr(s, x->obj);
            check_expr(s, x->idx);
            if (!ot) return NULL;
            if (ot->tkind == MT_PTR) return ot->elem;   /* `p[i]` ≡ `*(p + i)`（规范 3.3 C 语义） */
            if (ot->tkind != MT_ARRAY) { sema_err(s, n->loc, "indexing a non-array"); return NULL; }
            check_place_read(s, n, n->loc);   /* 该元素已被 move 出 → 报错 */
            return ot->elem;
        }
        case MCN_NEW: {
            struct mc_new *x = (struct mc_new *)n;
            struct mc_type *t = (struct mc_type *)x->type;
            resolve_type(s, t);
            /* 构造器形参按值接收所有权 → 实参按 place move 记账（与码生一致） */
            struct mc_node *cparams = NULL;
            const struct mc_node *gparams = NULL, *gargs = NULL;
            if (t && t->tkind == MT_PRIMARY && t->name && !is_basic_name(t->name)) {
                struct mc_sym *cs = find_sym(s->global, t->name);
                if (cs && cs->kind == SYM_CLASS) {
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
                    for (struct mc_node *mm = cc->members; mm; mm = mm->next)
                        if (mm->kind == MCN_CONSTRUCTOR) { cparams = ((struct mc_member *)mm)->params; break; }
                    if (t->generics && cc->generics) { gparams = cc->generics->params; gargs = t->generics->params; }
                }
            }
            /* 构造器实参：数量/类型/借用/所有权移动统一按函数调用检查
             * （零参构造器 `new T()` / `T()` 也在此校验；`new T` 无括号时实参为空） */
            if (t && t->tkind == MT_PRIMARY && !is_basic_name(t->name)) {
                if (cparams || x->args)
                    check_call_args(s, cparams, x->args, x->base.loc, gparams, gargs);
            } else if (x->args) {
                for (struct mc_node *a = x->args; a; a = a->next) check_expr(s, a);
            }
            /* 多维数组（`new T[a][b]`）尚未实现：parser 能解析嵌套的数组类型后缀，
             * 但码生只为最外层分配块、内层指针不会被初始化 → 下标访问读到垃圾并崩溃
             * 与其静默出错，这里明确报错 */
            if (t && t->tkind == MT_ARRAY && t->elem && t->elem->tkind == MT_ARRAY)
                sema_err(s, x->base.loc, "multidimensional arrays are not supported yet");
            /* 定长数组 new Type[size]：size 必须为整数表达式 */
            if (t && t->tkind == MT_ARRAY && t->size) {
                struct mc_type *st = check_expr(s, t->size);
                if (st && !is_integer_name(st->name))
                    sema_err(s, t->size->loc, "array size must be an integer, got '%s'", type_str(st));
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
            check_expr(s, c->operand);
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
    for (struct mc_node *st = stmts; st; st = st->next) check_stmt(s, st);
}

static void check_stmt(struct mc_sema *s, struct mc_node *n)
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
            struct mc_sym *sym = new_sym(SYM_VAR, v->name);
            sym->type = v->type;
            sym->is_final = v->is_final;   /* 规范 3.7：final 变量不可再赋值 */
            add_sym(s->cur, sym);
            int owning_decl = is_owning_type(s, v->type);
            /* 未初始化的变量在读取前必须赋值（此前只对拥有类变量跟踪；标量读到的是栈上垃圾值）
             * 引用类型 `T& r;` 也要求先绑定，故一并跟踪 */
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
                    sema_err(s, v->base.loc, "variable '%s' initializer type mismatch: expected '%s', got '%s'",
                             v->name, type_str(init_target), type_str(it));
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
                /* 数组：块/元素所有权记账 + 源变量移交后失效（必须在初始化表达式检查之后） */
                if (v->type && v->type->tkind == MT_ARRAY)
                    note_array_ownership(s, sym, v->type, v->init);
                /* 初始化右侧为所有权类型的 place → 所有权移出
                 * `from` 转换（如 `Point q = 5;`）的结果是新构造的拥有对象，直接算交出所有权
                 * `null` 表示「没有对象」：允许用它初始化拥有类变量（该变量不拥有任何对象） */
                int null_init = owning_decl && v->init->kind == MCN_NULL_LIT;
                int from_conv = owning_decl && it && user_conv_exists(s, init_target, it) &&
                                !(it->tkind == MT_PRIMARY && it->name &&
                                  is_managed_class_name(s, it->name));
                if (null_init) {
                    sym->state = VS_ALIVE;   /* 已初始化为「空对象」；owns 保持 0 */
                } else if (owning_decl && from_conv) {
                    sym->owns = 1;
                } else if (owning_decl) {
                    int before = s->errors;
                    move_place(s, v->init);
                    if (s->errors == before) {
                        /* 拥有类变量必须由「交出所有权」的来源初始化（变量不拥有其对象：
                         * 既会与真正的拥有者重复析构，也无法再按值移出）。要别名请用引用 `T&` */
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
            struct mc_type *ct = check_expr(s, i->cond);
            if (ct && !is_bool_type(ct)) sema_err(s, i->cond->loc, "if condition must be bool");
            check_stmt(s, i->then_body);
            if (i->else_body) check_stmt(s, i->else_body);
            break;
        }
        case MCN_WHILE: {
            struct mc_while *w = (struct mc_while *)n;
            struct mc_type *ct = check_expr(s, w->cond);
            if (ct && !is_bool_type(ct)) sema_err(s, w->cond->loc, "while condition must be bool");
            check_stmt(s, w->body);
            break;
        }
        case MCN_FOR: {
            struct mc_for *f = (struct mc_for *)n;
            if (f->init) check_stmt(s, f->init);
            if (f->cond) {
                struct mc_type *ct = check_expr(s, f->cond);
                if (ct && !is_bool_type(ct)) sema_err(s, f->cond->loc, "for condition must be bool");
            }
            if (f->step) check_expr(s, f->step);
            check_stmt(s, f->body);
            break;
        }
        case MCN_FOREACH: {
            struct mc_foreach *f = (struct mc_foreach *)n;
            if (f->var && f->var->kind == MCN_VAR_DECL) {
                struct mc_vardecl *v = (struct mc_vardecl *)f->var;
                resolve_type(s, v->type);
                struct mc_sym *sym = new_sym(SYM_VAR, v->name);
                sym->type = v->type;
                add_sym(s->cur, sym);
            }
            struct mc_type *ct = check_expr(s, f->col);
            if (ct && ct->tkind != MT_ARRAY) sema_err(s, f->col->loc, "foreach collection must be an array");
            check_stmt(s, f->body);
            break;
        }
        case MCN_SWITCH: {
            struct mc_switch *sw = (struct mc_switch *)n;
            check_expr(s, sw->expr);
            check_stmt_list(s, sw->cases);
            break;
        }
        case MCN_CASE: {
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
                    struct mc_node *cparams = NULL;
                    for (struct mc_node *mm = cc->members; mm; mm = mm->next)
                        if (mm->kind == MCN_CONSTRUCTOR) { cparams = ((struct mc_member *)mm)->params; break; }
                    check_call_args(s, cparams, NULL, t->value->loc, NULL, NULL);
                    is_ctor = 1;
                }
            }
            struct mc_type *vt = is_ctor ? NULL : check_expr(s, t->value);
            if (is_ctor) vt = mk_primary(((struct mc_ident *)t->value)->name);
            if (vt && is_owning_type(s, vt)) move_place(s, t->value);   /* 所有权移出给异常 */
            break;
        }
        case MCN_TRY: {
            struct mc_try *t = (struct mc_try *)n;
            check_stmt(s, t->body);
            check_stmt_list(s, t->catches);
            if (t->finally_body) check_stmt(s, t->finally_body);
            break;
        }
        case MCN_CATCH: {
            struct mc_catch *c = (struct mc_catch *)n;
            if (c->type) {
                resolve_type(s, c->type);
                if (c->var) {
                    struct mc_sym *sym = new_sym(SYM_VAR, c->var);
                    sym->type = c->type;
                    add_sym(s->cur, sym);
                }
            }
            check_stmt(s, c->body);
            break;
        }
        case MCN_CONSTRUCT: {
            struct mc_construct *c = (struct mc_construct *)n;
            for (struct mc_node *a = c->args; a; a = a->next) {
                if (a->kind == MCN_IDENT) {
                    struct mc_ident *id = (struct mc_ident *)a;
                    struct mc_sym *sym = find_sym(s->cur, id->name);
                    if (!sym && !(s->cur_class && find_class_member(s, s->cur_class, id->name)))
                        sema_err(s, a->loc, "construct arg '%s' is not a field or in scope", id->name);
                } else {
                    check_expr(s, a);
                }
            }
            break;
        }
        case MCN_EXPR_STMT: {
            struct mc_stmtexpr *e = (struct mc_stmtexpr *)n;
            check_expr(s, e->expr);
            break;
        }
        case MCN_BREAK:
        case MCN_CONTINUE:
            break;
        default:
            sema_err(s, n->loc, "unexpected statement node");
            break;
    }
}

/* ---------- 函数体检查 ---------- */
static void check_func_body(struct mc_sema *s, struct mc_node *params,
                            struct mc_node *body, struct mc_type *ret)
{
    struct mc_scope scope = {0};
    scope.parent = s->cur;
    s->cur = &scope;
    s->moved = NULL;   /* move 记账按函数隔离（本函数内已移出的 place 路径） */
    for (const struct mc_node *p = params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        resolve_type(s, pa->type);
        struct mc_sym *sym = new_sym(SYM_VAR, pa->name);
        sym->type = pa->type;
        sym->owns = is_owning_type(s, pa->type);   /* 按值形参接收所有权；引用/标量/数组形参为借用 */
        add_sym(s->cur, sym);
    }
    s->cur_ret = ret;
    {
        const struct mc_node *prev_body = s->cur_body;
        s->cur_body = body;
        check_body(s, body, ret);
        s->cur_body = prev_body;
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
    struct mc_type *ret = m->type ? m->type : mk_primary("void");
    resolve_type(s, ret);
    check_func_body(s, m->params, m->body, ret);
}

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
static void expand_annotations(struct mc_class *c)
{
    int want_getter = 0, want_setter = 0;
    for (const struct mc_node *a = c->annot_uses; a; a = a->next) {
        struct mc_annot_use *au = (struct mc_annot_use *)a;
        if (strcmp(au->name, "Getter") == 0) want_getter = 1;
        else if (strcmp(au->name, "Setter") == 0) want_setter = 1;
        else if (strcmp(au->name, "Data") == 0) { want_getter = 1; want_setter = 1; }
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

/* ---------- 类检查 ---------- */
static void check_class(struct mc_sema *s, struct mc_class *c)
{
    if (c->ckind == MCK_ENUM) prepare_enum(s, c);   /* 常量取值 + 合成 __value 字段与 transform */
    expand_annotations(c);
    /* 泛型参数：设置类型参数作用域，验证约束存在 */
    struct mc_node *saved_tp = s->type_params;
    s->type_params = c->generics ? c->generics->params : NULL;
    for (const struct mc_node *p = s->type_params; p; p = p->next) {
        struct mc_param *pa = (struct mc_param *)p;
        if (pa->type) {
            /* 约束：extends 的类/接口必须存在 */
            if (pa->type->tkind == MT_PRIMARY && !is_basic_name(pa->type->name)) {
                struct mc_sym *cs = find_sym(s->global, pa->type->name);
                if (!cs || cs->kind != SYM_CLASS)
                    sema_err(s, pa->type->base.loc, "unknown bound '%s' for type parameter '%s'",
                             pa->type->name, pa->name);
            }
        }
    }
    if (c->parent && !find_sym(s->global, c->parent))
        sema_err(s, c->base.loc, "unknown base class '%s'", c->parent);
    else if (c->parent) {
        struct mc_class *pc = find_class_by_name(s, c->parent);
        if (pc) {
            /* 规范 7.1：`final` 类不可继承 */
            if (pc->is_final)
                sema_err(s, c->base.loc, "cannot inherit from 'final' class '%s'", pc->name);
            /* 规范 7.4：枚举不可被继承（枚举的 extends 只能指向另一个枚举） */
            if (pc->ckind == MCK_ENUM && c->ckind != MCK_ENUM)
                sema_err(s, c->base.loc, "enum '%s' cannot be extended (only enums may extend an enum)", pc->name);
            /* 规范 7.5：`implements` 不用于接口类，接口之间只用 `extends` —— 反之普通类不能 extends 接口 */
            if (pc->ckind == MCK_INTERFACE && c->ckind != MCK_INTERFACE)
                sema_err(s, c->base.loc,
                         "class '%s' cannot extend interface '%s' (use 'implements' instead)", c->name, pc->name);
        }
    }
    for (const struct mc_node *im = c->implements; im; im = im->next) {
        const char *in = ((struct mc_ident *)im)->name;
        if (!find_sym(s->global, in))
            sema_err(s, im->loc, "unknown interface '%s'", in);
    }
    s->cur_class = c;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        switch (m->kind) {
            case MCN_FIELD: {
                struct mc_member *mb = (struct mc_member *)m;
                resolve_type(s, mb->type);
                /* 规范 10.4：复制类型的字段只能是内建标量 / 其它 copy class / 裸指针
                 * 拥有类字段会让两个副本共享同一对象（改动互相可见且不再释放）；
                 * 数组字段的拷贝语义规范尚未定义。二者都直接报错 */
                if (c->is_copy && mb->type) {
                    if (mb->type->tkind == MT_ARRAY)
                        sema_err(s, mb->base.loc,
                                 "copy class '%s' cannot have array field '%s' (array copy semantics undefined)",
                                 c->name, mb->name);
                    else if (mb->type->tkind == MT_REF)
                        sema_err(s, mb->base.loc,
                                 "copy class '%s' cannot have reference field '%s'", c->name, mb->name);
                    else if (mb->type->tkind == MT_PRIMARY && !is_basic_name(mb->type->name)) {
                        struct mc_class *fc = find_class_by_name(s, mb->type->name);
                        if (fc && !fc->is_copy)
                            sema_err(s, mb->base.loc,
                                     "copy class '%s' cannot have owning class field '%s' of type '%s'",
                                     c->name, mb->name, mb->type->name);
                    }
                }
                if (mb->init) {
                    struct mc_type *it = check_expr(s, mb->init);
                    if (it && !type_compatible(s, mb->type, it))
                        sema_err(s, mb->init->loc, "field '%s' initializer type mismatch", mb->name);
                }
                break;
            }
            case MCN_METHOD:
                check_func(s, (struct mc_member *)m);
                break;
            case MCN_CONSTRUCTOR: {
                /* 规范 7.10：`super(...)` 必须是**构造器**第一条语句（普通方法里 `super.m()` 不受此约束）；
                 * 不写时隐式调用父类无参构造器；父类没有可访问的无参构造器时编译期报错 */
                struct mc_member *ctor = (struct mc_member *)m;
                if (c->parent) {
                    struct mc_class *pc = find_class_by_name(s, c->parent);
                    struct mc_node *cparams = NULL; int phasctor = 0;
                    if (pc) for (const struct mc_node *mm = pc->members; mm; mm = mm->next)
                        if (mm->kind == MCN_CONSTRUCTOR) { phasctor = 1; cparams = ((struct mc_member *)mm)->params; break; }
                    struct mc_call *sc = ctor_first_super(ctor->body);
                    struct mc_call *late = ctor_late_super(ctor->body);
                    if (late && (!sc || (struct mc_node *)late != (struct mc_node *)sc))
                        sema_err(s, late->base.loc, "'super(...)' must be the first statement of the constructor");
                    else if (!sc && phasctor && cparams)
                        sema_err(s, ctor->base.loc,
                                 "base class '%s' has no default (no-argument) constructor; call 'super(...)' explicitly",
                                 pc ? pc->name : c->parent);
                }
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
                add_sym(s->cur, vs);
                check_func(s, (struct mc_member *)m);
                scope_leave(s, &scope);
                break;
            }
            case MCN_FROM: {
                struct mc_member *mb = (struct mc_member *)m;
                struct mc_type *cls_ret = mk_primary(c->name);
                struct mc_scope scope = {0};
                scope.parent = s->cur;
                s->cur = &scope;
                if (mb->from_var) {
                    struct mc_sym *sym = new_sym(SYM_VAR, mb->from_var);
                    sym->type = mb->type;
                    add_sym(s->cur, sym);
                }
                s->cur_ret = cls_ret;
                check_body(s, mb->body, cls_ret);
                scope_leave(s, &scope);
                s->cur_ret = NULL;
                break;
            }
            case MCN_OVERRIDE: {
                struct mc_override *o = (struct mc_override *)m;
                resolve_type(s, o->type);
                check_func_body(s, o->params, o->body, o->type);
                break;
            }
            default:
                break;
        }
    }
    s->cur_class = NULL;
    s->type_params = saved_tp;
    check_abstract_impls(s, c);
    check_interface_impls(s, c);
    check_override_signatures(s, c);
    check_final_override(s, c);
    /* 规范 10.4：复制类型不得拥有资源，因此**不定义析构函数** */
    if (c->is_copy)
        for (const struct mc_node *m = c->members; m; m = m->next)
            if (m->kind == MCN_DESTRUCTOR)
                sema_err(s, m->loc, "copy class '%s' cannot define a destructor "
                                    "(copy types must not own resources)", c->name);
    /* 规范 7.4：枚举的 `extends` 只能是枚举类 */
    if (c->ckind == MCK_ENUM && c->parent) {
        struct mc_class *pc2 = find_class_by_name(s, c->parent);
        if (pc2 && pc2->ckind != MCK_ENUM)
            sema_err(s, c->base.loc, "enum '%s' can only extend another enum (got '%s')", c->name, pc2->name);
    }
}

/* ---------- 收集顶层声明 ---------- */
static void collect_top(struct mc_sema *s, const struct mc_node *root)
{
    for (const struct mc_node *it = root; it; it = it->next) {
        switch (it->kind) {
            case MCN_CLASS: {
                struct mc_class *c = (struct mc_class *)it;
                /* 顶层重名（同一编译单元内，含多文件合并编译）：符号表是扁平的，
                 * 重名会让解析静默指向最后一个定义（内置汇编器）或直接汇编失败（gcc）
                 * 规范里的 namespace 尚未参与解析，故此处直接报错 */
                struct mc_sym *old = find_sym(s->global, c->name);
                if (old && old->kind == SYM_CLASS)
                    sema_err(s, c->base.loc, "duplicate declaration of '%s' (already declared as a %s)",
                             c->name, "class/enum/interface");
                struct mc_sym *sym = new_sym(SYM_CLASS, c->name);
                sym->node = (struct mc_node *)c;
                add_sym(s->global, sym);
                break;
            }
            case MCN_METHOD: {
                struct mc_member *m = (struct mc_member *)it;
                struct mc_sym *old = find_sym(s->global, m->name);
                if (old && old->kind == SYM_FUNC)
                    sema_err(s, m->base.loc, "duplicate declaration of function '%s'", m->name);
                else if (old && old->kind == SYM_CLASS)
                    sema_err(s, m->base.loc,
                             "duplicate declaration of '%s' (already declared as a class/enum/interface)", m->name);
                struct mc_sym *sym = new_sym(SYM_FUNC, m->name);
                sym->type = m->type;
                sym->params = m->params;
                sym->node = (struct mc_node *)m;
                add_sym(s->global, sym);
                break;
            }
            default:
                break;
        }
    }
}

static void check_top(struct mc_sema *s, const struct mc_node *root)
{
    for (const struct mc_node *it = root; it; it = it->next) {
        switch (it->kind) {
            case MCN_CLASS: check_class(s, (struct mc_class *)it); break;
            case MCN_METHOD: check_func(s, (struct mc_member *)it); break;
            /* library namespace <名>; / namespace <名>;：强制同名 namespace 统一为 library */
            case MCN_LIBRARY: {
                struct mc_lexpath *lp = (struct mc_lexpath *)it;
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
}

/* ---------- 入口 ---------- */
int mc_sema_check(const struct mc_node *root)
{
    struct mc_sema s = {0};
    s.root = root;
    struct mc_scope global = {0};
    s.global = &global;
    s.cur = &global;
    collect_top(&s, root);
    check_top(&s, root);
    return s.errors;
}
