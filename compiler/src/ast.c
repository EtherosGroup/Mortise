/* SPDX-License-Identifier: Apache-2.0 */
/* ast.c — AST 打印、泛型替换深拷贝 */
#define _POSIX_C_SOURCE 200809L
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
    if (t->is_readonly) fputs("readonly ", stdout);
    if (t->is_volatile) fputs("volatile ", stdout);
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
            dump_expr(c->fn);
            if (c->type_args && c->type_args->params) {
                fputs("::<", stdout);
                for (struct mc_node *p = c->type_args->params; p; p = p->next) {
                    if (p != c->type_args->params) fputs(", ", stdout);
                    dump_type(((struct mc_param *)p)->type);
                }
                fputs(">", stdout);
            }
            fputs("(", stdout);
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
        case MCN_INLINE_ASM: {
            const struct mc_inline_asm *ia = (const struct mc_inline_asm *)n;
            fputs("asm {", stdout);
            if (ia->text) fputs(ia->text, stdout);
            fputs("}\n", stdout);
            break;
        }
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
                if (c->parent) {
                    printf(" extends %s", c->parent);
                    if (c->parent_generics) {
                        fputc('<', stdout);
                        for (const struct mc_node *g = c->parent_generics->params; g; g = g->next) {
                            if (g != c->parent_generics->params) fputs(", ", stdout);
                            if (g->kind == MCN_PARAM && ((const struct mc_param *)g)->type)
                                dump_type(((const struct mc_param *)g)->type);
                        }
                        fputc('>', stdout);
                    }
                }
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
                            if (mb->is_asm) {
                                printf(" asm {");
                                if (mb->asm_body) fputs(mb->asm_body, stdout);
                                fputs("}\n", stdout);
                                break;
                            }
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
            case MCN_GLOBAL: {
                struct mc_global *g = (struct mc_global *)it;
                if (g->is_extern) fputs("extern ", stdout);
                else if (g->is_export) fputs("export ", stdout);
                fputs("global ", stdout);
                if (g->is_final) fputs("final ", stdout);
                if (g->type) dump_type(g->type);
                if (g->name) printf(" %s", g->name);
                if (g->init) { fputs(" = ", stdout); dump_expr(g->init); }
                fputs(";\n", stdout);
                break;
            }
            case MCN_METHOD:
            case MCN_FIELD:
            case MCN_FROM: {
                struct mc_member *mb = (struct mc_member *)it;
                if (mb->is_extern) fputs("extern ", stdout);
                else if (mb->is_export) fputs("export ", stdout);
                fputs(it->kind == MCN_METHOD ? "func " : "top-level ", stdout);
                if (mb->type) dump_type(mb->type);
                if (mb->name) printf(" %s", mb->name);
                dump_params(mb->params);
                if (it->kind == MCN_METHOD && mb->is_asm) {
                    fputs(" asm {", stdout);
                    if (mb->asm_body) fputs(mb->asm_body, stdout);
                    fputs("}\n", stdout);
                } else if (it->kind == MCN_METHOD && !mb->is_extern) {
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


/* 泛型实参的类型：type 承载（require 约束）或 name 承载（普通实参） */
static const struct mc_type *mc_clone_arg_type(const struct mc_param *pa)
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

/* 深拷贝一个类型，并把类型参数替换为实参（gparams/gargs 可为 NULL） */
struct mc_node *mc_clone_node(const struct mc_node *n,
                                   const struct mc_node *gparams, const struct mc_node *gargs);

struct mc_type *mc_clone_type(const struct mc_type *t,
                                  const struct mc_node *gparams, const struct mc_node *gargs)
{
    if (!t) return NULL;
    if (t->tkind == MT_PRIMARY && gparams) {
        const struct mc_node *p = gparams, *a = gargs;
        for (; p && a; p = p->next, a = a->next) {
            struct mc_param *pp = (struct mc_param *)p;
            if (pp->name && t->name && strcmp(pp->name, t->name) == 0)
                return mc_clone_type(mc_clone_arg_type((struct mc_param *)a), NULL, NULL);
        }
    }
    struct mc_type *nt = (struct mc_type *)calloc(1, sizeof *nt);
    nt->base.kind = MCN_TYPE;
    nt->base.loc = t->base.loc;
    nt->base.src_file = t->base.src_file;
    nt->tkind = t->tkind;
    nt->name = t->name ? strdup(t->name) : NULL;
    nt->ns_qual = t->ns_qual ? strdup(t->ns_qual) : NULL;
    nt->from_external = t->from_external;
    /* 克隆类型保留类身份：泛型方法的返回类型靠它定类，源码名查找会取到同名类的另一个 */
    nt->resolved = t->resolved;
    nt->qual = t->qual ? strdup(t->qual) : NULL;
    nt->is_readonly = t->is_readonly;
    nt->is_volatile = t->is_volatile;
    nt->elem = mc_clone_type(t->elem, gparams, gargs);
    if (t->generics) {
        struct mc_generics *ng = (struct mc_generics *)calloc(1, sizeof *ng);
        ng->base.kind = MCN_TYPE;
        struct mc_node **tail = &ng->params;
        for (const struct mc_node *ga = t->generics->params; ga; ga = ga->next) {
            struct mc_param *gpa = (struct mc_param *)ga;
            struct mc_param *npa = (struct mc_param *)calloc(1, sizeof *npa);
            npa->base.kind = MCN_PARAM;
            npa->name = gpa->name ? strdup(gpa->name) : NULL;
            npa->type = mc_clone_type(gpa->type, gparams, gargs);
            *tail = (struct mc_node *)npa; tail = &npa->base.next;
        }
        nt->generics = ng;
    }
    nt->size = t->size ? mc_clone_node(t->size, gparams, gargs) : NULL;
    return nt;
}

struct mc_node *mc_clone_list(const struct mc_node *n,
                                  const struct mc_node *gparams, const struct mc_node *gargs)
{
    struct mc_node *head = NULL, **tail = &head;
    for (; n; n = n->next) {
        *tail = mc_clone_node(n, gparams, gargs);
        tail = &(*tail)->next;
    }
    return head;
}

struct mc_node *mc_clone_node(const struct mc_node *n,
                                  const struct mc_node *gparams, const struct mc_node *gargs)
{
    if (!n) return NULL;
    switch (n->kind) {
    case MCN_INT_LIT: {
        struct mc_int_lit *s = (struct mc_int_lit *)n, *d = (struct mc_int_lit *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->value = s->value; return (struct mc_node *)d;
    }
    case MCN_FLOAT_LIT: {
        struct mc_float_lit *s = (struct mc_float_lit *)n, *d = (struct mc_float_lit *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->value = s->value; return (struct mc_node *)d;
    }
    case MCN_STRING_LIT: case MCN_CHAR_LIT: {
        struct mc_str_lit *s = (struct mc_str_lit *)n, *d = (struct mc_str_lit *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->text = strdup(s->text); return (struct mc_node *)d;
    }
    case MCN_BOOL_LIT: case MCN_IDENT: {
        struct mc_ident *s = (struct mc_ident *)n, *d = (struct mc_ident *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->name = strdup(s->name);
        d->ns_qual = s->ns_qual ? strdup(s->ns_qual) : NULL;
        d->bare_field = s->bare_field;
        d->resolved_global = s->resolved_global;
        d->iface_resolved = s->iface_resolved;   /* implements 项：保持盖章的基接口身份 */
        /* implements 列表里的泛型实参：泛型类特化时按 gparams/gargs 替换（`class G<T> implements I<T>`） */
        if (s->generics) {
            d->generics = (struct mc_generics *)calloc(1, sizeof *d->generics);
            struct mc_node **tp = &d->generics->params;
            for (const struct mc_node *q = s->generics->params; q; q = q->next) {
                if (q->kind != MCN_PARAM) continue;
                struct mc_param *np = (struct mc_param *)calloc(1, sizeof *np);
                np->base.kind = MCN_PARAM;
                np->name = ((struct mc_param *)q)->name ? strdup(((struct mc_param *)q)->name) : NULL;
                np->type = mc_clone_type(((struct mc_param *)q)->type, gparams, gargs);
                *tp = (struct mc_node *)np;
                tp = &np->base.next;
            }
        }
        return (struct mc_node *)d;
    }
    case MCN_NULL_LIT: case MCN_THIS: case MCN_SUPER:
    case MCN_BREAK: case MCN_CONTINUE: {
        struct mc_node *d = (struct mc_node *)calloc(1, sizeof *d);
        d->kind = n->kind; d->loc = n->loc; d->src_file = n->src_file; d->unit_id = n->unit_id; return d;
    }
    case MCN_PARAM: {
        struct mc_param *s = (struct mc_param *)n, *d = (struct mc_param *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->name = s->name ? strdup(s->name) : NULL;
        d->type = mc_clone_type(s->type, gparams, gargs);
        d->varargs = s->varargs;
        d->is_final = s->is_final;
        return (struct mc_node *)d;
    }
    case MCN_VAR_DECL: {
        struct mc_vardecl *s = (struct mc_vardecl *)n, *d = (struct mc_vardecl *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->name = strdup(s->name); d->is_final = s->is_final; d->name_loc = s->name_loc;
        d->type = mc_clone_type(s->type, gparams, gargs);
        d->init = mc_clone_node(s->init, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_IF: {
        struct mc_if *s = (struct mc_if *)n, *d = (struct mc_if *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->cond = mc_clone_node(s->cond, gparams, gargs);
        d->then_body = mc_clone_list(s->then_body, gparams, gargs);
        d->else_body = mc_clone_list(s->else_body, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_FOR: {
        struct mc_for *s = (struct mc_for *)n, *d = (struct mc_for *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->init = mc_clone_node(s->init, gparams, gargs);
        d->cond = mc_clone_node(s->cond, gparams, gargs);
        d->step = mc_clone_node(s->step, gparams, gargs);
        d->body = mc_clone_list(s->body, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_WHILE: {
        struct mc_while *s = (struct mc_while *)n, *d = (struct mc_while *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->cond = mc_clone_node(s->cond, gparams, gargs);
        d->body = mc_clone_list(s->body, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_FOREACH: {
        struct mc_foreach *s = (struct mc_foreach *)n, *d = (struct mc_foreach *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->iter_move = s->iter_move;
        d->var = mc_clone_node(s->var, gparams, gargs);
        d->col = mc_clone_node(s->col, gparams, gargs);
        d->body = mc_clone_list(s->body, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_SWITCH: {
        struct mc_switch *s = (struct mc_switch *)n, *d = (struct mc_switch *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->expr = mc_clone_node(s->expr, gparams, gargs);
        d->cases = mc_clone_list(s->cases, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_CASE: {
        struct mc_case *s = (struct mc_case *)n, *d = (struct mc_case *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->value = mc_clone_node(s->value, gparams, gargs);
        d->body = mc_clone_list(s->body, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_RETURN: {
        struct mc_return *s = (struct mc_return *)n, *d = (struct mc_return *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->value = mc_clone_node(s->value, gparams, gargs);
        /* `value2` 也克隆：iteration 的双返回值若不特化，
         * 特化类的 `__iteration` 会退化成单返回值 ⇒ foreach 按容量遍历（8 而非 3） */
        if (s->value2) d->value2 = mc_clone_node(s->value2, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_THROW: {
        struct mc_throw *s = (struct mc_throw *)n, *d = (struct mc_throw *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->value = mc_clone_node(s->value, gparams, gargs);
        d->resolved_ctor = s->resolved_ctor;   /* throw C; 的构造器符号按它选 */
        return (struct mc_node *)d;
    }
    case MCN_CONSTRUCT: {
        struct mc_construct *s = (struct mc_construct *)n, *d = (struct mc_construct *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->args = mc_clone_list(s->args, gparams, gargs);
        d->resolved_ctor = s->resolved_ctor;   /* from 体内 construct 的构造器符号 */
        return (struct mc_node *)d;
    }
    case MCN_TRY: {
        struct mc_try *s = (struct mc_try *)n, *d = (struct mc_try *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->body = mc_clone_list(s->body, gparams, gargs);
        d->catches = mc_clone_list(s->catches, gparams, gargs);
        d->finally_body = mc_clone_list(s->finally_body, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_CATCH: {
        struct mc_catch *s = (struct mc_catch *)n, *d = (struct mc_catch *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->var = s->var ? strdup(s->var) : NULL;
        d->type = mc_clone_type(s->type, gparams, gargs);
        d->body = mc_clone_list(s->body, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_EXPR_STMT: {
        struct mc_stmtexpr *s = (struct mc_stmtexpr *)n, *d = (struct mc_stmtexpr *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->expr = mc_clone_node(s->expr, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_BLOCK: {
        struct mc_block *s = (struct mc_block *)n, *d = (struct mc_block *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->body = mc_clone_list(s->body, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_INLINE_ASM: {
        struct mc_inline_asm *s = (struct mc_inline_asm *)n, *d = (struct mc_inline_asm *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->text = s->text ? strdup(s->text) : NULL;
        d->body_line = s->body_line;
        return (struct mc_node *)d;
    }
    case MCN_ASSIGN: {
        struct mc_assign *s = (struct mc_assign *)n, *d = (struct mc_assign *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->op = s->op;
        d->l = mc_clone_node(s->l, gparams, gargs);
        d->r = mc_clone_node(s->r, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_BINARY: {
        struct mc_binary *s = (struct mc_binary *)n, *d = (struct mc_binary *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->op = s->op;
        d->l = mc_clone_node(s->l, gparams, gargs);
        d->r = mc_clone_node(s->r, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_UNARY: case MCN_POSTFIX: {
        struct mc_unary *s = (struct mc_unary *)n, *d = (struct mc_unary *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->op = s->op;
        d->operand = mc_clone_node(s->operand, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_CALL: {
        struct mc_call *s = (struct mc_call *)n, *d = (struct mc_call *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->fn = mc_clone_node(s->fn, gparams, gargs);
        d->args = mc_clone_list(s->args, gparams, gargs);
        /* 显式类型实参按同一替换环境克隆：模板体里的 `g::<T>(x)` 实例化后必须是具体类型
         * （类型实参不参与替换时，实例体里残留 `T` 会被当成未知类型） */
        if (s->type_args) {
            struct mc_generics *tg = (struct mc_generics *)calloc(1, sizeof *tg);
            tg->base.kind = MCN_TYPE;
            tg->base.loc = s->type_args->base.loc;
            struct mc_node **tail = &tg->params;
            for (const struct mc_node *q = s->type_args->params; q; q = q->next) {
                if (q->kind != MCN_PARAM) continue;
                struct mc_param *np = (struct mc_param *)calloc(1, sizeof *np);
                np->base.kind = MCN_PARAM;
                np->base.loc = q->loc;
                np->name = ((const struct mc_param *)q)->name
                         ? strdup(((const struct mc_param *)q)->name) : NULL;
                np->type = mc_clone_type(((const struct mc_param *)q)->type, gparams, gargs);
                *tail = (struct mc_node *)np;
                tail = &np->base.next;
            }
            d->type_args = tg;
        }
        /* sema 盖章的两个字段一起克隆：
         *
         *  - `resolved_decl`：顶层函数/类被解析到的声明。丢掉它以后 codegen 只能回退到
         *    **源码名**（`sym2 = rc && rc->symname ? rc->symname : direct2`），而发射符号名是
         *    限定名（`demo$t$helper`），于是**泛型类方法里调用任何顶层函数都会
         *    `elf assemble failed: undefined symbol 'helper'`** —— 含 stdlib 的
         *    `printlnInt` / `strings::length` 等，泛型类因此无法调用标准库
         *  - `iter_elem`：`foreach (T x in coll)` 归一出的一次 `__iteration()` 的元素类型
         *    丢掉后特化类里的 foreach 取不到元素类型（按名字反查类对泛型不可靠） */
        d->resolved_decl = s->resolved_decl;
        d->iter_elem = s->iter_elem;
        /* 重载解析结果指向**声明**成员，正是槽键/发射符号需要的；
         * 丢掉后特化类方法体里的重载调用会回退按名选（可能选错重载） */
        d->resolved_member = s->resolved_member;
        d->resolved_owner = s->resolved_owner;
        return (struct mc_node *)d;
    }
    case MCN_MEMBER: case MCN_NS_MEMBER: {
        struct mc_memberx *s = (struct mc_memberx *)n, *d = (struct mc_memberx *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id; d->name = strdup(s->name);
        d->name_loc = s->name_loc;
        d->obj = mc_clone_node(s->obj, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_INDEX: {
        struct mc_index *s = (struct mc_index *)n, *d = (struct mc_index *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->obj = mc_clone_node(s->obj, gparams, gargs);
        d->idx = mc_clone_node(s->idx, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_NEW: {
        struct mc_new *s = (struct mc_new *)n, *d = (struct mc_new *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        /* `new T` 的 type 是 **mc_type**（不是表达式节点）：用 mc_clone_type 做类型参数替换
         * mc_clone_node 会走 default 分支（且不做替换）→ 特化类里 `new Pair<T, s32>` 的
         * 类型变成空/NULL，`new` 找不到类而静默返回 0（运行期崩溃） */
        d->type = (struct mc_node *)mc_clone_type((const struct mc_type *)s->type, gparams, gargs);
        d->args = mc_clone_list(s->args, gparams, gargs);
        d->elems = s->elems ? mc_clone_list(s->elems, gparams, gargs) : NULL;
        d->lit = s->lit;
        d->resolved_ctor = s->resolved_ctor;   /* 构造器符号按它选 */
        return (struct mc_node *)d;
    }
    case MCN_TERNARY: {
        struct mc_ternary *s = (struct mc_ternary *)n, *d = (struct mc_ternary *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->cond = mc_clone_node(s->cond, gparams, gargs);
        d->a = mc_clone_node(s->a, gparams, gargs);
        d->b = mc_clone_node(s->b, gparams, gargs);
        return (struct mc_node *)d;
    }
    case MCN_CAST: {
        struct mc_cast *s = (struct mc_cast *)n, *d = (struct mc_cast *)calloc(1, sizeof *d);
        d->base.kind = n->kind; d->base.loc = n->loc; d->base.src_file = n->src_file; d->base.unit_id = n->unit_id;
        d->type = mc_clone_type(s->type, gparams, gargs);
        d->operand = mc_clone_node(s->operand, gparams, gargs);
        return (struct mc_node *)d;
    }
    default:
        return NULL;
    }
}

/* ---------- 泛型实例名 mangle（sema 的类实例上下文 / codegen 的特化类共用） ----------
 * 规则与发射符号一致：叶子类用类身份（symname），泛型类用源码名，
 * 同一单元里存在同名泛型类时泛型类也改用类身份；数组/指针/引用加 A/P/R 前缀 */

/* 同一编译单元里是否有**同名**泛型类（不同 namespace / package） */
static int ast_generic_name_shared(const struct mc_node *root, const char *name)
{
    int n = 0;
    if (!root || !name) return 0;
    for (const struct mc_node *x = root; x && n < 2; x = x->next) {
        const struct mc_class *c;
        if (x->kind != MCN_CLASS) continue;
        c = (const struct mc_class *)x;
        if (c->generics && c->name && strcmp(c->name, name) == 0) n++;
    }
    return n > 1;
}

/* 泛型实参的类型：type 承载（require 约束）或 name 承载（普通实参）
 * 后者放在调用方的栈槽里，嵌套 mangle 不会互相覆盖 */
static const struct mc_type *ast_mangle_arg_type(const struct mc_param *pa, struct mc_type *tmp)
{
    if (pa->type) return pa->type;
    memset(tmp, 0, sizeof *tmp);
    tmp->base.kind = MCN_TYPE;
    tmp->tkind = MT_PRIMARY;
    tmp->name = pa->name;
    return tmp;
}

void mc_ast_mangle_ident_into(const struct mc_node *root, const struct mc_type *t, char *buf, int n)
{
    if (!t) { snprintf(buf, (size_t)n, "void"); return; }
    if (t->tkind == MT_PRIMARY) {
        const char *base;
        /* 库里**已预编译**的实例：sema 把 resolved 指到该实例类，其符号名已含实参
         * 直接用符号名 —— 应用侧同名本地泛型类会把「源码名 + 实参」键占掉 */
        if (t->generics && t->resolved && t->resolved->base.is_external &&
            !t->resolved->generics && t->resolved->symname) {
            snprintf(buf, (size_t)n, "%s", t->resolved->symname);
            return;
        }
        /* 外部**泛型基声明**（库导出了类型参数表，如跨库泛型接口）：实例键用「限定符号名 + 实参」 */
        if (t->generics && t->resolved && t->resolved->base.is_external &&
            t->resolved->generics && t->resolved->symname) {
            snprintf(buf, (size_t)n, "%s", t->resolved->symname);
            for (const struct mc_node *a = t->generics->params; a; a = a->next) {
                struct mc_type tmp;
                char arg[256];
                mc_ast_mangle_ident_into(root, ast_mangle_arg_type((const struct mc_param *)a, &tmp),
                                         arg, (int)sizeof arg);
                strncat(buf, "$", (size_t)n - strlen(buf) - 1);
                strncat(buf, arg, (size_t)n - strlen(buf) - 1);
            }
            return;
        }
        if (!t->generics && t->resolved && t->resolved->symname)
            base = t->resolved->symname;              /* 叶子类：类身份 */
        else if (t->generics && t->resolved && t->resolved->generics && t->resolved->symname &&
                 ast_generic_name_shared(root, t->resolved->name))
            base = t->resolved->symname;              /* 同名泛型类：实例名带类身份 */
        else
            base = t->name ? t->name : "?";
        snprintf(buf, (size_t)n, "%s", base);
        if (t->generics) {
            for (const struct mc_node *a = t->generics->params; a; a = a->next) {
                struct mc_type tmp;
                char arg[256];
                mc_ast_mangle_ident_into(root, ast_mangle_arg_type((const struct mc_param *)a, &tmp),
                                         arg, (int)sizeof arg);
                strncat(buf, "$", (size_t)n - strlen(buf) - 1);
                strncat(buf, arg, (size_t)n - strlen(buf) - 1);
            }
        }
    } else {
        char inner[256];
        mc_ast_mangle_ident_into(root, t->elem, inner, (int)sizeof inner);
        const char *pfx = t->tkind == MT_ARRAY ? "A" : (t->tkind == MT_PTR ? "P" : "R");
        snprintf(buf, (size_t)n, "%s", pfx);
        strncat(buf, inner, (size_t)n - strlen(buf) - 1);
    }
}

/* 泛型类实例名：基名 + $实参（基名由调用方给：源码名或限定符号名） */
char *mc_ast_class_inst_name(const struct mc_node *root, const char *base, const struct mc_node *gargs)
{
    char buf[512];
    snprintf(buf, sizeof buf, "%s", base ? base : "?");
    for (const struct mc_node *a = gargs; a; a = a->next) {
        struct mc_type tmp;
        char arg[256];
        mc_ast_mangle_ident_into(root, ast_mangle_arg_type((const struct mc_param *)a, &tmp),
                                 arg, (int)sizeof arg);
        strncat(buf, "$", sizeof buf - strlen(buf) - 1);
        strncat(buf, arg, sizeof buf - strlen(buf) - 1);
    }
    return strdup(buf);
}

/* 泛型类的实例深拷贝：类型参数替换为实参
 *  - 方法上的 generics **保留**（泛型方法模板不参与发射；实例由 sema 挂在成员链上）
 *  - base.src_file 不复制：发射端点沿用宿主类的文件（与既有特化行为一致）
 *  - base.unit_id / decl_file / decl_pkg / decl_ns 复制：成员可见性按声明单元判定 */
struct mc_class *mc_clone_class_inst(const struct mc_node *root, const struct mc_class *c,
                                     const struct mc_node *gargs)
{
    if (!c) return NULL;
    struct mc_class *nc = (struct mc_class *)calloc(1, sizeof *nc);
    if (!nc) return NULL;
    nc->base.kind = MCN_CLASS;
    nc->base.loc = c->base.loc;
    nc->base.unit_id = c->base.unit_id;
    nc->access = c->access;
    nc->ckind = c->ckind;
    nc->is_copy = c->is_copy;
    nc->is_final = c->is_final;
    nc->base.is_external = c->base.is_external;
    nc->name = mc_ast_class_inst_name(root, c->name, gargs);
    nc->symname = mc_ast_class_inst_name(root, c->symname ? c->symname : c->name, gargs);
    /* 同名泛型类：实例名改用类身份（与 mangle 的实例键一致） */
    if (c->name && ast_generic_name_shared(root, c->name) && nc->symname) {
        free(nc->name);
        nc->name = strdup(nc->symname);
    }
    nc->origin_symname = c->symname ? c->symname : c->name;
    /* 实例化来源（声明类 + 实参）：sema 的类实例上下文与 codegen 的特化类按它配对，
     * 不依赖名字 mangle 的细节 */
    nc->inst_of = (struct mc_class *)c;
    nc->inst_args = (struct mc_node *)gargs;
    nc->decl_pkg = c->decl_pkg;
    nc->decl_ns = c->decl_ns;
    nc->decl_file = c->decl_file;
    nc->attr_align = c->attr_align;
    nc->attr_align_loc = c->attr_align_loc;
    nc->ext_align = c->ext_align;
    nc->parent = c->parent ? strdup(c->parent) : NULL;
    nc->parent_ns = c->parent_ns ? strdup(c->parent_ns) : NULL;
    /* 父类实参随本类实参替换（`Child<T> extends Base<T>` 的特化为 `Base<s32>`） */
    if (c->parent_generics) {
        struct mc_generics *ng = (struct mc_generics *)calloc(1, sizeof *ng);
        if (ng) {
            ng->base.kind = MCN_TYPE;
            struct mc_node **tail = &ng->params;
            for (const struct mc_node *q = c->parent_generics->params; q; q = q->next) {
                const struct mc_param *qp = (const struct mc_param *)q;
                struct mc_param *np = (struct mc_param *)calloc(1, sizeof *np);
                if (!np) break;
                np->base.kind = MCN_PARAM;
                np->name = qp->name ? strdup(qp->name) : NULL;
                np->type = mc_clone_type(qp->type, c->generics ? c->generics->params : NULL, gargs);
                *tail = (struct mc_node *)np;
                tail = &np->base.next;
            }
            nc->parent_generics = ng;
        }
    }
    nc->parent_resolved = c->parent_resolved;
    nc->parent_view = NULL;
    nc->parent_ambiguous = c->parent_ambiguous;
    const struct mc_node *gparams = c->generics ? c->generics->params : NULL;
    nc->implements = mc_clone_list(c->implements, gparams, gargs);
    struct mc_node **tail = &nc->members;
    for (const struct mc_node *m = c->members; m; m = m->next) {
        if (m->kind == MCN_FIELD) {
            struct mc_member *s = (struct mc_member *)m, *d = (struct mc_member *)calloc(1, sizeof *d);
            if (!d) break;
            d->base.kind = MCN_FIELD;
            d->base.loc = s->base.loc;
            d->base.unit_id = s->base.unit_id;
            d->access = s->access;
            d->is_final = s->is_final;
            d->attr_align = s->attr_align;
            d->attr_align_loc = s->attr_align_loc;
            d->name = s->name ? strdup(s->name) : NULL;
            d->type = mc_clone_type(s->type, gparams, gargs);
            d->init = s->init ? mc_clone_node(s->init, gparams, gargs) : NULL;
            *tail = (struct mc_node *)d; tail = &d->base.next;
        } else if (m->kind == MCN_METHOD) {
            struct mc_member *s = (struct mc_member *)m, *d = (struct mc_member *)calloc(1, sizeof *d);
            if (!d) break;
            d->base.kind = MCN_METHOD;
            d->base.loc = s->base.loc;
            d->base.unit_id = s->base.unit_id;
            d->access = s->access;
            d->is_final = s->is_final;
            d->is_abstract = s->is_abstract;
            d->abstract_explicit = s->abstract_explicit;
            d->uses_volatile = s->uses_volatile;
            d->is_asm = s->is_asm;
            d->asm_body = s->asm_body ? strdup(s->asm_body) : NULL;
            d->is_builtin_asm = s->is_builtin_asm;
            d->name = s->name ? strdup(s->name) : NULL;
            d->attr_section_name = s->attr_section_name ? strdup(s->attr_section_name) : NULL;
            /* 签名是**声明签名**（含类型参数名）：符号/槽键与调用点按声明成员算出的值一致 */
            d->sig_text = s->sig_text ? strdup(s->sig_text) : NULL;
            /* 泛型方法模板原样保留：发射循环按 generics 跳过，实例另在成员链里 */
            d->generics = s->generics;
            d->type = mc_clone_type(s->type, gparams, gargs);
            d->params = mc_clone_list(s->params, gparams, gargs);
            d->body = mc_clone_list(s->body, gparams, gargs);
            *tail = (struct mc_node *)d; tail = &d->base.next;
        } else if (m->kind == MCN_CONSTRUCTOR || m->kind == MCN_DESTRUCTOR) {
            struct mc_member *s = (struct mc_member *)m, *d = (struct mc_member *)calloc(1, sizeof *d);
            if (!d) break;
            d->base.kind = m->kind;
            d->base.loc = s->base.loc;
            d->base.unit_id = s->base.unit_id;
            d->access = s->access;
            d->name = s->name ? strdup(s->name) : NULL;
            d->sig_text = s->sig_text ? strdup(s->sig_text) : NULL;
            d->uses_volatile = s->uses_volatile;
            d->params = mc_clone_list(s->params, gparams, gargs);
            d->body = mc_clone_list(s->body, gparams, gargs);
            *tail = (struct mc_node *)d; tail = &d->base.next;
        } else if (m->kind == MCN_ITERATION) {
            struct mc_member *s = (struct mc_member *)m, *d = (struct mc_member *)calloc(1, sizeof *d);
            if (!d) break;
            d->base.kind = MCN_ITERATION;
            d->base.loc = s->base.loc;
            d->base.unit_id = s->base.unit_id;
            d->access = s->access;
            d->iter_override = s->iter_override;
            d->uses_volatile = s->uses_volatile;
            d->type = mc_clone_type(s->type, gparams, gargs);
            d->body = mc_clone_list(s->body, gparams, gargs);
            *tail = (struct mc_node *)d; tail = &d->base.next;
        } else if (m->kind == MCN_FROM || m->kind == MCN_TRANSFORM) {
            struct mc_member *s = (struct mc_member *)m, *d = (struct mc_member *)calloc(1, sizeof *d);
            if (!d) break;
            d->base.kind = m->kind;
            d->base.loc = s->base.loc;
            d->base.unit_id = s->base.unit_id;
            d->access = s->access;
            d->name = s->name ? strdup(s->name) : NULL;
            d->sig_text = s->sig_text ? strdup(s->sig_text) : NULL;
            d->uses_volatile = s->uses_volatile;
            d->type = mc_clone_type(s->type, gparams, gargs);
            d->params = mc_clone_list(s->params, gparams, gargs);
            d->body = mc_clone_list(s->body, gparams, gargs);
            d->from_var = s->from_var ? strdup(s->from_var) : NULL;
            *tail = (struct mc_node *)d; tail = &d->base.next;
        } else if (m->kind == MCN_OVERRIDE) {
            struct mc_override *s = (struct mc_override *)m, *d = (struct mc_override *)calloc(1, sizeof *d);
            if (!d) break;
            d->base.kind = MCN_OVERRIDE;
            d->base.loc = s->base.loc;
            d->base.unit_id = s->base.unit_id;
            d->iface = s->iface ? strdup(s->iface) : NULL;
            d->iface_ns = s->iface_ns ? strdup(s->iface_ns) : NULL;
            d->iface_method = s->iface_method ? strdup(s->iface_method) : NULL;
            d->sig_text = s->sig_text ? strdup(s->sig_text) : NULL;
            d->uses_volatile = s->uses_volatile;
            d->type = mc_clone_type(s->type, gparams, gargs);
            d->name = s->name ? strdup(s->name) : NULL;
            d->params = mc_clone_list(s->params, gparams, gargs);
            d->body = mc_clone_list(s->body, gparams, gargs);
            *tail = (struct mc_node *)d; tail = &d->base.next;
        }
    }
    return nc;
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
            for (const struct mc_node *m = ((const struct mc_class *)n)->members; m; m = m->next) {
                if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE) continue;
                /* MCN_OVERRIDE 是独立结构体（mc_override），不能按 mc_member 读取 */
                const char *mn = (m->kind == MCN_OVERRIDE)
                                 ? ((const struct mc_override *)m)->name
                                 : ((const struct mc_member *)m)->name;
                const struct mc_node *mp = (m->kind == MCN_OVERRIDE)
                                           ? ((const struct mc_override *)m)->params
                                           : ((const struct mc_member *)m)->params;
                if (mn && strcmp(mn, name) == 0 &&
                    (argc < 0 || param_count(mp) == argc))
                    return m;
            }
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
