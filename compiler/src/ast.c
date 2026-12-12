/* SPDX-License-Identifier: Apache-2.0 */
/* ast.c — AST 打印与释放 */
#include "ast.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void pad(int l) { for (int i = 0; i < l; i++) fputs("  ", stdout); }

static void dump_expr(const struct mc_node *n);

static const char *access_name(enum mc_access a)
{
    switch (a) {
        case MA_PUBLIC:  return "public ";
        case MA_PRIVATE: return "private ";
        case MA_SELF:    return "self ";
        default:         return "";
    }
}

/* ---------- 类型 ---------- */
static void dump_type(const struct mc_type *t)
{
    if (!t) return;
    fputs(t->qual ? t->qual : "", stdout);
    dump_type(t->elem);
    if (t->ns_qual) printf("%s::", t->ns_qual);
    fputs(t->name ? t->name : "", stdout);
    if (t->generics) {
        fputs("<", stdout);
        for (const struct mc_node *p = t->generics->params; p; p = p->next) {
            if (p != t->generics->params) fputs(", ", stdout);
            dump_type(((const struct mc_param *)p)->type);
        }
        fputs(">", stdout);
    }
    if (t->tkind == MT_PTR) fputs("*", stdout);
    else if (t->tkind == MT_REF) fputs("&", stdout);
    else if (t->tkind == MT_ARRAY) {
        if (t->size) { fputs("[", stdout); dump_expr(t->size); fputs("]", stdout); }
        else fputs("[]", stdout);
    }
}

static void dump_path(const struct mc_lexpath *p)
{
    for (int i = 0; i < p->nsegs; i++)
        printf("%s%s", i ? "." : "", p->segs[i]);
}

static void dump_expr(const struct mc_node *n)
{
    if (!n) { fputs("<null>", stdout); return; }
    switch (n->kind) {
        case MCN_INT_LIT:   printf("%lld", ((struct mc_int_lit *)n)->value); break;
        case MCN_FLOAT_LIT: printf("%g", ((struct mc_float_lit *)n)->value); break;
        case MCN_STRING_LIT: fputs(((struct mc_str_lit *)n)->text, stdout); break;
        case MCN_CHAR_LIT:  fputs(((struct mc_str_lit *)n)->text, stdout); break;
        case MCN_BOOL_LIT:  fputs(((struct mc_ident *)n)->name, stdout); break;
        case MCN_NULL_LIT:  fputs("null", stdout); break;
        case MCN_THIS:      fputs("this", stdout); break;
        case MCN_SUPER:     fputs("super", stdout); break;
        case MCN_IDENT:     fputs(((struct mc_ident *)n)->name, stdout); break;
        case MCN_TYPE:      dump_type(mc_to_type(n)); break;
        case MCN_NEW: {
            struct mc_new *x = (struct mc_new *)n;
            fputs("new ", stdout); dump_type(mc_to_type(x->type));
            if (x->lit) {
                /* 数组字面量：MCN_FILL 打印成空槽，与源码形状一致 */
                fputs("{", stdout);
                for (struct mc_node *a = x->elems; a; a = a->next) {
                    if (a != x->elems) fputs(", ", stdout);
                    if (a->kind == MCN_FILL) continue;
                    dump_expr(a);
                }
                fputs("}", stdout);
            } else if (x->args) {
                fputs("(", stdout);
                for (struct mc_node *a = x->args; a; a = a->next) { if (a != x->args) fputs(", ", stdout); dump_expr(a); }
                fputs(")", stdout);
            }
            break;
        }
        case MCN_CALL: {
            struct mc_call *c = (struct mc_call *)n;
            dump_expr(c->fn); fputs("(", stdout);
            for (struct mc_node *a = c->args; a; a = a->next) { if (a != c->args) fputs(", ", stdout); dump_expr(a); }
            fputs(")", stdout); break;
        }
        case MCN_MEMBER: { struct mc_memberx *m = (struct mc_memberx *)n; dump_expr(m->obj); printf(".%s", m->name); break; }
        case MCN_NS_MEMBER: { struct mc_memberx *m = (struct mc_memberx *)n; dump_expr(m->obj); printf("::%s", m->name); break; }
        case MCN_INDEX: { struct mc_index *x = (struct mc_index *)n; dump_expr(x->obj); fputs("[", stdout); dump_expr(x->idx); fputs("]", stdout); break; }
        case MCN_UNARY: { struct mc_unary *u = (struct mc_unary *)n; fputs(mc_punct_op_name(u->op), stdout); dump_expr(u->operand); break; }
        case MCN_POSTFIX: { struct mc_unary *u = (struct mc_unary *)n; dump_expr(u->operand); fputs(mc_punct_op_name(u->op), stdout); break; }
        case MCN_BINARY: {
            struct mc_binary *b = (struct mc_binary *)n;
            fputs("(", stdout); dump_expr(b->l); printf(" %s ", mc_punct_op_name(b->op)); dump_expr(b->r); fputs(")", stdout); break;
        }
        case MCN_ASSIGN: {
            struct mc_assign *a = (struct mc_assign *)n;
            fputs("(", stdout); dump_expr(a->l); printf(" %s ", mc_punct_op_name(a->op)); dump_expr(a->r); fputs(")", stdout); break;
        }
        case MCN_TERNARY: {
            struct mc_ternary *t = (struct mc_ternary *)n;
            fputs("(", stdout); dump_expr(t->cond); fputs(" ? ", stdout); dump_expr(t->a); fputs(" : ", stdout); dump_expr(t->b); fputs(")", stdout); break;
        }
        case MCN_CAST: {
            struct mc_cast *c = (struct mc_cast *)n;
            fputs("(", stdout); dump_type(c->type); fputs(") ", stdout); dump_expr(c->operand); break;
        }
        default: printf("<expr%d>", (int)n->kind); break;
    }
}

