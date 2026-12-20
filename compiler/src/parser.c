/* SPDX-License-Identifier: Apache-2.0 */
/* parser.c — Mortise 递归下降语法分析器
 * 依据 mortise-spec.md (v0.2)
 *  - 点分路径（package/import）允许关键字作路径段（已确认的语法），如 mortise.util.annotation
 *  - '**' 通配由 '.' '*','*' 组合识别；'char**' 为指针的指针（'*','*'）
 */
#define _POSIX_C_SOURCE 200809L
#include "parser.h"
#include "edition.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static char g_errbuf[256];
static int  g_err = 0;
static unsigned g_cur_line, g_cur_col;
static void set_err(const char *m) {
    /* **首个错误优先**：`set_err` 是覆盖写，而解析错误会**级联**，
     * 后面的 expected punctuation 常把**根因**盖掉
     * 根因优先，后来的错误不再覆盖；`docs/` 里**逐字引用编译器输出**的引文随之再生 */
    if (g_err) return;
    g_err = 1;
    snprintf(g_errbuf, sizeof g_errbuf, "%s (line %u col %u)", m,
             g_cur_line, g_cur_col);
}
const char *mc_parser_error(void) { return g_errbuf; }
int         mc_parser_has_error(void) { return g_err; }

/* ---------- 分配 ---------- */

static struct mc_node *mk(enum mc_node_kind k, mc_src_loc loc)
{
    size_t sz = 0;
    switch (k) {
        case MCN_INT_LIT: sz = sizeof(struct mc_int_lit); break;
        case MCN_FLOAT_LIT: sz = sizeof(struct mc_float_lit); break;
        case MCN_STRING_LIT: case MCN_CHAR_LIT: sz = sizeof(struct mc_str_lit); break;
        case MCN_BOOL_LIT: case MCN_IDENT: case MCN_NAMESPACE: sz = sizeof(struct mc_ident); break;
        case MCN_PACKAGE: case MCN_LIBRARY: case MCN_IMPORT_SIMPLE: case MCN_IMPORT_NS: case MCN_IMPORT_STAR2:
            sz = sizeof(struct mc_lexpath); break;
        case MCN_ANNOT_DECL: sz = sizeof(struct mc_annot_decl); break;
        case MCN_ANNOT_USE: sz = sizeof(struct mc_annot_use); break;
        case MCN_INSTANCE_DECL: sz = sizeof(struct mc_instance); break;
        case MCN_CLASS: sz = sizeof(struct mc_class); break;
        case MCN_ENUM_CONST: sz = sizeof(struct mc_enum_const); break;
        case MCN_FIELD: case MCN_METHOD: case MCN_CONSTRUCTOR:
        case MCN_DESTRUCTOR: case MCN_TRANSFORM: case MCN_FROM: case MCN_ITERATION:
            sz = sizeof(struct mc_member); break;
        case MCN_OVERRIDE: sz = sizeof(struct mc_override); break;
        case MCN_PARAM: sz = sizeof(struct mc_param); break;
        case MCN_BLOCK: sz = sizeof(struct mc_block); break;
        case MCN_VAR_DECL: sz = sizeof(struct mc_vardecl); break;
        case MCN_INLINE_ASM: sz = sizeof(struct mc_inline_asm); break;
        case MCN_IF: sz = sizeof(struct mc_if); break;
        case MCN_FOR: sz = sizeof(struct mc_for); break;
        case MCN_WHILE: sz = sizeof(struct mc_while); break;
        case MCN_FOREACH: sz = sizeof(struct mc_foreach); break;
        case MCN_SWITCH: sz = sizeof(struct mc_switch); break;
        case MCN_CASE: sz = sizeof(struct mc_case); break;
        case MCN_RETURN: sz = sizeof(struct mc_return); break;
        case MCN_THROW: sz = sizeof(struct mc_throw); break;
        case MCN_CONSTRUCT: sz = sizeof(struct mc_construct); break;
        case MCN_TRY: sz = sizeof(struct mc_try); break;
        case MCN_CATCH: sz = sizeof(struct mc_catch); break;
        case MCN_EXPR_STMT: sz = sizeof(struct mc_stmtexpr); break;
        case MCN_ASSIGN: sz = sizeof(struct mc_assign); break;
        case MCN_BINARY: sz = sizeof(struct mc_binary); break;
        case MCN_UNARY: case MCN_POSTFIX: sz = sizeof(struct mc_unary); break;
        case MCN_CALL: sz = sizeof(struct mc_call); break;
        case MCN_MEMBER: case MCN_NS_MEMBER: sz = sizeof(struct mc_memberx); break;
        case MCN_INDEX: sz = sizeof(struct mc_index); break;
        case MCN_NEW: sz = sizeof(struct mc_new); break;
        case MCN_FILL: sz = sizeof(struct mc_node); break;
        case MCN_TERNARY: sz = sizeof(struct mc_ternary); break;
        case MCN_CAST: sz = sizeof(struct mc_cast); break;
        case MCN_TYPE: sz = sizeof(struct mc_type); break;
        case MCN_GLOBAL: sz = sizeof(struct mc_global); break;
        default: sz = sizeof(struct mc_node); break;
    }
    struct mc_node *n = (struct mc_node *)calloc(1, sz);
    if (n) { n->kind = k; n->loc = loc; }
    return n;
}

static struct mc_type *new_type(enum mc_type_kind tk, mc_src_loc loc)
{
    struct mc_type *t = (struct mc_type *)mk(MCN_TYPE, loc);
    if (t) t->tkind = tk;
    return t;
}

/* 多段限定前缀：定义在 parse_class_ref 处，parse_type 先用 */
static char *extend_qual(struct mc_parser *p, const char *first);

static void append(struct mc_node **head, struct mc_node **tail, struct mc_node *n)
{
    if (!n) return;
    if (*head) (*tail)->next = n; else *head = n;
    *tail = n;
}
static char *dups(const char *s, size_t n) { char *d = (char *)malloc(n+1); if(d){memcpy(d,s,n);d[n]=0;} return d; }
static char *strdupz(const mc_token *t) { return t->text ? dups(t->text, strlen(t->text)) : strdup(""); }
static char **append_str(char **arr, int *n, const char *s)
{
    char **na = (char **)realloc(arr, sizeof(char *) * (*n + 1));
    na[*n] = strdup(s); (*n)++;
    return na;
}

/* ---------- token 访问 ---------- */
struct mc_parser { const mc_token *toks; int ntok, idx; int pending_gt;
                    int depth;      /* 递归深度（表达式/语句/类型）：超限报错而非爆栈 */
                    int in_iteration; };  /* 正在解析 `iteration` 体：
                                           * 只有这里允许 `return <数组>, <长度>;` 双返回值 */

static const mc_token *ptok(const struct mc_parser *p, int off)
{ int i = p->idx + off; return (i >= 0 && i < p->ntok) ? &p->toks[i] : NULL; }
static const mc_token *cur(const struct mc_parser *p) {
    const mc_token *t = ptok(p, 0);
    if (t) { g_cur_line = t->loc.line; g_cur_col = t->loc.col; }
    return t;
}
static int kcur(const struct mc_parser *p, int off, enum mc_token_kind k)
{ const mc_token *t = ptok(p, off); return t && t->kind == k; }
static int pcur(const struct mc_parser *p, int off, enum mc_punct_op op)
{ const mc_token *t = ptok(p, off); return t && t->kind == MTC_PUNCT && t->op == op; }
/* 按文本匹配标识符或关键字（处理未列入关键字表的词，如 in/finally） */
static int tok_is(const struct mc_parser *p, int off, const char *name)
{ const mc_token *t = ptok(p, off); return t && t->text && strcmp(t->text, name) == 0; }
static void adv(struct mc_parser *p) { if (p->idx < p->ntok) p->idx++; }

/* ---------- 上下文关键字试探 ----------
 * transform / from / move / iteration 不进保留字表：解析器在**语法形态明确的位置**按文本识别，
 * 其余位置当普通标识符；试探失败要完整回滚（token 位置 + 首个错误状态）：
 * 不回滚时「方法返回类型恰好叫 transform」这类合法代码被误报解析错误 */
struct parse_ckpt { int idx; int err; char msg[256]; };
static void ckpt_save(struct mc_parser *p, struct parse_ckpt *c)
{
    c->idx = p->idx;
    c->err = g_err;
    snprintf(c->msg, sizeof c->msg, "%s", g_errbuf);
}
static void ckpt_restore(struct mc_parser *p, const struct parse_ckpt *c)
{
    p->idx = c->idx;
    g_err = c->err;
    snprintf(g_errbuf, sizeof g_errbuf, "%s", c->msg);
}
static const mc_token *expect_ident(struct mc_parser *p)
{
    const mc_token *t = cur(p);
    if (!t || t->kind != MTC_IDENT) { set_err("expected identifier"); return NULL; }
    adv(p); return t;
}
static int expect_punct(struct mc_parser *p, enum mc_punct_op op)
{
    const mc_token *t = cur(p);
    if (!t || t->kind != MTC_PUNCT || t->op != op) { set_err("expected punctuation"); return 0; }
    adv(p); return 1;
}

/* ---------- 前向声明 ---------- */
static struct mc_type *parse_type(struct mc_parser *p);
static struct mc_type *parse_type_inner(struct mc_parser *p);
static struct mc_node *parse_stmt_inner(struct mc_parser *p);

/* 递归深度上限：3~4 万层嵌套会爆栈（实测 4 万层括号 ⇒ SIGSEGV），上限取 4096 层 */
#define MC_PARSE_MAX_DEPTH 4096
static struct mc_node *parse_stmt(struct mc_parser *p);
static struct mc_node *parse_expr(struct mc_parser *p);

/* ---------- 点分路径（允许关键字作段） ---------- */
static int path_seg_ok(const mc_token *t)
{
    if (!t) return 0;
    if (t->kind == MTC_IDENT) return 1;
    /* 允许关键字作包/namespace 段，不含 '@' 等 */
    return t->kind > MTC_KW_PACKAGE && t->kind <= MTC_KW_THIS;
}
static struct mc_lexpath *parse_path_segs(struct mc_parser *p)
{
    mc_src_loc loc = cur(p)->loc;
    struct mc_lexpath *lp = (struct mc_lexpath *)mk(MCN_PACKAGE, loc);
    char **segs = NULL; int n = 0;
    const mc_token *t = cur(p);
    if (!path_seg_ok(t)) { set_err("expected path component"); return lp; }
    segs = (char **)realloc(segs, sizeof(char *) * (n + 1));
    segs[n++] = strdupz(t); adv(p);
    while (pcur(p, 0, OP_DOT) && path_seg_ok(ptok(p, 1))) {
        adv(p); /* . */
        const mc_token *s2 = cur(p);
        segs = (char **)realloc(segs, sizeof(char *) * (n + 1));
        segs[n++] = strdupz(s2); adv(p);
    }
    lp->segs = segs; lp->nsegs = n;
    lp->base.kind = MCN_IMPORT_SIMPLE; /* 由调用者改 */
    return lp;
}

/* ---------- 类型 ---------- */
static int type_name_token(const mc_token *t)
{
    if (!t) return 0;
    if (t->kind == MTC_KW_VOID) return 1;
    if (t->kind != MTC_IDENT) return 0;
    static const char *ts[] = {"bool","char","u8","u16","u32","u64",
        "s8","s16","s32","s64","f32","f64","usize","ssize","uptr","sptr",
        "byte","dword","qword", NULL};
    for (int i = 0; ts[i]; i++) if (t->text && strcmp(t->text, ts[i]) == 0) return 1;
    return 0;
}

/* 显式转换 `(类型) 表达式` 的类型模式扫描：parser 没有符号表，
 * 用「token 形状」判断括号内是否一个类型（类/接口/数组/指针/引用/内置标量），
 * 并区分无歧义（后跟标识符/字面量/`new`/`(`）与有歧义（`+ - * & ! ~` 也可能是二元/一元运算符） */
static int cast_type_scan(const struct mc_parser *p, int *end_off, int *strong_out)
{
    int i = 1;   /* 相对 `(` 的下一个 token */
    const mc_token *t = ptok(p, i);
    if (!t) return 0;
    while (t && (t->kind == MTC_KW_READONLY || t->kind == MTC_KW_VOLATILE)) {
        i++;
        t = ptok(p, i);
    }
    if (!t || !(t->kind == MTC_IDENT || t->kind == MTC_KW_VOID)) return 0;
    if (!(t->kind == MTC_IDENT || t->kind == MTC_KW_VOID)) return 0;
    int strong = type_name_token(t);
    int angle = 0, bracket = 0, seen = 0, last_ok = 0;
    for (;;) {
        t = ptok(p, i);
        if (!t) return 0;
        if (t->kind == MTC_PUNCT) {
            if (t->op == OP_RPAREN && angle == 0 && bracket == 0) {
                if (!seen || !last_ok) return 0;
                *end_off = i;
                *strong_out = strong;
                return 1;
            }
            switch (t->op) {
                case OP_DCOLON: case OP_DOT:
                    strong = 1; last_ok = 0; break;
                case OP_LT:
                    angle++; strong = 1; last_ok = 0; break;
                case OP_GT:
                    if (angle <= 0) return 0;
                    angle--; last_ok = 0; break;
                case OP_SHR:
                    if (angle < 2) return 0;
                    angle -= 2; last_ok = 0; break;
                case OP_LBRACK:
                    bracket++; strong = 1; last_ok = 0; break;
                case OP_RBRACK:
                    if (bracket <= 0) return 0;
                    bracket--; last_ok = 1; break;
                case OP_STAR: case OP_AMP:
                    strong = 1; last_ok = 1; break;
                case OP_COMMA:
                    if (angle <= 0) return 0;
                    last_ok = 0; break;
                default: return 0;
            }
            seen++;
        } else if (t->kind == MTC_IDENT || t->kind == MTC_KW_VOID) {
            last_ok = 1; seen++;
        } else {
            return 0;
        }
        i++;
    }
}

static struct mc_generics *parse_generics_if(struct mc_parser *p);

static struct mc_type *parse_type(struct mc_parser *p)
{
    if (p->depth >= MC_PARSE_MAX_DEPTH) { set_err("type nesting too deep"); return NULL; }
    p->depth++;
    struct mc_type *r = parse_type_inner(p);
    p->depth--;
    return r;
}

static struct mc_type *parse_type_inner(struct mc_parser *p)
{
    struct mc_type *ty = NULL;
    int ro = 0, vol = 0;
    const mc_token *t = cur(p);
    if (!t) { set_err("expected type"); return NULL; }
    /* 类型前缀限定：readonly / volatile 可各出现一次、任意顺序 */
    for (;;) {
        if (t->kind == MTC_KW_READONLY) {
            if (ro) { set_err("'readonly' cannot be repeated on a type"); return NULL; }
            ro = 1; adv(p); t = cur(p);
        } else if (t->kind == MTC_KW_VOLATILE) {
            if (vol) { set_err("'volatile' cannot be repeated on a type"); return NULL; }
            vol = 1; adv(p); t = cur(p);
        } else break;
        if (!t) { set_err("expected type"); return NULL; }
    }
    mc_src_loc loc = t->loc;
    if (t->kind == MTC_KW_VOID) { ty = new_type(MT_PRIMARY, loc); ty->name = strdup("void"); adv(p); }
    else if (t->kind == MTC_IDENT) {
        /* 规范 3.1：C 风格 `int`/`short`/`long`/`float`/`double` **不采用**，一律用定宽类型
         * 这些名字出现在**类型位置**时给出规范引文（通用报错是 expected punctuation，
         * 指不到根因；首个错误优先，本条不会被后续级联错误覆盖） */
        if (t->text && (strcmp(t->text, "int") == 0 || strcmp(t->text, "short") == 0 ||
                        strcmp(t->text, "long") == 0 || strcmp(t->text, "float") == 0 ||
                        strcmp(t->text, "double") == 0)) {
            char b[160];
            snprintf(b, sizeof b,
                     "C-style type name '%s' is not used (规范 3.1: use fixed-width types such as s32/u32/f64)",
                     t->text);
            set_err(b);
            return NULL;
        }
        ty = new_type(MT_PRIMARY, loc); ty->name = strdupz(t); adv(p);
    }
    else { set_err("expected type name"); return NULL; }
    /* 命名空间限定的类型名 `ns::Type` / `a.b::Type`（规范 4.2/8）：
     * 限定段存 ns_qual（可点分），类型名仍是末段（符号名由 sema/codegen 按限定名解析） */
    {
        char *deep = ty->name ? extend_qual(p, ty->name) : NULL;
        if (deep) {
            expect_punct(p, OP_DCOLON);
            const mc_token *tn = cur(p);
            ty->ns_qual = deep;
            ty->name = strdupz(tn);
            adv(p);
        } else if (pcur(p, 0, OP_DCOLON) && ptok(p, 1) && path_seg_ok(ptok(p, 1))) {
            adv(p);
            const mc_token *tn = cur(p);
            ty->ns_qual = ty->name;
            ty->name = strdupz(tn);
            adv(p);
        }
    }
    ty->generics = parse_generics_if(p);
    for (;;) {
        if (pcur(p, 0, OP_STAR)) { adv(p); struct mc_type *w = new_type(MT_PTR, loc); w->elem = ty; ty = w; }
        else if (pcur(p, 0, OP_AMP)) { adv(p); struct mc_type *w = new_type(MT_REF, loc); w->elem = ty; ty = w; }
        else if (pcur(p, 0, OP_LBRACK)) {
            adv(p);
            struct mc_type *w = new_type(MT_ARRAY, loc);
            w->elem = ty;
            if (pcur(p, 0, OP_RBRACK)) { adv(p); }   /* 空数组 [] */
            else { w->size = parse_expr(p); expect_punct(p, OP_RBRACK); }  /* 定长 [size] */
            ty = w;
        }
        else break;
    }
    if (ro && ty) ty->is_readonly = 1;
    if (vol && ty) ty->is_volatile = 1;
    return ty;
}
/* 泛型列表的收尾 `>`：嵌套泛型写成 `Box<Box<s32>>` 时词法器给出一个 OP_SHR（`>>`）——
 * 消费一次 `>>` 记一个「欠着的 `>`」，下一次收尾直接抵用，不再前进 */
static int close_generic(struct mc_parser *p)
{
    if (p->pending_gt > 0) { p->pending_gt--; return 1; }
    if (pcur(p, 0, OP_GT)) { adv(p); return 1; }
    if (pcur(p, 0, OP_SHR)) { adv(p); p->pending_gt++; return 1; }
    set_err("expected '>'");
    return 0;
}

static struct mc_generics *parse_generics_if(struct mc_parser *p)
{
    if (!pcur(p, 0, OP_LT)) return NULL;
    const mc_token *tl = cur(p); mc_src_loc loc = tl ? tl->loc : (mc_src_loc){0,0};
    adv(p); /* < */
    struct mc_generics *g = (struct mc_generics *)calloc(1, sizeof *g);
    g->base.kind = MCN_TYPE; g->base.loc = loc;
    struct mc_node *head = NULL, *tail = NULL;
    for (;;) {
        /* 泛型实参按**类型**解析：sema 据此检查未知类型，码生据此按类身份 mangle
         * 名字取自解析结果（声明里的类型参数靠 `name` 做替换匹配）
         * 约束覆盖 `pa->type` */
        struct mc_type *at = parse_type(p);
        if (!at) return g;
        struct mc_param *pa = (struct mc_param *)mk(MCN_PARAM, at->base.loc);
        if (at->name) pa->name = strdup(at->name);
        pa->type = at;
        /* 约束只允许出现在**类声明**的类型参数表里（parse_generics_decl）
         * 使用侧出现 extends/require 按语法错误处理 */
        if (kcur(p, 0, MTC_KW_EXTENDS)) {
            set_err("generic constraints now use 'require': write '<T require X>' instead of '<T extends X>'");
            return g;
        }
        if (tok_is(p, 0, "require")) {
            set_err("generic constraints are only allowed in a declaration's type parameter list "
                    "('class C<T require X>' / 'T f<T require X>(T x)'), not at a use site");
            return g;
        }
        append(&head, &tail, (struct mc_node *)pa);
        if (pcur(p, 0, OP_COMMA)) { adv(p); continue; }
        break;
    }
    close_generic(p);
    g->params = head;
    return g;
}

/* 泛型约束 `require` 要求列表 —— `class C<T require A & B, E require D>`
 * 要求类型只允许**名义**类型：基础类型名，或类/接口名（可 `ns::Type` 限定）
 * `*` / `[]` / 泛型实参后缀都不允许（`&` 是要求分隔符） */
static struct mc_type *parse_bound_type(struct mc_parser *p)
{
    const mc_token *t = cur(p);
    if (!t || t->kind != MTC_IDENT) { set_err("expected requirement type name"); return NULL; }
    mc_src_loc loc = t->loc;
    struct mc_type *ty = new_type(MT_PRIMARY, loc);
    ty->name = strdupz(t);
    adv(p);
    /* 限定名 `ns::Type` / `a.b::Type`（与普通类型同一套规则） */
    {
        char *deep = ty->name ? extend_qual(p, ty->name) : NULL;
        if (deep) {
            expect_punct(p, OP_DCOLON);
            const mc_token *tn = cur(p);
            ty->ns_qual = deep;
            ty->name = strdupz(tn);
            adv(p);
        } else if (pcur(p, 0, OP_DCOLON) && ptok(p, 1) && path_seg_ok(ptok(p, 1))) {
            adv(p);
            const mc_token *tn = cur(p);
            ty->ns_qual = ty->name;
            ty->name = strdupz(tn);
            adv(p);
        }
    }
    /* 后缀照常解析（`A*` / `A&` / `A[]`）——**是否合法由 sema 判**（诊断要落在 require 处）
     * `&` 二义：紧跟类型起始 token 时是要求分隔符（`A & B`）；是引用后缀（`A&`） */
    for (;;) {
        if (pcur(p, 0, OP_STAR)) {
            adv(p);
            struct mc_type *w = new_type(MT_PTR, loc);
            w->elem = ty;
            ty = w;
        } else if (pcur(p, 0, OP_LBRACK)) {
            adv(p);
            struct mc_type *w = new_type(MT_ARRAY, loc);
            w->elem = ty;
            if (pcur(p, 0, OP_RBRACK)) adv(p);
            else { w->size = parse_expr(p); expect_punct(p, OP_RBRACK); }
            ty = w;
        } else if (pcur(p, 0, OP_AMP)) {
            const mc_token *nx = ptok(p, 1);
            if (nx && (nx->kind == MTC_IDENT || nx->kind == MTC_KW_VOID)) break;   /* 分隔符 */
            adv(p);
            struct mc_type *w = new_type(MT_REF, loc);
            w->elem = ty;
            ty = w;
        } else break;
    }
    return ty;
}

/* 类声明的类型参数表：`<T>` / `<T require A & B, E require D>`
 * 旧 `extends` 写法报迁移错误 */
static struct mc_generics *parse_generics_decl(struct mc_parser *p)
{
    if (!pcur(p, 0, OP_LT)) return NULL;
    const mc_token *tl = cur(p);
    mc_src_loc loc = tl ? tl->loc : (mc_src_loc){0, 0};
    adv(p);   /* < */
    struct mc_generics *g = (struct mc_generics *)calloc(1, sizeof *g);
    g->base.kind = MCN_TYPE;
    g->base.loc = loc;
    struct mc_node *head = NULL, *tail = NULL;
    for (;;) {
        const mc_token *nt = cur(p);
        if (!nt || nt->kind != MTC_IDENT) { set_err("expected type parameter name"); return g; }
        struct mc_param *pa = (struct mc_param *)mk(MCN_PARAM, nt->loc);
        pa->name = strdupz(nt);
        adv(p);
        if (kcur(p, 0, MTC_KW_EXTENDS)) {
            /* 一次性迁移错误：诊断落在**类型参数名**上（与 tests 的 golden 一致） */
            unsigned sl = g_cur_line, sc = g_cur_col;
            g_cur_line = nt->loc.line;
            g_cur_col = nt->loc.col;
            set_err("the old generic bound syntax '<T extends X>' is no longer supported; "
                    "use '<T require X>' (multiple constraints: '<T require A & B>')");
            g_cur_line = sl;
            g_cur_col = sc;
            return g;
        }
        if (tok_is(p, 0, "require")) {
            const mc_token *rt = cur(p);
            mc_src_loc rloc = rt ? rt->loc : nt->loc;   /* 要求诊断统一报在 `require` 处 */
            adv(p);
            struct mc_node *bh = NULL, *btail = NULL;
            for (;;) {
                struct mc_type *bt = parse_bound_type(p);
                if (!bt) return g;
                bt->base.loc = rloc;   /* 覆盖整棵要求类型的定位（sema 诊断用） */
                append(&bh, &btail, (struct mc_node *)bt);
                pa->n_bounds++;
                if (pcur(p, 0, OP_AMP)) { adv(p); continue; }
                break;
            }
            pa->bounds = bh;
            pa->type = (struct mc_type *)bh;   /* 兼容：旧代码按第一个上界当 `type` */
            pa->has_bound = pa->n_bounds > 0;
        }
        append(&head, &tail, (struct mc_node *)pa);
        if (pcur(p, 0, OP_COMMA)) { adv(p); continue; }
        break;
    }
    close_generic(p);
    g->params = head;
    return g;
}

/* ---------- 参数 / 实参列表 ---------- */
static struct mc_node *parse_params(struct mc_parser *p)
{
    if (!expect_punct(p, OP_LPAREN)) return NULL;
    struct mc_node *head = NULL, *tail = NULL;
    if (pcur(p, 0, OP_RPAREN)) { adv(p); return head; }
    for (;;) {
        int pfinal = 0;
        if (kcur(p, 0, MTC_KW_FINAL)) { adv(p); pfinal = 1; }   /* 规范 10.2：`final T& p` 不可变借用 */
        struct mc_type *ty = parse_type(p);
        int varargs = 0;
        if (pcur(p, 0, OP_ELLIPSIS)) { adv(p); varargs = 1; }
        const mc_token *tn = expect_ident(p);
        if (!tn) break;
        struct mc_param *pa = (struct mc_param *)mk(MCN_PARAM, tn->loc);
        pa->type = ty; pa->name = strdupz(tn); pa->varargs = varargs; pa->is_final = pfinal;
        append(&head, &tail, (struct mc_node *)pa);
        if (pcur(p, 0, OP_COMMA)) { adv(p); continue; }
        break;
    }
    if (!expect_punct(p, OP_RPAREN)) {}
    return head;
}
static struct mc_node *parse_expr_list(struct mc_parser *p)
{
    struct mc_node *head = NULL, *tail = NULL;
    if (pcur(p, 0, OP_RPAREN)) { adv(p); return head; }
    for (;;) {
        struct mc_node *e = parse_expr(p);
        append(&head, &tail, e);
        if (pcur(p, 0, OP_COMMA)) { adv(p); continue; }
        break;
    }
    expect_punct(p, OP_RPAREN);
    return head;
}

/* `new T[]{...}` 的元素列表；规则：
 *   - 空槽（两个逗号相邻，如 `{1,,9}`）产生一个 MCN_FILL 标记节点，表示升序填充段
 *   - 空字面量 `new T[]{}` 也允许（得到空数组，等价 `new T[0]`）
 *   - 末尾允许一个多余逗号（`{1,2,}`）
 * 元素本身是普通表达式；类型与合法性在 sema 判定（要按元素类型限制填充段） */