static void dump_params(const struct mc_node *pl)
{
    fputs("(", stdout);
    for (const struct mc_node *p = pl; p; p = p->next) {
        if (p != pl) fputs(", ", stdout);
        struct mc_param *pp = (struct mc_param *)p;
        if (pp->type) dump_type(pp->type);
        if (pp->name) printf(" %s%s", pp->name, pp->varargs ? "..." : "");
    }
    fputs(")", stdout);
}

static void dump_stmt_list(const struct mc_node *s, int l);

static void dump_stmt(const struct mc_node *n, int l)
{
    if (!n) return;
    pad(l);
    switch (n->kind) {
        case MCN_BLOCK:
            fputs("{\n", stdout);
            dump_stmt_list(((struct mc_block *)n)->body, l + 1);
            pad(l); fputs("}\n", stdout); break;
        case MCN_VAR_DECL: {
            struct mc_vardecl *v = (struct mc_vardecl *)n;
            fputs("var ", stdout); dump_type(v->type); printf(" %s", v->name);
            if (v->init) { fputs(" = ", stdout); dump_expr(v->init); }
            fputs(";\n", stdout); break;
        }
        case MCN_EXPR_STMT:
            dump_expr(((struct mc_stmtexpr *)n)->expr); fputs(";\n", stdout); break;
        case MCN_IF: {
            struct mc_if *i = (struct mc_if *)n;
            fputs("if (", stdout); dump_expr(i->cond); fputs(")\n", stdout);
            dump_stmt(i->then_body, l);
            if (i->else_body) { pad(l); fputs("else\n", stdout); dump_stmt(i->else_body, l); }
            break;
        }
        case MCN_FOR: {
            struct mc_for *f = (struct mc_for *)n;
            fputs("for (", stdout);
            if (f->init) dump_stmt(f->init, 0); else fputs(";", stdout);
            fputs(" ", stdout); if (f->cond) dump_expr(f->cond);
            fputs("; ", stdout); if (f->step) dump_expr(f->step);
            fputs(")\n", stdout); dump_stmt(f->body, l); break;
        }
        case MCN_WHILE: {
            struct mc_while *w = (struct mc_while *)n;
            fputs("while (", stdout); dump_expr(w->cond); fputs(")\n", stdout); dump_stmt(w->body, l); break;
        }
        case MCN_FOREACH: {
            struct mc_foreach *f = (struct mc_foreach *)n;
            fputs("foreach (", stdout);
            if (f->var && f->var->kind == MCN_VAR_DECL) {
                struct mc_vardecl *v = (struct mc_vardecl *)f->var;
                dump_type(v->type); printf(" %s", v->name);
            } else { dump_stmt(f->var, 0); }
            fputs(" in ", stdout);
            if (f->iter_move) fputs("move ", stdout);
            dump_expr(f->col); fputs(")\n", stdout); dump_stmt(f->body, l); break;
        }
        case MCN_RETURN: {
            struct mc_return *r = (struct mc_return *)n;
            fputs("return", stdout); if (r->value) { fputs(" ", stdout); dump_expr(r->value); } fputs(";\n", stdout); break;
        }
        case MCN_THROW: {
            struct mc_throw *t = (struct mc_throw *)n;
            fputs("throw ", stdout); dump_expr(t->value); fputs(";\n", stdout); break;
        }
        case MCN_CONSTRUCT: {
            struct mc_construct *c = (struct mc_construct *)n;
            fputs("construct ", stdout);
            for (struct mc_node *a = c->args; a; a = a->next) { if (a != c->args) fputs(", ", stdout); dump_expr(a); }
            fputs(";\n", stdout); break;
        }
        case MCN_BREAK:    fputs("break;\n", stdout); break;
        case MCN_CONTINUE: fputs("continue;\n", stdout); break;
        case MCN_SWITCH: {
            struct mc_switch *s = (struct mc_switch *)n;
            fputs("switch (", stdout); dump_expr(s->expr); fputs(") {\n", stdout);
            dump_stmt_list(s->cases, l + 1);
            pad(l); fputs("}\n", stdout); break;
        }
        case MCN_CASE: {
            struct mc_case *c = (struct mc_case *)n;
            c->value ? (fputs("case ", stdout), dump_expr(c->value)) : fputs("default", stdout);
            fputs(":\n", stdout);
            dump_stmt_list(c->body, l + 1);
            break;
        }
        case MCN_TRY: {
            struct mc_try *t = (struct mc_try *)n;
            fputs("try\n", stdout);
            dump_stmt_list(t->body, l);
            if (t->catches) { pad(l); fputs("catches:\n", stdout); dump_stmt_list(t->catches, l); }
            if (t->finally_body) { pad(l); fputs("finally\n", stdout); dump_stmt_list(t->finally_body, l); }
            break;
        }
        case MCN_CATCH: {
            struct mc_catch *c = (struct mc_catch *)n;
            fputs("catch (", stdout); if (c->type) dump_type(c->type); if (c->var) printf(" %s", c->var); fputs(")\n", stdout);
            dump_stmt_list(c->body, l);
            break;
        }
        default: printf("<stmt%d>\n", (int)n->kind); break;
    }
}

static void dump_stmt_list(const struct mc_node *s, int l)
{
    for (const struct mc_node *it = s; it; it = it->next)
        dump_stmt(it, l);
}

void mc_ast_print(const struct mc_node *root, int level)
{
    (void)level;
    for (const struct mc_node *it = root; it; it = it->next) {
        switch (it->kind) {
            case MCN_PACKAGE:  fputs("package ", stdout); dump_path((struct mc_lexpath *)it); fputs(";\n", stdout); break;
            case MCN_LIBRARY:  fputs("library namespace ", stdout); dump_path((struct mc_lexpath *)it); fputs(";\n", stdout); break;
            case MCN_NAMESPACE: fputs("namespace ", stdout); fputs(((struct mc_ident *)it)->name, stdout); fputs(";\n", stdout); break;
            case MCN_IMPORT_SIMPLE: {
                fputs("import ", stdout); dump_path((struct mc_lexpath *)it);
                const char *mem = ((struct mc_lexpath *)it)->member;
                if (mem) printf("::%s", mem);
                fputs(";\n", stdout); break;
            }
            case MCN_IMPORT_NS: fputs("import ", stdout); dump_path((struct mc_lexpath *)it); fputs("::*;\n", stdout); break;
            case MCN_IMPORT_STAR2: fputs("import ", stdout); dump_path((struct mc_lexpath *)it); fputs(".**;\n", stdout); break;
            case MCN_INSTANCE_DECL: {
                struct mc_instance *ins = (struct mc_instance *)it;
                fputs("instance ", stdout);
                if (ins->type) dump_type(ins->type);
                fputs(";\n", stdout);
                break;
            }
            case MCN_ANNOT_DECL: {
                struct mc_annot_decl *a = (struct mc_annot_decl *)it;
                printf("annotation %s\n", a->name);
                if (a->extends) {
                    printf("  extends: ");
                    for (int i = 0; i < a->nextends; i++) printf("%s%s", i ? ", " : "", a->extends[i]);
                    printf("\n");
                }
                break;
            }
            case MCN_CLASS: {
                struct mc_class *c = (struct mc_class *)it;
                const char *kind = "class";
                switch (c->ckind) {
                    case MCK_INTERFACE: kind = "interface"; break;
                    case MCK_ABSTRACT: kind = "abstract"; break;
                    case MCK_ENUM: kind = "enum"; break;
                    default: break;
                }
                printf("%s%s%s %s", c->is_copy ? "copy " : "", access_name(c->access), kind, c->name);
                if (c->parent) printf(" extends %s", c->parent);
                if (c->implements) {
                    fputs(" implements ", stdout);
                    for (const struct mc_node *im = c->implements; im; im = im->next) {
                        if (im != c->implements) fputs(", ", stdout);
                        fputs(((struct mc_ident *)im)->name, stdout);
                    }
                }
                printf(" {\n");
                for (const struct mc_node *m = c->members; m; m = m->next) {
                    struct mc_member *mb = (struct mc_member *)m;
                    switch (m->kind) {
                        case MCN_FIELD:
                            pad(1); printf("  field %s%s", access_name(mb->access), mb->is_final ? "final " : "");
                            if (mb->type) dump_type(mb->type);
                            if (mb->name) printf(" %s", mb->name);
                            if (mb->init) { fputs(" = ", stdout); dump_expr(mb->init); }
                            fputs(";\n", stdout); break;
                        case MCN_METHOD:
                            pad(1); printf("  method %s%s%s", access_name(mb->access), mb->is_final ? "final " : "", mb->is_abstract ? "abstract " : "");
                            if (mb->type) dump_type(mb->type);
                            if (mb->name) printf(" %s", mb->name);
                            dump_params(mb->params);
                            if (mb->body) {
                                printf(" {\n");
                                if (mb->body) dump_stmt_list(mb->body, 2);
                                pad(1); printf("  }\n");
                            } else {
                                fputs(";\n", stdout);
                            }
                            break;
                        case MCN_CONSTRUCTOR:
                            pad(1); fputs("  constructor", stdout); dump_params(mb->params); printf(" {\n");
                            if (mb->body) dump_stmt_list(mb->body, 2);
                            pad(1); printf("  }\n"); break;
                        case MCN_DESTRUCTOR:
                            pad(1); fputs("  destructor() {\n", stdout);
                            if (mb->body) dump_stmt_list(mb->body, 2);
                            pad(1); printf("  }\n"); break;
                        case MCN_TRANSFORM:
                            pad(1); fputs("  transform -> ", stdout); if (mb->type) dump_type(mb->type); printf(" {\n");
                            if (mb->body) dump_stmt_list(mb->body, 2);
                            pad(1); printf("  }\n"); break;
                        case MCN_FROM:
                            pad(1); fputs("  from ", stdout); if (mb->type) dump_type(mb->type);
                            if (mb->from_var) printf(" %s", mb->from_var);
                            printf(" {\n");
                            if (mb->body) dump_stmt_list(mb->body, 2);
                            pad(1); printf("  }\n"); break;
                        case MCN_OVERRIDE: {
                            struct mc_override *o = (struct mc_override *)m;
                            pad(1); printf("  override %s::%s ", o->iface, o->iface_method);
                            if (o->type) dump_type(o->type);
                            if (o->name) printf(" %s", o->name);
                            dump_params(o->params);
                            printf(" {\n");
                            if (o->body) dump_stmt_list(o->body, 2);
                            pad(1); printf("  }\n"); break;
                        }
                        case MCN_ENUM_CONST: {
                            struct mc_enum_const *ec = (struct mc_enum_const *)m;
                            pad(1); printf("  const %s", ec->name);
                            if (ec->value) {
                                fputs(" = ", stdout);
                                for (struct mc_node *v = ec->value; v; v = v->next) {
                                    if (v != ec->value) fputs(", ", stdout);
                                    dump_expr(v);
                                }
                            }
                            fputs(";\n", stdout); break;
                        }
                        default: pad(1); fputs("  <member>\n", stdout); break;
                    }
                }
                fputs("}\n", stdout);
                break;
            }
            case MCN_METHOD:
            case MCN_FIELD:
            case MCN_FROM: {
                struct mc_member *mb = (struct mc_member *)it;
                fputs(it->kind == MCN_METHOD ? "func " : "top-level ", stdout);
                if (mb->type) dump_type(mb->type);
                if (mb->name) printf(" %s", mb->name);
                dump_params(mb->params);
                if (it->kind == MCN_METHOD) {
                    printf(" {\n");
                    if (mb->body) dump_stmt_list(mb->body, 1);
                    pad(0); fputs("}\n", stdout);
                } else {
                    fputs(";\n", stdout);
                }
                break;
            }
            default:
                dump_stmt(it, 0);
                break;
        }
    }
}