static struct mc_node *parse_array_lit_elems(struct mc_parser *p)
{
    struct mc_node *head = NULL, *tail = NULL;
    if (pcur(p, 0, OP_RBRACE)) { adv(p); return head; }
    for (;;) {
        if (pcur(p, 0, OP_COMMA)) {
            /* 空槽 → 填充标记 */
            struct mc_node *f = mk(MCN_FILL, cur(p)->loc);
            append(&head, &tail, f);
            adv(p);
            if (pcur(p, 0, OP_RBRACE)) { adv(p); break; }
            continue;
        }
        struct mc_node *e = parse_expr(p);
        append(&head, &tail, e);
        if (pcur(p, 0, OP_COMMA)) {
            adv(p);
            if (pcur(p, 0, OP_RBRACE)) { adv(p); break; }
            continue;
        }
        if (pcur(p, 0, OP_RBRACE)) { adv(p); break; }
        set_err("expected ',' or '}' in array literal");
        break;
    }
    return head;
}

/* ---------- 编译器属性 (#align / #section) ---------- */
struct mc_attr_set {
    int has_align;
    int align;
    mc_src_loc align_loc;
    int has_section;
    char *section;
    mc_src_loc section_loc;
    int has_asm;
    mc_src_loc asm_loc;
};

static int attr_section_char_ok(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$' || c == '-';
}

static int attr_parse_align_value(const char *text, int *out)
{
    unsigned long long v = 0;
    int base = 10;
    if (!text || !*text) return 0;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) { base = 16; text += 2; }
    else if (text[0] == '0' && (text[1] == 'b' || text[1] == 'B')) { base = 2; text += 2; }
    if (!*text) return 0;
    for (; *text; text++) {
        int d;
        if (*text == '_') continue;
        if (*text >= '0' && *text <= '9') d = *text - '0';
        else if (*text >= 'a' && *text <= 'f') d = *text - 'a' + 10;
        else if (*text >= 'A' && *text <= 'F') d = *text - 'A' + 10;
        else return 0;
        if (d >= base) return 0;
        if (v > 65536) return 0;
        v = v * (unsigned)base + (unsigned)d;
        if (v > 65536) return 0;
    }
    if (v < 1 || (v & (v - 1)) != 0) return 0;
    *out = (int)v;
    return 1;
}

static void parse_compiler_attr(struct mc_parser *p, struct mc_attr_set *a)
{
    const mc_token *hash = cur(p);
    adv(p);   /* # */
    const mc_token *nm = expect_ident(p);
    if (!nm) return;
    if (strcmp(nm->text, "align") == 0) {
        if (a->has_align) { set_err("duplicate '#align' attribute on a declaration"); return; }
        a->has_align = 1;
        a->align_loc = hash ? hash->loc : nm->loc;
        if (!expect_punct(p, OP_LPAREN)) return;
        const mc_token *nt = cur(p);
        if (!nt || nt->kind != MTC_INT || !attr_parse_align_value(nt->text, &a->align)) {
            set_err("compiler attribute '#align' argument must be a power of two between 1 and 65536");
            return;
        }
        adv(p);
        expect_punct(p, OP_RPAREN);
    } else if (strcmp(nm->text, "section") == 0) {
        if (a->has_section) { set_err("duplicate '#section' attribute on a declaration"); return; }
        a->has_section = 1;
        a->section_loc = hash ? hash->loc : nm->loc;
        if (!expect_punct(p, OP_LPAREN)) return;
        const mc_token *st = cur(p);
        size_t L = (st && st->kind == MTC_STRING && st->text) ? strlen(st->text) : 0;
        if (!st || st->kind != MTC_STRING || L < 2 || st->text[0] != '"' || st->text[L - 1] != '"') {
            set_err("compiler attribute '#section' requires a string literal argument");
            return;
        }
        size_t nlen = L - 2;
        if (nlen == 0 || nlen > 127 || st->text[1] != '.') {
            set_err("compiler attribute '#section' argument must be a non-empty section name starting with '.' (max 127 bytes)");
            return;
        }
        for (size_t i = 1; i < nlen + 1; i++) {
            if (!attr_section_char_ok((unsigned char)st->text[i])) {
                set_err("compiler attribute '#section' name allows only letters, digits, '_', '.', '$' and '-'");
                return;
            }
        }
        a->section = dups(st->text + 1, nlen);
        adv(p);
        expect_punct(p, OP_RPAREN);
    } else if (strcmp(nm->text, "asm") == 0) {
        if (a->has_asm) { set_err("duplicate '#asm' attribute on a declaration"); return; }
        a->has_asm = 1;
        a->asm_loc = hash ? hash->loc : nm->loc;
        if (pcur(p, 0, OP_LPAREN)) {
            set_err("compiler attribute '#asm' takes no arguments");
            return;
        }
    } else {
        char msg[160];
        snprintf(msg, sizeof msg, "unknown compiler attribute '#%s'", nm->text ? nm->text : "");
        set_err(msg);
    }
}

static void reject_attrs_ex(struct mc_attr_set *a, const char *what, int allow_asm)
{
    if (!a) return;
    if (a->has_align) {
        char msg[200];
        snprintf(msg, sizeof msg, "compiler attribute '#align' cannot be applied to %s", what);
        set_err(msg);
    } else if (a->has_section) {
        char msg[200];
        snprintf(msg, sizeof msg, "compiler attribute '#section' cannot be applied to %s", what);
        set_err(msg);
    } else if (!allow_asm && a->has_asm) {
        char msg[200];
        snprintf(msg, sizeof msg, "compiler attribute '#asm' cannot be applied to %s", what);
        set_err(msg);
    }
}
static void reject_attrs(struct mc_attr_set *a, const char *what)
{
    reject_attrs_ex(a, what, 0);
}

/* '#asm' 与 '#align' 互斥（函数不得使用 '#align'） */
static int reject_asm_align_combo(struct mc_attr_set *a)
{
    if (a && a->has_asm && a->has_align) {
        set_err("compiler attributes '#asm' and '#align' cannot be combined (functions cannot use '#align')");
        return 1;
    }
    return 0;
}

/* ---------- 注解 ---------- */
static struct mc_node *parse_annot_use(struct mc_parser *p)
{
    const mc_token *at = cur(p); mc_src_loc loc = at ? at->loc : (mc_src_loc){0,0};
    adv(p); /* @ */
    const mc_token *tn = expect_ident(p);
    if (!tn) return NULL;
    struct mc_annot_use *a = (struct mc_annot_use *)mk(MCN_ANNOT_USE, loc);
    a->name = strdupz(tn);
    if (pcur(p, 0, OP_LPAREN)) { adv(p); a->args = parse_expr_list(p); }
    return (struct mc_node *)a;
}

/* ---------- 修饰符 ---------- */
static enum mc_access parse_access(struct mc_parser *p)
{
    enum mc_access a = MA_NONE;
    if (kcur(p, 0, MTC_KW_PUBLIC)) { a = MA_PUBLIC; adv(p); }
    else if (kcur(p, 0, MTC_KW_PRIVATE)) { a = MA_PRIVATE; adv(p); }
    else if (kcur(p, 0, MTC_KW_SELF)) { a = MA_SELF; adv(p); }
    return a;
}

/* 前向 */
static struct mc_node *parse_function(struct mc_parser *p, enum mc_access access,
                                      int is_final, int is_abstract, struct mc_node *annots,
                                      int is_export, int is_extern, struct mc_attr_set *attrs);
static struct mc_node *parse_class(struct mc_parser *p, enum mc_access access,
                                   int is_final, int is_copy, enum mc_class_kind ckind,
                                   struct mc_node *annots, struct mc_attr_set *attrs);

/* ---------- 复合语句（{ ... }） ---------- */
static int is_eof(const mc_token *t) { return !t || t->kind == MTC_EOF; }
static struct mc_node *parse_compound(struct mc_parser *p);
static struct mc_node *parse_body_list(struct mc_parser *p) { return parse_compound(p); }

static struct mc_node *parse_compound(struct mc_parser *p)
{
    const mc_token *t = cur(p); mc_src_loc loc = t ? t->loc : (mc_src_loc){0,0};
    if (!expect_punct(p, OP_LBRACE)) return NULL;
    struct mc_node *head = NULL, *tail = NULL;
    while (!pcur(p, 0, OP_RBRACE) && cur(p) && !is_eof(cur(p)) && !g_err)
        append(&head, &tail, parse_stmt(p));
    if (cur(p)) expect_punct(p, OP_RBRACE);
    struct mc_block *b = (struct mc_block *)mk(MCN_BLOCK, loc);
    b->body = head;
    return (struct mc_node *)b;
}

/* ---------- 类成员 ---------- */
/* 成员前缀：注解 + 修饰符
 * `static` 上下文关键字：只在类成员修饰符位置按声明形态识别，试探失败完整回滚为类型名 / 方法名 / 字段名 */
struct member_prefix {
    struct mc_node *annots, *atail;
    struct mc_attr_set attrs;
    enum mc_access access;
    int had_acc, is_final, is_abstract, saw_member_self, is_static;
    mc_src_loc loc;
};