/* ---------- 数组块所有权分析（sema / codegen 共用的纯语法分析） ---------- */

/* 在函数体 body 里查找名为 name 的局部变量声明（含嵌套块/循环/try/catch 体） */
static const struct mc_vardecl *find_local_decl(const struct mc_node *body, const char *name);

static const struct mc_vardecl *find_local_decl_list(const struct mc_node *list, const char *name)
{
    for (const struct mc_node *n = list; n; n = n->next) {
        const struct mc_vardecl *d = find_local_decl(n, name);
        if (d) return d;
    }
    return NULL;
}

static const struct mc_vardecl *find_local_decl(const struct mc_node *n, const char *name)
{
    if (!n) return NULL;
    switch (n->kind) {
        case MCN_VAR_DECL: {
            const struct mc_vardecl *v = (const struct mc_vardecl *)n;
            return (v->name && strcmp(v->name, name) == 0) ? v : NULL;
        }
        case MCN_BLOCK: return find_local_decl_list(((const struct mc_block *)n)->body, name);
        case MCN_IF: {
            const struct mc_if *i = (const struct mc_if *)n;
            return find_local_decl(i->then_body, name) ? find_local_decl(i->then_body, name)
                                                      : find_local_decl(i->else_body, name);
        }
        case MCN_WHILE: return find_local_decl(((const struct mc_while *)n)->body, name);
        case MCN_FOR: {
            const struct mc_for *f = (const struct mc_for *)n;
            const struct mc_vardecl *d = find_local_decl(f->init, name);
            return d ? d : find_local_decl(f->body, name);
        }
        case MCN_FOREACH: {
            const struct mc_foreach *f = (const struct mc_foreach *)n;
            const struct mc_vardecl *d = find_local_decl(f->var, name);
            return d ? d : find_local_decl(f->body, name);
        }
        case MCN_SWITCH: return find_local_decl_list(((const struct mc_switch *)n)->cases, name);
        case MCN_CASE: return find_local_decl_list(((const struct mc_case *)n)->body, name);
        case MCN_TRY: {
            const struct mc_try *t = (const struct mc_try *)n;
            const struct mc_vardecl *d = find_local_decl(t->body, name);
            if (d) return d;
            d = find_local_decl_list(t->catches, name);
            return d ? d : find_local_decl(t->finally_body, name);
        }
        default: return NULL;
    }
}