static struct mc_node *parse_member_decl(struct mc_parser *p, const char *className,
                                         const struct member_prefix *pf)
{
    struct mc_node *annots = pf->annots;
    struct mc_attr_set attrs = pf->attrs;
    enum mc_access access = pf->access;
    int had_acc = pf->had_acc, is_final = pf->is_final, is_abstract = pf->is_abstract;
    int is_static = pf->is_static;
    mc_src_loc loc = pf->loc;
    if (reject_asm_align_combo(&attrs)) return NULL;
    /* export/extern 只用于顶层函数 */
    if (kcur(p, 0, MTC_KW_EXPORT) || kcur(p, 0, MTC_KW_EXTERN)) {
        set_err(kcur(p, 0, MTC_KW_EXPORT)
                ? "'export' is only allowed on top-level functions (declare it at file scope, not on a class member)"
                : "'extern' is only allowed on top-level functions (declare it at file scope, not on a class member)");
        return NULL;
    }

    /* override <iface>::<method> <ret> <name>(params) {} */
    if (kcur(p, 0, MTC_KW_OVERRIDE)) {
        reject_attrs(&attrs, "an 'override' method");
        /* `mc_override` 结构体没有访问/性质字段，这些修饰符只在此处校验
         * 规范 §7.5：override **继承接口方法的 public 权限** ⇒ 显式非 public 是错误
         * `final`/`abstract` 在 override 上无意义（可覆写性由接口声明决定） */
        if (had_acc && access != MA_PUBLIC)
            set_err("override must be 'public' (it inherits the interface method's public access)");
        if (is_final)
            set_err("override cannot be 'final' (whether the method may be overridden is decided by its target declaration)");
        if (is_abstract)
            set_err("override cannot be 'abstract'");
        adv(p);
        /* `override iteration T { ... }`：实现接口声明的迭代协议
         * 没有「接口::方法名」——协议名固定 `__iteration`
         * iteration 是上下文关键字：`override iteration::m ...`（接口名叫 iteration）走普通 override 路径 */
        if (tok_is(p, 0, "iteration") && !pcur(p, 1, OP_DCOLON)) {
            adv(p);
            struct mc_member *m = (struct mc_member *)mk(MCN_ITERATION, loc);
            m->access = MA_PUBLIC;
            m->is_static = is_static;
            m->iter_override = 1;
            m->type = parse_type(p);
            /* 体里允许双返回值 `return arr, len;` */
            {
                int saved = p->in_iteration;
                p->in_iteration = 1;
                m->body = parse_body_list(p);
                p->in_iteration = saved;
            }
            return (struct mc_node *)m;
        }
        struct mc_override *o = (struct mc_override *)mk(MCN_OVERRIDE, loc);
        o->is_static = is_static;
        /* `override Iface::m` 或 `override ns::Iface::m`（规范 4.2 限定名）
         * 类身份仍是源码名，故多出的一段只是限定段（记下用于诊断） */
        const mc_token *a = expect_ident(p);
        char *deep = a ? extend_qual(p, a->text) : NULL;
        if (pcur(p, 0, OP_LT)) o->iface_generics = parse_generics_if(p);   /* `override I<s32>::m` */
        expect_punct(p, OP_DCOLON);
        const mc_token *b = expect_ident(p);
        if (pcur(p, 0, OP_DCOLON)) {
            adv(p);
            const mc_token *m = expect_ident(p);
            if (deep) o->iface_ns = deep;
            else if (a) o->iface_ns = strdupz(a);
            if (b) o->iface = strdupz(b);
            if (m) o->iface_method = strdupz(m);
        } else {
            if (a) o->iface = strdupz(a);
            if (b) o->iface_method = strdupz(b);
        }
        o->type = parse_type(p);
        const mc_token *nm = expect_ident(p);
        if (nm) o->name = strdupz(nm);
        o->params = parse_params(p);
        o->body = parse_body_list(p);
        return (struct mc_node *)o;
    }

    /* 析构 ~Name() */
    if (pcur(p, 0, OP_TILDE)) {
        reject_attrs(&attrs, "a destructor");
        adv(p);
        const mc_token *dn = expect_ident(p);
        struct mc_member *m = (struct mc_member *)mk(MCN_DESTRUCTOR, loc);
        if (dn) m->name = strdupz(dn);
        m->access = access;              /* 修饰符落到成员上：成员级可见性判定读这里 */
        m->is_static = is_static;
        m->annot_uses = annots;
        m->params = parse_params(p);
        m->body = parse_body_list(p);
        return (struct mc_node *)m;
    }
    /* transform / from（上下文关键字）：
     * 只在**类成员起始位置**按声明形态识别：`transform <类型> {` / `from <类型> <变量> {`
     * 形态不符则完整回滚，继续走下面的通用路径 —— 可作返回类型、字段/变量名、方法名、类名 */
    if (tok_is(p, 0, "transform")) {
        struct parse_ckpt ck;
        ckpt_save(p, &ck);
        adv(p);
        struct mc_type *ty = parse_type(p);
        if (!g_err && ty && (pcur(p, 0, OP_LBRACE) || kcur(p, 0, MTC_ASM_BODY))) {
            reject_attrs(&attrs, "a 'transform' method");
            struct mc_member *m = (struct mc_member *)mk(MCN_TRANSFORM, loc);
            m->access = access;
            m->is_static = is_static;
            m->type = ty;
            m->body = parse_body_list(p);
            return (struct mc_node *)m;
        }
        ckpt_restore(p, &ck);
    }
    if (tok_is(p, 0, "from")) {
        struct parse_ckpt ck;
        ckpt_save(p, &ck);
        adv(p);
        struct mc_type *ty = parse_type(p);
        const mc_token *vn = (!g_err && ty) ? expect_ident(p) : NULL;
        if (!g_err && ty && vn && (pcur(p, 0, OP_LBRACE) || kcur(p, 0, MTC_ASM_BODY))) {
            reject_attrs(&attrs, "a 'from' method");
            struct mc_member *m = (struct mc_member *)mk(MCN_FROM, loc);
            m->access = access;
            m->is_static = is_static;
            m->type = ty;
            m->from_var = strdupz(vn);
            m->body = parse_body_list(p);
            return (struct mc_node *)m;
        }
        ckpt_restore(p, &ck);
    }
    /* iteration（上下文关键字）：`iteration T { ... }` 实现体；`iteration T;` 纯声明
     * `type` 是**元素类型** T，实现体必须 return T[]；一个类最多一个（均由 sema 校验）
     * 形态不符则回滚 —— iteration 可作返回类型/字段名/方法名/类名
     * 无体声明只在**没有访问修饰符前缀**时识别：`self iteration f;`（类型名为 iteration 的字段）非声明
     * 只有 iteration 允许在接口里无体声明（transform/from 仍要求方法体） */
    if (tok_is(p, 0, "iteration")) {
        struct parse_ckpt ck;
        ckpt_save(p, &ck);
        adv(p);
        struct mc_type *ty = parse_type(p);
        if (!g_err && ty && (pcur(p, 0, OP_LBRACE) || kcur(p, 0, MTC_ASM_BODY))) {
            reject_attrs(&attrs, "an 'iteration' declaration");
            struct mc_member *m = (struct mc_member *)mk(MCN_ITERATION, loc);
            m->access = access;
            m->is_static = is_static;
            m->type = ty;
            {
                int saved = p->in_iteration;
                p->in_iteration = 1;
                m->body = parse_body_list(p);
                p->in_iteration = saved;
            }
            return (struct mc_node *)m;
        }
        if (!g_err && ty && pcur(p, 0, OP_SEMI) && !had_acc) {
            reject_attrs(&attrs, "an 'iteration' declaration");
            adv(p);
            struct mc_member *m = (struct mc_member *)mk(MCN_ITERATION, loc);
            m->access = access;
            m->is_static = is_static;
            m->type = ty;
            return (struct mc_node *)m;
        }
        ckpt_restore(p, &ck);
    }
    /* 构造函数：ident 紧跟 '(' 且名字==类名（或任意，宽松） */
    const mc_token *c0 = cur(p);
    if (c0 && c0->kind == MTC_IDENT && pcur(p, 1, OP_LPAREN)) {
        reject_attrs(&attrs, "a constructor");
        struct mc_member *m = (struct mc_member *)mk(MCN_CONSTRUCTOR, loc);
        m->name = strdupz(c0);
        m->access = access;              /* 修饰符必须落到成员上（成员级可见性判定用，规范 6.2） */
        m->is_static = is_static;
        adv(p);
        m->params = parse_params(p);
        m->body = parse_body_list(p);
        m->annot_uses = annots;
        return (struct mc_node *)m;
    }
    /* 字段或方法 */
    struct mc_type *ty = parse_type(p);
    const mc_token *nm = expect_ident(p);
    if (!nm) return NULL;
    struct mc_member *m = (struct mc_member *)mk(MCN_METHOD, loc);
    m->access = access; m->is_final = is_final; m->is_abstract = is_abstract;
    m->is_static = is_static;
    m->abstract_explicit = is_abstract;
    m->type = ty; m->name = strdupz(nm); m->annot_uses = annots;
    /* 泛型方法：类型参数表只出现在方法上（字段没有） */
    if (pcur(p, 0, OP_LT)) {
        m->generics = parse_generics_decl(p);
        if (!pcur(p, 0, OP_LPAREN)) {
            set_err("expected '(' after generic method type parameters");
            return (struct mc_node *)m;
        }
    }
    if (pcur(p, 0, OP_LPAREN)) {  /* 方法 */
        reject_attrs_ex(&attrs, "a class method", 1);
        m->params = parse_params(p);
        if (attrs.has_asm) {
            if (m->generics) {
                set_err("compiler attribute '#asm' cannot be applied to a generic method");
                return (struct mc_node *)m;
            }
            if (is_abstract) {
                set_err("compiler attribute '#asm' cannot be applied to an abstract method");
                return (struct mc_node *)m;
            }
            if (!kcur(p, 0, MTC_ASM_BODY)) {
                set_err("compiler attribute '#asm' requires a method body");
                return (struct mc_node *)m;
            }
            m->is_asm = 1;
            m->asm_body = dups(cur(p)->text ? cur(p)->text : "", cur(p)->len);
            adv(p);
            m->base.kind = MCN_METHOD;
            (void)className;
            return (struct mc_node *)m;
        }
        if (pcur(p, 0, OP_LBRACE)) {
            m->body = parse_body_list(p);
        } else {
            expect_punct(p, OP_SEMI);   /* 无体方法（接口 / 抽象） */
            m->is_abstract = 1;
        }
        m->base.kind = MCN_METHOD;
    } else {                      /* 字段 */
        m->base.kind = MCN_FIELD;
        if (attrs.has_asm) {
            set_err("compiler attribute '#asm' can only be applied to top-level functions and class methods (not class fields)");
            return (struct mc_node *)m;
        }
        if (attrs.has_section) {
            set_err("compiler attribute '#section' is only allowed on top-level functions and global data");
            return (struct mc_node *)m;
        }
        if (attrs.has_align) { m->attr_align = attrs.align; m->attr_align_loc = attrs.align_loc; }
        if (pcur(p, 0, OP_ASSIGN)) { adv(p); m->init = parse_expr(p); }
        expect_punct(p, OP_SEMI);
    }
    (void)className;
    return (struct mc_node *)m;
}

/* 类成员入口：注解 + 修饰符前缀（含 `static` 试探），再交声明形态解析
 * 试探先保存状态按修饰符解析；声明形态不成立时完整回滚为普通类型名 / 字段名 / 方法名路径 */
static struct mc_node *parse_member(struct mc_parser *p, const char *className)
{
    struct member_prefix pf = {0};
    while (kcur(p, 0, MTC_AT)) append(&pf.annots, &pf.atail, parse_annot_use(p));
    const mc_token *t0 = cur(p);
    pf.loc = t0 ? t0->loc : (mc_src_loc){0,0};
    struct parse_ckpt static_ck;
    struct member_prefix saved = pf;
    int tried_static = 0;
    while (!g_err) {
        if (kcur(p, 0, MTC_HASH)) { parse_compiler_attr(p, &pf.attrs); continue; }
        if (!pf.had_acc && !pf.is_final && !pf.is_abstract &&
            (kcur(p, 0, MTC_KW_PUBLIC) || kcur(p, 0, MTC_KW_PRIVATE) || kcur(p, 0, MTC_KW_SELF))) {
            pf.had_acc = kcur(p, 0, MTC_KW_PUBLIC) || kcur(p, 0, MTC_KW_PRIVATE) || kcur(p, 0, MTC_KW_SELF);
            pf.access = parse_access(p);
            continue;
        }
        if (!pf.is_final && kcur(p, 0, MTC_KW_FINAL)) { pf.is_final = 1; adv(p); continue; }
        if (!pf.is_abstract && kcur(p, 0, MTC_KW_ABSTRACT)) { pf.is_abstract = 1; adv(p); continue; }
        /* 'self' 可作实例成员标记出现在类型前（如 `final self f64 k`） */
        if (!pf.saw_member_self && (pf.had_acc || pf.is_final || pf.is_abstract) &&
            kcur(p, 0, MTC_KW_SELF)) {
            pf.saw_member_self = 1; adv(p); continue;
        }
        if (!pf.is_static && !tried_static && tok_is(p, 0, "static")) {
            ckpt_save(p, &static_ck);
            saved = pf;
            adv(p);
            pf.is_static = 1;
            tried_static = 1;
            continue;
        }
        break;
    }
    struct mc_node *res = parse_member_decl(p, className, &pf);
    /* 回滚判定：`static` 作为类型名的形态
     *  - 声明形态解析失败（`static f;` / `static f()`，后者 f 类型被构造器分支接住时按类名判）
     *  - 属性 / 修饰符错误（static #section）保留静态解释的诊断，不回滚为类型名错误 */
    int rollback = !res;
    if (!rollback && tried_static && pf.is_static && res->kind == MCN_CONSTRUCTOR) {
        const struct mc_member *cm = (const struct mc_member *)res;
        if (!className || !cm->name || strcmp(cm->name, className) != 0) rollback = 1;
    }
    if (rollback && tried_static && pf.is_static) {
        ckpt_restore(p, &static_ck);
        pf = saved;
        res = parse_member_decl(p, className, &pf);
    }
    return res;
}

/* ---------- 函数 ---------- */
static struct mc_node *parse_function(struct mc_parser *p, enum mc_access access,
                                      int is_final, int is_abstract, struct mc_node *annots,
                                      int is_export, int is_extern, struct mc_attr_set *attrs)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0 ? t0->loc : (mc_src_loc){0,0};
    struct mc_type *ret = parse_type(p);
    const mc_token *nm = expect_ident(p);
    if (!nm) return NULL;
    struct mc_member *m = (struct mc_member *)mk(MCN_METHOD, loc);
    m->access = access; m->is_final = is_final; m->is_abstract = is_abstract;
    m->abstract_explicit = is_abstract;
    if (attrs && attrs->has_section) {
        if (is_extern) {
            set_err("compiler attributes cannot be applied to an 'extern' declaration");
            return (struct mc_node *)m;
        }
        m->attr_section_name = attrs->section;
        m->attr_section_loc = attrs->section_loc;
    }
    m->type = ret; m->name = strdupz(nm); m->annot_uses = annots;
    /* 类型参数表：函数声明与泛型类同一套语法/约束 */
    if (pcur(p, 0, OP_LT)) m->generics = parse_generics_decl(p);
    m->params = parse_params(p);
    m->is_export = is_export;
    m->is_extern = is_extern;
    if (attrs && attrs->has_asm) {
        if (is_extern) {
            set_err("compiler attribute '#asm' cannot be applied to an 'extern' declaration (it has no body)");
            return (struct mc_node *)m;
        }
        if (m->generics) {
            set_err("compiler attribute '#asm' cannot be applied to a generic function");
            return (struct mc_node *)m;
        }
        if (!kcur(p, 0, MTC_ASM_BODY)) {
            set_err("compiler attribute '#asm' requires a function body");
            return (struct mc_node *)m;
        }
        m->is_asm = 1;
        m->asm_body = dups(cur(p)->text ? cur(p)->text : "", cur(p)->len);
        adv(p);
        return (struct mc_node *)m;
    }
    if (is_extern) {
        /* 外部声明以 `;` 结束，body 留空（sema 不检查函数体、码生不发射） */
        if (pcur(p, 0, OP_LBRACE)) {
            set_err("'extern' function declaration cannot have a body");
            return (struct mc_node *)m;
        }
        expect_punct(p, OP_SEMI);
        return (struct mc_node *)m;
    }
    if (is_export && !pcur(p, 0, OP_LBRACE)) {
        set_err("exported function requires a body (only 'extern' declarations omit it)");
        return (struct mc_node *)m;
    }
    m->body = parse_body_list(p);
    return (struct mc_node *)m;
}

/* ---------- annotation 声明 ---------- */
static struct mc_node *parse_annot_decl(struct mc_parser *p, enum mc_access access)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0 ? t0->loc : (mc_src_loc){0,0};
    adv(p); /* annotation */
    struct mc_annot_decl *a = (struct mc_annot_decl *)mk(MCN_ANNOT_DECL, loc);
    a->access = access;
    const mc_token *nm = expect_ident(p);
    if (nm) a->name = strdupz(nm);
    if (kcur(p, 0, MTC_KW_EXTENDS)) {
        adv(p);
        for (;;) {
            const mc_token *b = expect_ident(p);
            if (b) a->extends = append_str(a->extends, &a->nextends, b->text);
            if (pcur(p, 0, OP_COMMA)) { adv(p); continue; }
            break;
        }
    }
    expect_punct(p, OP_LBRACE);
    struct mc_node *head = NULL, *tail = NULL;
    while (!pcur(p, 0, OP_RBRACE) && !is_eof(cur(p)) && !g_err) {
        const mc_token *before = cur(p);          /* 不前进即报错，避免死循环 */
        if (kcur(p, 0, MTC_KW_SELF)) adv(p);       /* 注解参数可用 self 前缀 */
        struct mc_type *ty = parse_type(p);
        const mc_token *pn = expect_ident(p);
        if (pn == NULL) { set_err("expected annotation parameter name"); break; }
        struct mc_param *pa = (struct mc_param *)mk(MCN_PARAM, pn ? pn->loc : loc);
        pa->type = ty; if (pn) pa->name = strdupz(pn);
        if (pcur(p, 0, OP_ASSIGN)) { adv(p); pa->default_value = parse_expr(p); }  /* 默认值（规范 15.1.1） */
        expect_punct(p, OP_SEMI);
        append(&head, &tail, (struct mc_node *)pa);
        if (cur(p) == before) { set_err("annotation member did not advance"); break; }
    }
    if (!is_eof(cur(p))) expect_punct(p, OP_RBRACE);
    a->params = head;
    return (struct mc_node *)a;
}

/* 多段限定前缀：当前 token 是 `.` 时，若形如 `.seg::` 则把 seg 接到
 * first 后面并消费这些 token，返回点分前缀（`a.b`）；返回 NULL 不消费 */
static char *extend_qual(struct mc_parser *p, const char *first)
{
    char buf[512];
    snprintf(buf, sizeof buf, "%s", first ? first : "");
/* 前瞻：`.` ident (`.` ident)* `::` 才消费，其余原样返回 NULL（不消费） */
    int k = 0;
    while (ptok(p, k) && ptok(p, k)->kind == MTC_PUNCT && ptok(p, k)->op == OP_DOT &&
           ptok(p, k + 1) && path_seg_ok(ptok(p, k + 1))) {
        k += 2;
        if (ptok(p, k) && ptok(p, k)->kind == MTC_PUNCT && ptok(p, k)->op == OP_DCOLON) break;
    }
    if (k == 0 || !(ptok(p, k) && ptok(p, k)->kind == MTC_PUNCT && ptok(p, k)->op == OP_DCOLON))
        return NULL;
    for (int i = 0; i < k; i++) {
        const mc_token *t = cur(p);          /* 顺序消费：adv 之后 ptok 下标会漂移 */
        if (t && t->kind != MTC_PUNCT) {
            size_t L = strlen(buf);
            snprintf(buf + L, sizeof buf - L, ".%s", t->text ? t->text : "");
        }
        adv(p);
    }
    return strdup(buf);
}

/* 类引用：`Name` / `ns::Name` / `a.b::Name`（规范 4.2 限定名）
 * 返回**末段名**的 token，`*ns_qual` 写限定段（无限定则 NULL） */
static const mc_token *parse_class_ref(struct mc_parser *p, char **ns_qual)
{
    if (ns_qual) *ns_qual = NULL;
    const mc_token *a = expect_ident(p);
    if (!a) return NULL;
    char *deep = extend_qual(p, a->text);
    if (deep) {
        expect_punct(p, OP_DCOLON);
        const mc_token *b = expect_ident(p);
        if (!b) { free(deep); return a; }
        if (ns_qual) *ns_qual = deep; else free(deep);
        return b;
    }
    if (pcur(p, 0, OP_DCOLON)) {
        adv(p);
        const mc_token *b = expect_ident(p);
        if (!b) return a;
        if (ns_qual) *ns_qual = strdupz(a);
        return b;
    }
    return a;
}

/* ---------- class ---------- */
static struct mc_node *parse_class(struct mc_parser *p, enum mc_access access,
                                   int is_final, int is_copy, enum mc_class_kind ckind,
                                   struct mc_node *annots, struct mc_attr_set *attrs)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0 ? t0->loc : (mc_src_loc){0,0};
    adv(p); /* class / interface / abstract / enum */
    struct mc_class *c = (struct mc_class *)mk(MCN_CLASS, loc);
    c->access = access; c->is_final = is_final; c->is_copy = is_copy;
    c->ckind = ckind;
    c->annot_uses = annots;
    if (attrs && attrs->has_align) { c->attr_align = attrs->align; c->attr_align_loc = attrs->align_loc; }
    const mc_token *nm = expect_ident(p);
    if (nm) c->name = strdupz(nm);
    c->generics = parse_generics_decl(p);
    if (kcur(p, 0, MTC_KW_EXTENDS)) {
        adv(p);
        if (ckind == MCK_INTERFACE) {
            /* 规范 7.2：接口用 `extends 父接口[, ...]` 多继承，且接口**不** implements
             * 内部复用 implements 列表表达「这组父接口」——同一套多接口集合表示，
             * sema/codegen 的接口集合逻辑直接适用 */
            struct mc_node *ihead = NULL, *itail = NULL;
            do {
                char *ins = NULL;
                const mc_token *in = parse_class_ref(p, &ins);
                if (in) {
                    struct mc_ident *id = (struct mc_ident *)mk(MCN_IDENT, loc);
                    id->name = strdupz(in);
                    id->ns_qual = ins;
                    if (pcur(p, 0, OP_LT)) id->generics = parse_generics_if(p);   /* `extends I<s32>` */
                    append(&ihead, &itail, (struct mc_node *)id);
                }
            } while (pcur(p, 0, OP_COMMA) && (adv(p), 1));
            c->implements = ihead;
        } else {
            char *pns = NULL;
            const mc_token *b = parse_class_ref(p, &pns);   /* `ns::Base` 也可 */
            if (b) { c->parent = strdupz(b); c->parent_ns = pns; }
            /* 泛型父类实参：`extends Base<T>` / `extends Base<Box<T>>`（接口的 extends 已支持同一形式） */
            if (pcur(p, 0, OP_LT)) c->parent_generics = parse_generics_if(p);
        }
    }
    if (kcur(p, 0, MTC_KW_IMPLEMENTS)) {
        /* 规范 7.2：接口用 `extends 父接口[, ...]`，**接口不 implements**（该子句只用于类/枚举）
         * 对接口出现 implements 按解析错误处理（静默接受会把子句当成父接口集） */
        adv(p);
        struct mc_node *ihead = NULL, *itail = NULL;
        do {
            char *ins = NULL;
            const mc_token *in = parse_class_ref(p, &ins);   /* `ns::Iface` 也可 */
            if (in) {
                struct mc_ident *id = (struct mc_ident *)mk(MCN_IDENT, loc);
                id->name = strdupz(in);
                id->ns_qual = ins;
                if (pcur(p, 0, OP_LT)) id->generics = parse_generics_if(p);   /* `implements I<s32>` */
                append(&ihead, &itail, (struct mc_node *)id);
            }
        } while (pcur(p, 0, OP_COMMA) && (adv(p), 1));
        c->implements = ihead;
        /* **报错即止**：`set_err` 是覆盖写，继续解析时后续的 `expected punctuation` 会盖掉
         * 本条规范引文；主驱动见到错误标志即中止编译，半成品节点不会被使用 */
        if (ckind == MCK_INTERFACE) {
            set_err("interface cannot use 'implements' (规范 7.2: use 'extends <父接口>')");
            return (struct mc_node *)c;
        }
    }
    expect_punct(p, OP_LBRACE);
    struct mc_node *mhead = NULL, *mtail = NULL;
    if (ckind == MCK_ENUM) {
        /* 枚举体：先是常量列表（`Name` / `Name = 值` / `Name(关联数据)`），
         * 之后可跟普通成员（字段 / 方法 / 构造器 / 析构 / transform / from）——
         * 规范 7.4 允许枚举带**关联数据**（对应枚举构造器入参）并实现接口
         * 区分方式：`Ident` 之后紧跟 `=`、`(`（常量形式）或 `,`/`}` 时按常量解析，
         * 回退 token 位置按成员解析（parser 无回溯，这里手动保存/恢复 idx） */
        while (!pcur(p, 0, OP_RBRACE) && !is_eof(cur(p)) && !g_err) {
            const int save = p->idx;
            const mc_token *cn = cur(p);
            int is_const = 0;
            if (cn && cn->kind == MTC_IDENT) {
                const mc_token *nx = ptok(p, 1);
                /* 与枚举同名者一律是**构造器声明**，非常量 */
                int same_name = c->name && cn->text && strcmp(cn->text, c->name) == 0;
                if (!same_name && nx && (pcur(p, 1, OP_ASSIGN) || pcur(p, 1, OP_LPAREN) ||
                                         pcur(p, 1, OP_COMMA) || pcur(p, 1, OP_RBRACE) ||
                                         pcur(p, 1, OP_SEMI))) is_const = 1;
            }
            if (is_const) {
                adv(p);                                   /* 常量名 */
                struct mc_enum_const *ec = (struct mc_enum_const *)mk(MCN_ENUM_CONST, cn->loc);
                ec->name = strdupz(cn);
                if (pcur(p, 0, OP_ASSIGN)) { adv(p); ec->value = parse_expr(p); }
                else if (pcur(p, 0, OP_LPAREN)) {
                    adv(p);
                    ec->value = parse_expr_list(p);   /* 该函数已消费右括号 */
                    ec->is_data = 1;
                }
                append(&mhead, &mtail, (struct mc_node *)ec);
                if (pcur(p, 0, OP_COMMA)) adv(p);
                else if (pcur(p, 0, OP_SEMI)) adv(p);   /* `Red, Green;`：常量列表的分号收尾 */
            } else {
                p->idx = save;                            /* 回退：按成员解析 */
                const int before = p->idx;
                append(&mhead, &mtail, parse_member(p, c->name));
                if (p->idx == before) { set_err("enum member did not advance"); break; }
            }
        }
    } else {
        while (!pcur(p, 0, OP_RBRACE) && !is_eof(cur(p)) && !g_err)
            append(&mhead, &mtail, parse_member(p, c->name));
    }
    if (!is_eof(cur(p))) expect_punct(p, OP_RBRACE);
    c->members = mhead;
    return (struct mc_node *)c;
}

/* ---------- 变量声明语句 ---------- */
static int looks_like_decl(struct mc_parser *p)
{
    const mc_token *t = cur(p);
    if (!t) return 0;
    if (t->kind == MTC_KW_FINAL || t->kind == MTC_KW_READONLY || t->kind == MTC_KW_VOLATILE) return 1;
    if (t->kind == MTC_KW_VOID || t->kind == MTC_IDENT) {
        /* 扫描类型（含 * & [] 后缀），看是否后跟标识符 */
        int i = 0;
        const mc_token *tt = ptok(p, i);
        if (tt && (tt->kind == MTC_KW_VOID || tt->kind == MTC_IDENT)) {
            i++;
            /* 限定类型名 `ns::Type`（规范 4.2）：`demo::Widget h = ...;` 也按声明语句解析
             * 不这样看就会被当成 `ns::member` 表达式语句 */
            if (ptok(p, i) && ptok(p, i)->kind == MTC_PUNCT && ptok(p, i)->op == OP_DCOLON &&
                ptok(p, i + 1) && path_seg_ok(ptok(p, i + 1)))
                i += 2;
            else {
                /* 多段限定 `a.b::Type`：`.ident` 直到 `::ident` */
                int j = i;
                while (ptok(p, j) && ptok(p, j)->kind == MTC_PUNCT && ptok(p, j)->op == OP_DOT &&
                       ptok(p, j + 1) && path_seg_ok(ptok(p, j + 1))) {
                    j += 2;
                    if (ptok(p, j) && ptok(p, j)->kind == MTC_PUNCT && ptok(p, j)->op == OP_DCOLON)
                        break;
                }
                if (j > i && ptok(p, j) && ptok(p, j)->kind == MTC_PUNCT && ptok(p, j)->op == OP_DCOLON &&
                    ptok(p, j + 1) && path_seg_ok(ptok(p, j + 1)))
                    i = j + 2;
            }
            for (;;) {
                const mc_token *s = ptok(p, i);
                if (s && s->kind == MTC_PUNCT && (s->op == OP_STAR || s->op == OP_AMP)) { i++; continue; }
                if (s && s->kind == MTC_PUNCT && s->op == OP_LBRACK) {
                    i++;
                    while (ptok(p, i) && !(ptok(p, i)->kind == MTC_PUNCT && ptok(p, i)->op == OP_RBRACK)) i++;
                    if (ptok(p, i)) i++;
                    continue;
                }
                if (s && s->kind == MTC_PUNCT && s->op == OP_LT) {
                    /* 跳过泛型实参 <...> */
                    i++;
                    int depth = 1;
                    while (ptok(p, i) && depth > 0) {
                        const mc_token *g = ptok(p, i);
                        if (g->kind == MTC_PUNCT && g->op == OP_LT) depth++;
                        else if (g->kind == MTC_PUNCT && g->op == OP_GT) depth--;
                        else if (g->kind == MTC_PUNCT && g->op == OP_SHR) depth -= 2;   /* `>>` 收两级 */
                        i++;
                    }
                    continue;
                }
                break;
            }
            const mc_token *n = ptok(p, i);
            if (n && n->kind == MTC_IDENT) return 1;
        }
    }
    return 0;
}
static struct mc_node *parse_var_decl_stmt(struct mc_parser *p)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0 ? t0->loc : (mc_src_loc){0,0};
    struct mc_vardecl *v = (struct mc_vardecl *)mk(MCN_VAR_DECL, loc);
    if (kcur(p, 0, MTC_KW_FINAL)) { v->is_final = 1; adv(p); }
    v->type = parse_type(p);
    const mc_token *nm = expect_ident(p);
    if (nm) { v->name = strdupz(nm); v->name_loc = nm->loc; }
    else v->name_loc = loc;
    if (pcur(p, 0, OP_ASSIGN)) { adv(p); v->init = parse_expr(p); }
    else if (v->type && v->type->tkind == MT_ARRAY && v->type->size) {
        /* 定长数组声明 `s32[4] a;`：语义即**栈数组**（`T[n]` 为内联栈存储），与
         * `new T[n]`（字面量长度亦为栈数组）同构 ⇒ 合成为后者，复用既有的栈分配与元素寻址
         * 不合成则该声明**没有真实存储**，sema 放行后生成的程序**段错误**（实测）
         * 视图 `s32[] a;`（size == 0）不合成，按未初始化处理 */
        struct mc_new *nn = (struct mc_new *)mk(MCN_NEW, loc);
        nn->type = (struct mc_node *)v->type;
        v->init = (struct mc_node *)nn;
    }
    expect_punct(p, OP_SEMI);
    return (struct mc_node *)v;
}