/* 按名字查找被调函数/方法**节点**（顶层函数、类方法、接口实现） */
static int param_count(const struct mc_node *params)
{
    int n = 0;
    for (const struct mc_node *p = params; p; p = p->next) n++;
    return n;
}

static int call_arg_count(const struct mc_node *args)
{
    int n = 0;
    for (const struct mc_node *a = args; a; a = a->next) n++;
    return n;
}

/* 按名字找顶层/成员函数；同名重载按**实参个数**挑（-1 = 不限） */
static const struct mc_node *find_fn_node_n(const struct mc_node *root, const struct mc_node *fn, int argc)
{
    if (!fn || fn->kind != MCN_IDENT) return NULL;
    const char *name = ((const struct mc_ident *)fn)->name;
    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind == MCN_METHOD && strcmp(((const struct mc_member *)n)->name, name) == 0 &&
            (argc < 0 || param_count(((const struct mc_member *)n)->params) == argc))
            return n;
        if (n->kind == MCN_CLASS) {
            for (const struct mc_node *m = ((const struct mc_class *)n)->members; m; m = m->next)
                if ((m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE) &&
                    strcmp(((const struct mc_member *)m)->name, name) == 0 &&
                    (argc < 0 || param_count(((const struct mc_member *)m)->params) == argc))
                    return m;
        }
    }
    return NULL;
}