/* ---------- 控制流语句 ---------- */
static struct mc_node *parse_if(struct mc_parser *p)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
    adv(p); expect_punct(p, OP_LPAREN);
    struct mc_if *n = (struct mc_if *)mk(MCN_IF, loc);
    n->cond = parse_expr(p);
    expect_punct(p, OP_RPAREN);
    n->then_body = parse_stmt(p);
    if (kcur(p, 0, MTC_KW_ELSE)) { adv(p); n->else_body = parse_stmt(p); }
    return (struct mc_node *)n;
}
static struct mc_node *parse_for(struct mc_parser *p)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
    adv(p); expect_punct(p, OP_LPAREN);
    struct mc_for *n = (struct mc_for *)mk(MCN_FOR, loc);
    if (pcur(p, 0, OP_SEMI)) adv(p);
    else n->init = parse_stmt(p);
    if (!pcur(p, 0, OP_SEMI)) n->cond = parse_expr(p);
    expect_punct(p, OP_SEMI);
    if (!pcur(p, 0, OP_RPAREN)) n->step = parse_expr(p);
    expect_punct(p, OP_RPAREN);
    n->body = parse_stmt(p);
    return (struct mc_node *)n;
}
static struct mc_node *parse_while(struct mc_parser *p)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
    adv(p); expect_punct(p, OP_LPAREN);
    struct mc_while *n = (struct mc_while *)mk(MCN_WHILE, loc);
    n->cond = parse_expr(p);
    expect_punct(p, OP_RPAREN);
    n->body = parse_stmt(p);
    return (struct mc_node *)n;
}
static struct mc_node *parse_foreach(struct mc_parser *p)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
    adv(p); expect_punct(p, OP_LPAREN);
    struct mc_foreach *n = (struct mc_foreach *)mk(MCN_FOREACH, loc);
    struct mc_vardecl *v = (struct mc_vardecl *)mk(MCN_VAR_DECL, loc);
    v->type = parse_type(p);
    const mc_token *nm = expect_ident(p);
    if (nm) { v->name = strdupz(nm); v->name_loc = nm->loc; }
    else v->name_loc = loc;
    n->var = (struct mc_node *)v;
    if (tok_is(p, 0, "in")) adv(p);
    /* `move` 是上下文关键字：只有后面紧跟一个 place 起点、且非函数调用 `move(...)` 时
     * 才视为「按值消费数组」前缀
     * `foreach (T x in move)`（变量名叫 move）/ `move.arr` 仍按普通标识符解析 */
    if (tok_is(p, 0, "move")) {
        int place_start = (kcur(p, 1, MTC_IDENT) && !pcur(p, 2, OP_LPAREN)) ||
                          kcur(p, 1, MTC_KW_THIS) || kcur(p, 1, MTC_KW_SUPER) ||
                          pcur(p, 1, OP_STAR);
        if (place_start) {
            n->iter_move = 1;
            adv(p);
        }
    }
    n->col = parse_expr(p);
    expect_punct(p, OP_RPAREN);
    n->body = parse_stmt(p);
    return (struct mc_node *)n;
}
static struct mc_node *parse_switch(struct mc_parser *p)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
    adv(p); expect_punct(p, OP_LPAREN);
    struct mc_switch *n = (struct mc_switch *)mk(MCN_SWITCH, loc);
    n->expr = parse_expr(p);
    expect_punct(p, OP_RPAREN);
    expect_punct(p, OP_LBRACE);
    struct mc_node *chead = NULL, *ctail = NULL;
    while (!pcur(p, 0, OP_RBRACE) && !is_eof(cur(p)) && !g_err) {
        struct mc_case *ca = (struct mc_case *)mk(MCN_CASE, cur(p)->loc);
        if (kcur(p, 0, MTC_KW_CASE)) {
            adv(p); ca->value = parse_expr(p);
        } else if (kcur(p, 0, MTC_KW_DEFAULT)) {
            adv(p);
        } else { set_err("expected case"); break; }
        expect_punct(p, OP_COLON);
        struct mc_node *bh = NULL, *bt = NULL;
        while (!pcur(p, 0, OP_RBRACE) && !kcur(p, 0, MTC_KW_CASE) && !kcur(p, 0, MTC_KW_DEFAULT) && !is_eof(cur(p)) && !g_err)
            append(&bh, &bt, parse_stmt(p));
        ca->body = bh;
        append(&chead, &ctail, (struct mc_node *)ca);
    }
    if (!is_eof(cur(p))) expect_punct(p, OP_RBRACE);
    n->cases = chead;
    return (struct mc_node *)n;
}
static struct mc_node *parse_try(struct mc_parser *p)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
    adv(p);
    struct mc_try *n = (struct mc_try *)mk(MCN_TRY, loc);
    n->body = parse_stmt(p);
    struct mc_node *ch = NULL, *ct = NULL;
    while (kcur(p, 0, MTC_KW_CATCH)) {
        adv(p); expect_punct(p, OP_LPAREN);
        struct mc_catch *c = (struct mc_catch *)mk(MCN_CATCH, cur(p)->loc);
        if (pcur(p, 0, OP_ELLIPSIS)) {
            adv(p);   /* catch (...) 通配 */
            c->type = NULL; c->var = NULL;
        } else {
            c->type = parse_type(p);
            const mc_token *vn = expect_ident(p);
            if (vn) c->var = strdupz(vn);
        }
        expect_punct(p, OP_RPAREN);
        c->body = parse_stmt(p);
        append(&ch, &ct, (struct mc_node *)c);
    }
    n->catches = ch;
    if (tok_is(p, 0, "finally")) { adv(p); n->finally_body = parse_stmt(p); }
    return (struct mc_node *)n;
}

static struct mc_node *parse_stmt(struct mc_parser *p)
{
    if (p->depth >= MC_PARSE_MAX_DEPTH) { set_err("statement nesting too deep"); return NULL; }
    p->depth++;
    struct mc_node *r = parse_stmt_inner(p);
    p->depth--;
    return r;
}

static struct mc_node *parse_stmt_inner(struct mc_parser *p)
{
    const mc_token *t = cur(p);
    if (!t || t->kind == MTC_EOF) return NULL;
    switch (t->kind) {
        case MTC_KW_IF: return parse_if(p);
        case MTC_KW_FOR: return parse_for(p);
        case MTC_KW_WHILE: return parse_while(p);
        case MTC_KW_FOREACH: return parse_foreach(p);
        case MTC_KW_SWITCH: return parse_switch(p);
        case MTC_KW_TRY: return parse_try(p);
        case MTC_KW_RETURN: {
            const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
            adv(p);
            struct mc_return *r = (struct mc_return *)mk(MCN_RETURN, loc);
            if (!pcur(p, 0, OP_SEMI)) r->value = parse_expr(p);
            /* 双返回值：**只允许在 `iteration` 体内**写
             *   `return <数组>, <有效长度>;`
             * 其它位置的 `,` 仍按语法错误处理（语言没有逗号运算符） */
            if (p->in_iteration && pcur(p, 0, OP_COMMA)) {
                adv(p);
                r->value2 = parse_expr(p);
            }
            expect_punct(p, OP_SEMI);
            return (struct mc_node *)r;
        }
        case MTC_KW_THROW: {
            const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
            adv(p);
            struct mc_throw *th = (struct mc_throw *)mk(MCN_THROW, loc);
            th->value = parse_expr(p);
            expect_punct(p, OP_SEMI);
            return (struct mc_node *)th;
        }
        case MTC_KW_CONSTRUCT: {
            const mc_token *t0 = cur(p); mc_src_loc loc = t0->loc;
            adv(p);
            struct mc_construct *c = (struct mc_construct *)mk(MCN_CONSTRUCT, loc);
            struct mc_node *head = NULL, *tail = NULL;
            for (;;) {
                struct mc_node *e = parse_expr(p);
                append(&head, &tail, e);
                if (pcur(p, 0, OP_COMMA)) { adv(p); continue; }
                break;
            }
            c->args = head;
            expect_punct(p, OP_SEMI);
            return (struct mc_node *)c;
        }
        case MTC_KW_BREAK: { mc_src_loc loc = t->loc; adv(p); expect_punct(p, OP_SEMI); return mk(MCN_BREAK, loc); }
        case MTC_KW_CONTINUE: { mc_src_loc loc = t->loc; adv(p); expect_punct(p, OP_SEMI); return mk(MCN_CONTINUE, loc); }
        case MTC_INLINE_ASM: {
            /* 内联汇编语句：since edition 1（规范 §18.2）；词法层仅在标识符 asm 后紧跟 '{' 时产出该 token
             * 表达式位置出现同一 token 由 parse_primary 报解析错误 */
            if (!mc_edition_has(1)) {
                set_err("inline asm statements require edition 1 or newer");
                return NULL;
            }
            struct mc_inline_asm *ia = (struct mc_inline_asm *)mk(MCN_INLINE_ASM, t->loc);
            ia->text = dups(t->text ? t->text : "", t->len);
            ia->body_line = t->body_line;
            adv(p);
            return (struct mc_node *)ia;
        }
        case MTC_PUNCT:
            if (t->op == OP_LBRACE) return parse_compound(p);
            break;
        default: break;
    }
    if (looks_like_decl(p)) return parse_var_decl_stmt(p);
    /* 表达式语句 */
    mc_src_loc loc = t->loc;
    struct mc_stmtexpr *e = (struct mc_stmtexpr *)mk(MCN_EXPR_STMT, loc);
    e->expr = parse_expr(p);
    expect_punct(p, OP_SEMI);
    return (struct mc_node *)e;
}

/* ---------- 表达式（优先级爬升） ---------- */
static int is_binary_op(enum mc_punct_op op)
{
    switch (op) {
        case OP_OR: case OP_AND: case OP_PIPE: case OP_CARET: case OP_AMP:
        case OP_EQ: case OP_NEQ: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
        case OP_SHL: case OP_SHR: case OP_PLUS: case OP_MINUS:
        case OP_STAR: case OP_SLASH: case OP_PERCENT:
            return 1;
        default: return 0;
    }
}
static int is_assign_op(enum mc_punct_op op)
{
    switch (op) {
        case OP_ASSIGN: case OP_ADD_ASSIGN: case OP_SUB_ASSIGN: case OP_MUL_ASSIGN:
        case OP_DIV_ASSIGN: case OP_MOD_ASSIGN: case OP_AND_ASSIGN: case OP_OR_ASSIGN:
        case OP_XOR_ASSIGN: case OP_SHL_ASSIGN: case OP_SHR_ASSIGN:
            return 1;
        default: return 0;
    }
}
static int is_unary_op(enum mc_punct_op op)
{
    switch (op) {
        case OP_NOT: case OP_TILDE: case OP_MINUS: case OP_PLUS:
        case OP_AMP: case OP_STAR: case OP_INC: case OP_DEC:
            return 1;
        default: return 0;
    }
}
static int prec(enum mc_punct_op op)
{
    switch (op) {
        case OP_OR: return 1;
        case OP_AND: return 2;
        case OP_PIPE: return 3;
        case OP_CARET: return 4;
        case OP_AMP: return 5;
        case OP_EQ: case OP_NEQ: return 6;
        case OP_LT: case OP_GT: case OP_LE: case OP_GE: return 7;
        case OP_SHL: case OP_SHR: return 8;
        case OP_PLUS: case OP_MINUS: return 9;
        case OP_STAR: case OP_SLASH: case OP_PERCENT: return 10;
        default: return 0;
    }
}

/* 整数立即数：用 strtoull 解析后按位模式存入 long long
 * strtoll 会把 `0xFFFFFFFFFFFFFFFF` / `18446744073709551615` 饱和成 INT64_MAX
 * （`u64 x = <u64 max>;` 编译成 9223372036854775807），大值字面量的位模式丢失 */
static long long parse_int_val(const mc_token *t)
{
    const char *s = t->text;
    unsigned long long v;
    /* 范围检查在**词法层**（lex_number）：那边首个错误即定、且带 line/col
     * 放在这里会被后续的语法错误覆盖（set_err 是后写覆盖） */
    if (s[0]=='0' && (s[1]=='x'||s[1]=='X')) v = strtoull(s+2, NULL, 16);
    else if (s[0]=='0' && (s[1]=='b'||s[1]=='B')) v = strtoull(s+2, NULL, 2);
    else v = strtoull(s, NULL, 10);
    return (long long)v;
}

static struct mc_node *parse_primary(struct mc_parser *p);
static struct mc_node *parse_unary(struct mc_parser *p);
static struct mc_node *parse_binary(struct mc_parser *p, int minprec);
static struct mc_node *parse_ternary(struct mc_parser *p);
static struct mc_node *parse_assign(struct mc_parser *p);
static struct mc_node *parse_assign(struct mc_parser *p);

/* `Box<s32>(...)` / `ns::Box<s32>(...)`：**不带 `new`** 的泛型构造调用
 * `IDENT <` 与小于运算在语法上无法区分（`a < b > (c)` 也合法），识别条件三条：
 *   ① 基名大写字母开头（本语言类型名写法）
 *   ② `<` 有配对的 `>`（`>>` 收两级）
 *   ③ 紧跟 `(`
 * 不满足则按比较运算符解析；带 `new` 的写法不受影响 */
static int type_ctor_base(const struct mc_node *e)
{
    const char *nm = NULL;
    if (!e) return 0;
    if (e->kind == MCN_IDENT) nm = ((const struct mc_ident *)e)->name;
    else if (e->kind == MCN_NS_MEMBER) nm = ((const struct mc_memberx *)e)->name;
    return nm && nm[0] >= 'A' && nm[0] <= 'Z';
}

static int generic_ctor_ahead(struct mc_parser *p)
{
    int depth = 0;
    for (int k = 0; k < 64; k++) {
        const mc_token *t = ptok(p, k);
        if (!t) return 0;
        if (t->kind != MTC_PUNCT) continue;   /* 标识符/字面量：类型实参里正常 */
        if (t->op == OP_LT) depth++;
        else if (t->op == OP_GT) depth--;
        else if (t->op == OP_SHR) depth -= 2;
        else if (t->op == OP_SEMI || t->op == OP_LBRACE || t->op == OP_RBRACE ||
                 t->op == OP_EQ || t->op == OP_LPAREN || t->op == OP_RPAREN ||
                 t->op == OP_LBRACK) return 0;
        if (depth <= 0) {
            const mc_token *nx = ptok(p, k + 1);
            return depth == 0 && nx && nx->kind == MTC_PUNCT && nx->op == OP_LPAREN;
        }
    }
    return 0;
}

static struct mc_node *parse_postfix(struct mc_parser *p)
{
    struct mc_node *e = parse_primary(p);
    for (;;) {
        if (pcur(p, 0, OP_DOT)) {
            adv(p); const mc_token *nm = expect_ident(p);
            struct mc_memberx *m = (struct mc_memberx *)mk(MCN_MEMBER, e ? e->loc : (mc_src_loc){0,0});
            m->obj = e; if (nm) { m->name = strdupz(nm); m->name_loc = nm->loc; } e = (struct mc_node *)m;
        } else if (pcur(p, 0, OP_DCOLON) && ptok(p, 1) &&
                   ptok(p, 1)->kind == MTC_PUNCT && ptok(p, 1)->op == OP_LT) {
            /* turbofish 显式类型实参：`f::<s32>(x)` / `obj.m::<s64>(x)` / `g::<Box<s32>>(b)`
             * `::<` 在表达式位置原不合法（`::` 后必须跟标识符），不与比较运算冲突
             * 实参按类型解析，嵌套泛型的收尾 `>>` 由 close_generic 拆开 */
            adv(p);   /* :: */
            struct mc_generics *tg = parse_generics_if(p);
            if (!pcur(p, 0, OP_LPAREN)) {
                set_err("expected '(' after explicit type arguments");
                return e;
            }
            adv(p);
            struct mc_call *tc = (struct mc_call *)mk(MCN_CALL, e ? e->loc : (mc_src_loc){0,0});
            tc->fn = e; tc->type_args = tg; tc->args = parse_expr_list(p);
            e = (struct mc_node *)tc;
        } else if (pcur(p, 0, OP_DCOLON)) {
            adv(p); const mc_token *nm = expect_ident(p);
            struct mc_memberx *m = (struct mc_memberx *)mk(MCN_NS_MEMBER, e ? e->loc : (mc_src_loc){0,0});
            m->obj = e; if (nm) { m->name = strdupz(nm); m->name_loc = nm->loc; } e = (struct mc_node *)m;
        } else if (pcur(p, 0, OP_LBRACK)) {
            adv(p);
            struct mc_index *x = (struct mc_index *)mk(MCN_INDEX, e ? e->loc : (mc_src_loc){0,0});
            x->obj = e; x->idx = parse_expr(p); expect_punct(p, OP_RBRACK);
            e = (struct mc_node *)x;
        } else if (pcur(p, 0, OP_LT) && type_ctor_base(e) && generic_ctor_ahead(p)) {
            /* 不带 `new` 的泛型构造调用：表示成 `MCN_NEW`（与本语言既有的 `Type(args)` 构造语义一致，
             * 码生/sema 都按构造处理） */
            mc_src_loc loc0 = e ? e->loc : (mc_src_loc){0,0};
            struct mc_type *ty = (struct mc_type *)mk(MCN_TYPE, loc0);
            ty->tkind = MT_PRIMARY;
            if (e->kind == MCN_IDENT) {
                ty->name = strdup(((struct mc_ident *)e)->name);
            } else {
                struct mc_memberx *mx = (struct mc_memberx *)e;
                if (mx->obj && mx->obj->kind == MCN_IDENT)
                    ty->ns_qual = strdup(((struct mc_ident *)mx->obj)->name);
                ty->name = strdup(mx->name);
            }
            ty->generics = parse_generics_if(p);     /* 消费 `<...>` */
            expect_punct(p, OP_LPAREN);
            struct mc_new *nn = (struct mc_new *)mk(MCN_NEW, loc0);
            nn->type = (struct mc_node *)ty;
            nn->args = parse_expr_list(p);   /* 自己消费 `)` */
            e = (struct mc_node *)nn;
        } else if (pcur(p, 0, OP_LPAREN)) {
            adv(p);
            struct mc_call *c = (struct mc_call *)mk(MCN_CALL, e ? e->loc : (mc_src_loc){0,0});
            c->fn = e; c->args = parse_expr_list(p);
            e = (struct mc_node *)c;
        } else if (pcur(p, 0, OP_INC) || pcur(p, 0, OP_DEC)) {
            enum mc_punct_op op = cur(p)->op; mc_src_loc loc = cur(p)->loc; adv(p);
            struct mc_unary *u = (struct mc_unary *)mk(MCN_POSTFIX, loc);
            u->op = op; u->operand = e; e = (struct mc_node *)u;
        } else break;
    }
    return e;
}
static struct mc_node *parse_primary(struct mc_parser *p)
{
    const mc_token *t = cur(p);
    if (!t) { set_err("expected expression"); return NULL; }
    switch (t->kind) {
        case MTC_INT: { struct mc_int_lit *n = (struct mc_int_lit *)mk(MCN_INT_LIT, t->loc); n->value = parse_int_val(t); adv(p); return (struct mc_node *)n; }
        case MTC_FLOAT: { struct mc_float_lit *n = (struct mc_float_lit *)mk(MCN_FLOAT_LIT, t->loc); n->value = strtod(t->text,NULL); adv(p); return (struct mc_node *)n; }
        case MTC_STRING: { struct mc_str_lit *n = (struct mc_str_lit *)mk(MCN_STRING_LIT, t->loc); n->text = strdupz(t); adv(p); return (struct mc_node *)n; }
        case MTC_CHAR: { struct mc_str_lit *n = (struct mc_str_lit *)mk(MCN_CHAR_LIT, t->loc); n->text = strdupz(t); adv(p); return (struct mc_node *)n; }
        case MTC_KW_TRUE: { struct mc_ident *n = (struct mc_ident *)mk(MCN_BOOL_LIT, t->loc); n->name = strdup("true"); adv(p); return (struct mc_node *)n; }
        case MTC_KW_FALSE: { struct mc_ident *n = (struct mc_ident *)mk(MCN_BOOL_LIT, t->loc); n->name = strdup("false"); adv(p); return (struct mc_node *)n; }
        case MTC_KW_NULL: adv(p); return mk(MCN_NULL_LIT, t->loc);
        case MTC_KW_THIS: adv(p); return mk(MCN_THIS, t->loc);
        case MTC_KW_SUPER: adv(p); return mk(MCN_SUPER, t->loc);
        case MTC_KW_NEW: {
            adv(p);
            struct mc_new *n = (struct mc_new *)mk(MCN_NEW, t->loc);
            n->type = (struct mc_node *)parse_type(p);
            /* `new T[]{...}`：类型是**空长度数组** `T[]`，随后跟花括号元素列表
             * `new T[n]{...}` 不采用（长度由元素个数推出，两处写长度会不一致） */
            if (pcur(p, 0, OP_LBRACE)) {
                struct mc_type *at = (struct mc_type *)n->type;
                if (at && at->tkind == MT_ARRAY) {
                    /* 数组字面量：since edition 1（规范 §18.2） */
                    if (!mc_edition_has(1)) {
                        set_err("array literals require edition 1 or newer");
                        return NULL;
                    }
                    adv(p);
                    n->lit = 1;
                    n->elems = parse_array_lit_elems(p);
                    return (struct mc_node *)n;
                }
                /* 非数组类型后跟 `{`：明确报错（落到通用 parse error） */
                set_err("array literal '{}' is only allowed after 'new T[]' (for example: new s32[]{1, 2, 3})");
                return (struct mc_node *)n;
            }
            if (pcur(p, 0, OP_LPAREN)) { adv(p); n->args = parse_expr_list(p); }
            return (struct mc_node *)n;
        }
        case MTC_IDENT: { struct mc_ident *n = (struct mc_ident *)mk(MCN_IDENT, t->loc); n->name = strdupz(t); adv(p); return (struct mc_node *)n; }
        case MTC_PUNCT:
            if (t->op == OP_LPAREN) {
                /* 显式转换：(类型) 表达式 —— 内置标量走快路径；类/接口/数组/指针/引用
                 * 用 token 形状扫描（规范 §3.8） */
                int end_off = 0, strong = 0;
                if (cast_type_scan(p, &end_off, &strong)) {
                    const mc_token *nx = ptok(p, end_off + 1);
                    int ok = 0;
                    if (nx) {
                        if (nx->kind == MTC_IDENT || nx->kind == MTC_INT || nx->kind == MTC_FLOAT ||
                            nx->kind == MTC_CHAR || nx->kind == MTC_STRING ||
                            nx->kind == MTC_KW_TRUE || nx->kind == MTC_KW_FALSE ||
                            nx->kind == MTC_KW_NULL || nx->kind == MTC_KW_THIS ||
                            nx->kind == MTC_KW_SUPER || nx->kind == MTC_KW_NEW)
                            ok = 1;
                        else if (nx->kind == MTC_PUNCT && nx->op == OP_LPAREN)
                            ok = 1;
                        else if (strong && nx->kind == MTC_PUNCT &&
                                 (nx->op == OP_MINUS || nx->op == OP_PLUS || nx->op == OP_STAR ||
                                  nx->op == OP_AMP || nx->op == OP_NOT || nx->op == OP_TILDE))
                            ok = 1;
                    }
                    if (ok) {
                        adv(p); /* (*/
                        struct mc_type *ty = parse_type(p);
                        expect_punct(p, OP_RPAREN);
                        struct mc_node *operand = parse_unary(p);
                        struct mc_cast *c = (struct mc_cast *)mk(MCN_CAST, t->loc);
                        c->type = ty; c->operand = operand;
                        return (struct mc_node *)c;
                    }
                }
                adv(p);
                struct mc_node *e = parse_expr(p);
                expect_punct(p, OP_RPAREN);
                return e;
            }
            break;
        default: break;
    }
    set_err("unexpected token in expression");
    return NULL;
}
static struct mc_node *parse_unary(struct mc_parser *p)
{
    const mc_token *t = cur(p);
    if (t && t->kind == MTC_PUNCT && is_unary_op(t->op)) {
        enum mc_punct_op op = t->op; mc_src_loc loc = t->loc; adv(p);
        struct mc_unary *u = (struct mc_unary *)mk(MCN_UNARY, loc);
        u->op = op; u->operand = parse_unary(p);
        return (struct mc_node *)u;
    }
    return parse_postfix(p);
}
static struct mc_node *parse_binary(struct mc_parser *p, int minprec)
{
    struct mc_node *lhs = parse_unary(p);
    for (;;) {
        const mc_token *t = cur(p);
        if (!t || t->kind != MTC_PUNCT || !is_binary_op(t->op)) break;
        int pr = prec(t->op);
        if (pr < minprec) break;
        enum mc_punct_op op = t->op; mc_src_loc loc = t->loc; adv(p);
        struct mc_node *rhs = parse_binary(p, pr + 1);
        struct mc_binary *b = (struct mc_binary *)mk(MCN_BINARY, loc);
        b->op = op; b->l = lhs; b->r = rhs;
        lhs = (struct mc_node *)b;
    }
    return lhs;
}
static struct mc_node *parse_ternary(struct mc_parser *p)
{
    struct mc_node *c = parse_binary(p, 1);
    if (pcur(p, 0, OP_QUESTION)) {
        mc_src_loc loc = cur(p)->loc; adv(p);
        struct mc_node *a = parse_expr(p);
        expect_punct(p, OP_COLON);
        struct mc_node *b = parse_expr(p);
        struct mc_ternary *t = (struct mc_ternary *)mk(MCN_TERNARY, loc);
        t->cond = c; t->a = a; t->b = b;
        return (struct mc_node *)t;
    }
    return c;
}
static struct mc_node *parse_assign(struct mc_parser *p)
{
    struct mc_node *lhs = parse_ternary(p);
    const mc_token *t = cur(p);
    if (t && t->kind == MTC_PUNCT && is_assign_op(t->op)) {
        enum mc_punct_op op = t->op; mc_src_loc loc = t->loc; adv(p);
        struct mc_node *rhs = parse_assign(p);
        struct mc_assign *a = (struct mc_assign *)mk(MCN_ASSIGN, loc);
        a->op = op; a->l = lhs; a->r = rhs;
        return (struct mc_node *)a;
    }
    return lhs;
}
static struct mc_node *parse_expr(struct mc_parser *p)
{
    if (p->depth >= MC_PARSE_MAX_DEPTH) { set_err("expression nesting too deep"); return NULL; }
    p->depth++;
    struct mc_node *r = parse_assign(p);
    p->depth--;
    return r;
}

/* ---------- import ---------- */
static struct mc_node *parse_import(struct mc_parser *p)
{
    struct mc_lexpath *path = parse_path_segs(p);
    if (pcur(p, 0, OP_DCOLON)) {
        adv(p);
        if (pcur(p, 0, OP_STAR)) { adv(p); path->base.kind = MCN_IMPORT_NS; }
        else {
            const mc_token *nm = expect_ident(p);
            /* `import a.b.ns::m;`：显式成员导入；成员单独存 member（不拼进 segs），
             * sema 据此区分「导入命名空间 ns」与「导入 ns 下的成员 m」（规范 4.2） */
            if (nm) path->member = strdupz(nm);
            path->base.kind = MCN_IMPORT_SIMPLE;
        }
    } else if (pcur(p, 0, OP_DOT) && pcur(p, 1, OP_STAR) && pcur(p, 2, OP_STAR)) {
        adv(p); adv(p); adv(p);
        path->base.kind = MCN_IMPORT_STAR2;
    } else {
        path->base.kind = MCN_IMPORT_SIMPLE;
    }
    expect_punct(p, OP_SEMI);
    return (struct mc_node *)path;
}

/* ---------- 顶层项 ---------- */
/* 顶层 extern 声明是函数还是数据：扫描到分号或左括号，先遇到 '(' 即函数 */
static int top_decl_is_function(struct mc_parser *p)
{
    for (int i = 0; ptok(p, i); i++) {
        const mc_token *t = ptok(p, i);
        if (t->kind == MTC_PUNCT && t->op == OP_LPAREN) return 1;
        if (t->kind == MTC_PUNCT && (t->op == OP_SEMI || t->op == OP_LBRACE)) return 0;
        if (t->kind == MTC_EOF) return 0;
    }
    return 0;
}