/* 表达式是否为「本函数新产生的堆运行时数组」（depth 限制调用链递归深度） */
int mc_expr_is_fresh_heap_array(const struct mc_node *root, const struct mc_node *body,
                                const struct mc_node *expr, int depth)
{
    if (!expr || depth <= 0) return 0;
    switch (expr->kind) {
        case MCN_NEW: {
            const struct mc_new *x = (const struct mc_new *)expr;
            const struct mc_type *t = (const struct mc_type *)x->type;
            if (!t || t->tkind != MT_ARRAY) return 0;
            /* 数组字面量 `new T[]{...}`：**堆**分配（长度由元素个数推出），块可由调用方接管
             * 按栈数组处理会让 `foreach (x in makeStrs())` 与字面量实参被判为借用视图 */
            if (x->lit) return 1;
            /* 其余只认非常量长度（堆分配）；定长栈数组的存储在被调用方栈帧里，不能跨函数交出 */
            return t->size && t->size->kind != MCN_INT_LIT;
        }
        case MCN_IDENT: {
            const struct mc_ident *id = (const struct mc_ident *)expr;
            /* body 可能是**语句列表**（`body_returns_all` 递归时传入），按列表查找 */
            const struct mc_vardecl *d = find_local_decl_list(body, id->name);
            if (!d || !d->type || d->type->tkind != MT_ARRAY) return 0;   /* 不是本函数数组局部变量 → 视图 */
            return mc_expr_is_fresh_heap_array(root, body, d->init, depth - 1);
        }
        case MCN_CALL: {
            const struct mc_call *cl = (const struct mc_call *)expr;
            const struct mc_node *fn = find_fn_node_n(root, cl->fn, call_arg_count(cl->args));
            return fn ? mc_fn_returns_owned_array(root, fn) : 0;
        }
        /* 三元：两侧都是「本函数新产生的堆运行时数组」时结果也交出所有权
         * codegen 不清理三元形态的临时代码（只清理 MCN_CALL / MCN_NEW）
         * ⇒ sema 的「临时数组不能直接作数组实参」守卫仍拦住 `use(c ? f() : g())` */
        case MCN_TERNARY: {
            const struct mc_ternary *t = (const struct mc_ternary *)expr;
            return mc_expr_is_fresh_heap_array(root, body, t->a, depth - 1) &&
                   mc_expr_is_fresh_heap_array(root, body, t->b, depth - 1);
        }
        /* `return null;` 视作「调用方可接管的返回」：所有释放点先判空，free(NULL) 安全
         * 于是「失败 null / 成功堆数组」的 API 也归为所有权移交
         * 混合分支判否 ⇒ 成功分支的堆数组在调用方泄漏 */
        case MCN_NULL_LIT: return 1;
        default: return 0;   /* 成员/下标/转换/字面量：视图或不确定 → 保守判否 */
    }
}

/* 函数体所有 return 值是否都满足 pred（至少一个返回值） */
static int body_returns_all(const struct mc_node *root, const struct mc_node *body,
                            int (*pred)(const struct mc_node *root, const struct mc_node *body, const struct mc_node *e, int depth),
                            int *found)
{
    if (!body) return 1;
    for (const struct mc_node *n = body; n; n = n->next) {
        switch (n->kind) {
            case MCN_RETURN: {
                const struct mc_return *r = (const struct mc_return *)n;
                if (!r->value) return 0;
                *found = 1;
                if (!pred(root, body, r->value, 4)) return 0;
                break;
            }
            case MCN_BLOCK: if (!body_returns_all(root, ((const struct mc_block *)n)->body, pred, found)) return 0; break;
            case MCN_IF: {
                const struct mc_if *i = (const struct mc_if *)n;
                if (!body_returns_all(root, i->then_body, pred, found)) return 0;
                if (!body_returns_all(root, i->else_body, pred, found)) return 0;
                break;
            }
            case MCN_WHILE: if (!body_returns_all(root, ((const struct mc_while *)n)->body, pred, found)) return 0; break;
            case MCN_FOR: if (!body_returns_all(root, ((const struct mc_for *)n)->body, pred, found)) return 0; break;
            case MCN_FOREACH: if (!body_returns_all(root, ((const struct mc_foreach *)n)->body, pred, found)) return 0; break;
            case MCN_SWITCH: if (!body_returns_all(root, ((const struct mc_switch *)n)->cases, pred, found)) return 0; break;
            case MCN_CASE: if (!body_returns_all(root, ((const struct mc_case *)n)->body, pred, found)) return 0; break;
            case MCN_TRY: {
                const struct mc_try *t = (const struct mc_try *)n;
                if (!body_returns_all(root, t->body, pred, found)) return 0;
                if (!body_returns_all(root, t->catches, pred, found)) return 0;
                if (!body_returns_all(root, t->finally_body, pred, found)) return 0;
                break;
            }
            default: break;
        }
    }
    return 1;
}

static int pred_fresh_heap(const struct mc_node *root, const struct mc_node *body,
                           const struct mc_node *e, int depth)
{
    return mc_expr_is_fresh_heap_array(root, body, e, depth);
}

/* 是否为「返回定长栈数组」（`new T[字面量]`，或本函数内以该形式初始化的数组局部变量） */
int mc_expr_is_stack_array(const struct mc_node *root, const struct mc_node *body, const struct mc_node *expr);

static int expr_is_stack_array(const struct mc_node *body, const struct mc_node *expr)
{
    if (!expr) return 0;
    if (expr->kind == MCN_NEW) {
        const struct mc_new *x = (const struct mc_new *)expr;
        const struct mc_type *t = (const struct mc_type *)x->type;
        return t && t->tkind == MT_ARRAY && t->size && t->size->kind == MCN_INT_LIT;
    }
    if (expr->kind == MCN_IDENT) {
        /* 同上：body 可能是语句列表 */
        const struct mc_vardecl *d = find_local_decl_list(body, ((const struct mc_ident *)expr)->name);
        if (!d || !d->type || d->type->tkind != MT_ARRAY) return 0;
        return expr_is_stack_array(body, d->init);
    }
    return 0;
}

/* 函数是否「所有 return 都返回堆运行时数组」（跨函数交出块所有权的前提）
 *
 * 分析沿调用链递归（return 里又调用别的函数）；自递归、互相调用、重载同名都会成环。
 * 环上只需保守判否，所以用深度计数截断（编译器单线程，静态计数即可） */
static int g_owned_depth = 0;

int mc_fn_returns_owned_array(const struct mc_node *root, const struct mc_node *fn)
{
    int found = 0;
    const struct mc_member *m = (const struct mc_member *)fn;
    if (!m || (fn->kind != MCN_METHOD && fn->kind != MCN_OVERRIDE)) return 0;
    if (g_owned_depth >= 8) return 0;
    g_owned_depth++;
    int ok = body_returns_all(root, m->body, pred_fresh_heap, &found);
    g_owned_depth--;
    return ok && found;
}

int mc_expr_is_stack_array(const struct mc_node *root, const struct mc_node *body, const struct mc_node *expr)
{
    (void)root;
    return expr_is_stack_array(body, expr);
}