static struct mc_node *parse_global_decl(struct mc_parser *p, enum mc_access access,
                                         int is_export, int is_extern, int is_final,
                                         struct mc_node *annots, struct mc_attr_set *attrs)
{
    const mc_token *t0 = cur(p); mc_src_loc loc = t0 ? t0->loc : (mc_src_loc){0,0};
    if (annots) { set_err("annotations cannot be applied to a global declaration"); return NULL; }
    if (attrs && attrs->has_asm) {
        set_err(is_extern
                ? "compiler attribute '#asm' cannot be applied to an 'extern' declaration"
                : "compiler attribute '#asm' can only be applied to top-level functions and class methods (not global data)");
        return NULL;
    }
    if (attrs && (attrs->has_align || attrs->has_section)) {
        if (is_extern) {
            set_err("compiler attributes cannot be applied to an 'extern' declaration");
            return NULL;
        }
    }
    struct mc_global *g = (struct mc_global *)mk(MCN_GLOBAL, loc);
    g->access = access; g->is_export = is_export; g->is_extern = is_extern; g->is_final = is_final;
    if (attrs && attrs->has_align) { g->attr_align = attrs->align; g->attr_align_loc = attrs->align_loc; }
    if (attrs && attrs->has_section) { g->attr_section = attrs->section; g->attr_section_loc = attrs->section_loc; }
    g->type = parse_type(p);
    const mc_token *nm = expect_ident(p);
    if (!nm) return (struct mc_node *)g;
    g->name = strdupz(nm);
    if (pcur(p, 0, OP_LBRACK)) {
        if (g->type && g->type->tkind == MT_ARRAY) {
            set_err("multidimensional arrays are not supported yet");
            return (struct mc_node *)g;
        }
        adv(p);
        struct mc_type *arr = (struct mc_type *)mk(MCN_TYPE, loc);
        arr->tkind = MT_ARRAY;
        arr->elem = g->type;
        if (pcur(p, 0, OP_RBRACK)) { set_err("global array declaration requires an explicit size"); }
        else arr->size = parse_expr(p);
        if (!expect_punct(p, OP_RBRACK)) return (struct mc_node *)g;
        if (g->type && g->type->is_readonly) arr->is_readonly = 1;
        if (g->type && g->type->is_volatile) arr->is_volatile = 1;
        g->type = arr;
    }
    if (pcur(p, 0, OP_ASSIGN)) {
        if (is_extern) {
            set_err("'extern' data declaration cannot have an initializer");
            return (struct mc_node *)g;
        }
        adv(p);
        g->init = parse_expr(p);
    }
    expect_punct(p, OP_SEMI);
    return (struct mc_node *)g;
}

static struct mc_node *parse_top_item(struct mc_parser *p)
{
    struct mc_node *annots = NULL, *atail = NULL;
    while (kcur(p, 0, MTC_AT)) append(&annots, &atail, parse_annot_use(p));
    struct mc_attr_set attrs = {0};
    while (kcur(p, 0, MTC_HASH) && !g_err) parse_compiler_attr(p, &attrs);

    const mc_token *t = cur(p);
    if (!t || t->kind == MTC_EOF) return NULL;
    switch (t->kind) {
        case MTC_KW_PACKAGE: {
            if (attrs.has_align || attrs.has_section) { reject_attrs(&attrs, "a 'package' declaration"); return NULL; }
            adv(p);
            struct mc_lexpath *lp = parse_path_segs(p);
            lp->base.kind = MCN_PACKAGE;
            expect_punct(p, OP_SEMI);
            return (struct mc_node *)lp;
        }
        case MTC_KW_LIBRARY: {
            /* `library namespace <名>;` —— 声明本文件的 namespace 是 <名>，且该 namespace 是**库命名空间**
             * （本单元按库编译，规范 15.4.1）；库的**身份就是它的命名空间**：声明为 library 的 namespace，
             * 其所有文件都必须用这一形式声明，不可与普通 `namespace <名>;` 混用（见 sema 的 nsrec 检查）
             * 规范 15.4.1 的 `library package <路径>;` 形式不支持，只有 namespace 形式 */
            if (attrs.has_align || attrs.has_section) { reject_attrs(&attrs, "a 'library' declaration"); return NULL; }
            adv(p);
            if (!kcur(p, 0, MTC_KW_NAMESPACE)) { set_err("expected 'namespace' after 'library'"); return NULL; }
            adv(p);
            const mc_token *lnm = expect_ident(p);
            struct mc_lexpath *lp = (struct mc_lexpath *)mk(MCN_LIBRARY, t->loc);
            if (lnm) {
                lp->nsegs = 1;
                lp->segs = (char **)calloc(1, sizeof(char *));
                lp->segs[0] = strdupz(lnm);
            }
            expect_punct(p, OP_SEMI);
            return (struct mc_node *)lp;
        }
        case MTC_KW_IMPORT: { if (attrs.has_align || attrs.has_section) { reject_attrs(&attrs, "an 'import' declaration"); return NULL; } adv(p); return parse_import(p); }
        case MTC_KW_NAMESPACE: {
            if (attrs.has_align || attrs.has_section) { reject_attrs(&attrs, "a 'namespace' declaration"); return NULL; }
            adv(p);
            const mc_token *nm = expect_ident(p);
            struct mc_ident *id = (struct mc_ident *)mk(MCN_NAMESPACE, t->loc);
            if (nm) id->name = strdupz(nm);
            expect_punct(p, OP_SEMI);
            return (struct mc_node *)id;
        }
        case MTC_KW_ANNOTATION: if (attrs.has_align || attrs.has_section) { reject_attrs(&attrs, "an 'annotation' declaration"); return NULL; } return parse_annot_decl(p, MA_NONE);
        case MTC_KW_INSTANCE: {
            /* `instance Holder<u64>;`（规范 9.3）：顶层声明，与 import/namespace 同层
             * 注解无处展开，解析阶段拒绝 */
            if (annots) { set_err("annotations cannot be applied to an 'instance' declaration"); return NULL; }
            if (attrs.has_align || attrs.has_section) { reject_attrs(&attrs, "an 'instance' declaration"); return NULL; }
            adv(p);
            struct mc_type *ty = parse_type(p);
            if (!ty) return NULL;
            struct mc_instance *ins = (struct mc_instance *)mk(MCN_INSTANCE_DECL, t->loc);
            ins->type = ty;
            expect_punct(p, OP_SEMI);
            return (struct mc_node *)ins;
        }
        default: break;
    }
    enum mc_access access = MA_NONE;
    int n_access = 0, n_export = 0, n_extern = 0, n_global = 0, n_final = 0, n_copy = 0, n_abstract = 0;
    int access_after_export = 0;
    for (;;) {
        if (kcur(p, 0, MTC_KW_PUBLIC) || kcur(p, 0, MTC_KW_PRIVATE) || kcur(p, 0, MTC_KW_SELF)) {
            if (n_access) { set_err("duplicate access modifier on a top-level declaration (use only one of 'public', 'private' or 'self')"); return NULL; }
            access = kcur(p, 0, MTC_KW_PUBLIC) ? MA_PUBLIC : (kcur(p, 0, MTC_KW_PRIVATE) ? MA_PRIVATE : MA_SELF);
            n_access = 1;
            if (n_export || n_extern) access_after_export = 1;
            adv(p);
        } else if (kcur(p, 0, MTC_KW_EXPORT)) {
            if (n_export) { set_err("duplicate 'export' modifier on a top-level declaration"); return NULL; }
            n_export = 1; adv(p);
        } else if (kcur(p, 0, MTC_KW_EXTERN)) {
            if (n_extern) { set_err("duplicate 'extern' modifier on a top-level declaration"); return NULL; }
            n_extern = 1; adv(p);
        } else if (kcur(p, 0, MTC_KW_GLOBAL)) {
            if (n_global) { set_err("duplicate 'global' modifier on a top-level declaration"); return NULL; }
            n_global = 1; adv(p);
        } else if (kcur(p, 0, MTC_KW_FINAL)) {
            if (n_final) { set_err("duplicate 'final' modifier on a top-level declaration"); return NULL; }
            n_final = 1; adv(p);
        } else if (kcur(p, 0, MTC_KW_COPY)) {
            if (n_copy) { set_err("duplicate 'copy' modifier on a top-level declaration"); return NULL; }
            n_copy = 1; adv(p);
        } else if (kcur(p, 0, MTC_KW_ABSTRACT)) {
            if (n_abstract) { set_err("duplicate 'abstract' modifier on a top-level declaration"); return NULL; }
            n_abstract = 1; adv(p);
        } else if (kcur(p, 0, MTC_HASH)) {
            parse_compiler_attr(p, &attrs);
        } else break;
    }
    if (reject_asm_align_combo(&attrs)) return NULL;
    int is_export = n_export, is_extern = n_extern;
    if (n_export && n_extern) {
        set_err(n_global
                ? "only one of 'export' or 'extern' is allowed on a global declaration (remove one)"
                : "only one of 'export' or 'extern' is allowed on a top-level function (remove one)");
        return NULL;
    }
    if (n_global) {
        if (n_copy || n_abstract || kcur(p, 0, MTC_KW_CLASS) || kcur(p, 0, MTC_KW_INTERFACE) ||
            kcur(p, 0, MTC_KW_ENUM) || kcur(p, 0, MTC_KW_ANNOTATION) ||
            kcur(p, 0, MTC_KW_INSTANCE)) {
            set_err("'global' is only allowed on data declarations (declare it on a global variable, not on a class/enum/interface/annotation/instance)");
            return NULL;
        }
        return parse_global_decl(p, access, is_export, is_extern, n_final, annots, &attrs);
    }
    /* extern 数据声明可带访问修饰符（顺序任意）：先于函数路径的访问顺序检查 */
    if (n_extern && !n_export && !n_final && !n_copy && !n_abstract &&
        !kcur(p, 0, MTC_KW_CLASS) && !kcur(p, 0, MTC_KW_INTERFACE) &&
        !kcur(p, 0, MTC_KW_ENUM) && !kcur(p, 0, MTC_KW_ANNOTATION) &&
        !kcur(p, 0, MTC_KW_INSTANCE) && !top_decl_is_function(p))
        return parse_global_decl(p, access, 0, 1, 0, annots, &attrs);
    if (access_after_export) {
        set_err("the access modifier must come before 'export'/'extern'");
        return NULL;
    }
    if ((n_export || n_extern) &&
        (n_final || n_copy || n_abstract ||
         kcur(p, 0, MTC_KW_CLASS) || kcur(p, 0, MTC_KW_INTERFACE) || kcur(p, 0, MTC_KW_ENUM) ||
         kcur(p, 0, MTC_KW_ANNOTATION) || kcur(p, 0, MTC_KW_INSTANCE))) {
        set_err(is_export ? "'export' is only allowed on top-level functions (declare it on a function, not on a class/enum/interface/annotation/instance)"
                          : "'extern' is only allowed on top-level functions (declare it on a function, not on a class/enum/interface/annotation/instance)");
        return NULL;
    }
    if (n_extern && !n_export && !top_decl_is_function(p))
        return parse_global_decl(p, access, 0, 1, 0, annots, &attrs);
    if (n_export && !n_extern && !top_decl_is_function(p)) {
        set_err("'export' data declaration requires 'global' (write 'export global <type> <name>;')");
        return NULL;
    }
    int is_final = n_final, is_copy = n_copy;
    if (n_abstract || kcur(p, 0, MTC_KW_CLASS) || kcur(p, 0, MTC_KW_INTERFACE) ||
        kcur(p, 0, MTC_KW_ENUM)) {
        if (attrs.has_asm) {
            set_err("compiler attribute '#asm' can only be applied to top-level functions and class methods (not class declarations)");
            return NULL;
        }
        if (attrs.has_section) {
            set_err("compiler attribute '#section' is only allowed on top-level functions and global data");
            return NULL;
        }
    } else if (kcur(p, 0, MTC_KW_ANNOTATION)) {
        if (attrs.has_align || attrs.has_section) { reject_attrs(&attrs, "an 'annotation' declaration"); return NULL; }
    } else if (attrs.has_align) {
        set_err("compiler attribute '#align' is only allowed on class declarations, class fields and global data");
        return NULL;
    }
    if (n_abstract) {
        return parse_class(p, access, is_final, is_copy, MCK_ABSTRACT, annots, &attrs);
    }
    if (kcur(p, 0, MTC_KW_CLASS))
        return parse_class(p, access, is_final, is_copy, MCK_CLASS, annots, &attrs);
    if (kcur(p, 0, MTC_KW_INTERFACE))
        return parse_class(p, access, is_final, is_copy, MCK_INTERFACE, annots, &attrs);
    if (kcur(p, 0, MTC_KW_ENUM))
        return parse_class(p, access, is_final, is_copy, MCK_ENUM, annots, &attrs);
    if (kcur(p, 0, MTC_KW_ANNOTATION))
        return parse_annot_decl(p, access);
    /* `final` / `copy` 只对类或类方法有意义（规范 §6.3 / §10.4）
     * 顶层函数不可被重写、也没有「复制函数」，两个修饰符在此报错（parse_function 会丢弃它们） */
    if (is_final)
        set_err("'final' only applies to a class or a class method (a top-level function cannot be overridden)");
    if (is_copy)
        set_err("'copy' only applies to a class declaration");
    return parse_function(p, access, is_final, 0, annots, is_export, is_extern, &attrs);
}

/* ---------- 入口 ---------- */
struct mc_node *mc_parse(const mc_token *toks, int ntok)
{
    g_err = 0; g_errbuf[0] = 0;
    /* 必须整体清零：pending_gt/depth/in_iteration 是解析状态，
     * 未初始化时读到的是栈上的野值（depth 撞 4096 会让任何输入直接报
     * "nesting too deep"；pending_gt 野值会让嵌套泛型的 `>>` 收尾错位） */
    struct mc_parser p = {0}; p.toks = toks; p.ntok = ntok; p.idx = 0;
    struct mc_node *head = NULL, *tail = NULL;
    while (cur(&p) && cur(&p)->kind != MTC_EOF && !g_err) {
        struct mc_node *n = parse_top_item(&p);
        if (n) append(&head, &tail, n);
    }
    if (g_err) return NULL;
    return head;
}
