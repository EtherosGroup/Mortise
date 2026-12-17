/* SPDX-License-Identifier: Apache-2.0 */
/* symbols.c — `--symbols-json`：AST → 声明级符号 JSON（LSP documentSymbol / definition / rename 输入）
 *
 * 约束：
 * - 只解析语法树，不跑 sema：输出「位置 + 结构」，语义诊断由 `--check` 另行提供
 * - 行列统一输出 **0-based**（line 已是 0-based，col 沿用编译器 loc.col 的 0-based 约定），
 *   LSP 端不换算行号
 * - 成员（字段/方法/…）的 `file` 取所属类的 `src_file`（parser 只给顶层节点盖 src_file 章）
 * - `detail` 是给人看的一行签名（类型还原），不与诊断文本逐字一致
 */

#include "symbols.h"
#include "sema.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct sbuf {
    char *d;
    size_t len, cap;
};

static int sb_reserve(struct sbuf *b, size_t extra)
{
    if (b->len + extra + 1 <= b->cap) return 1;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra + 1) cap *= 2;
    char *nd = (char *)realloc(b->d, cap);
    if (!nd) return 0;
    b->d = nd;
    b->cap = cap;
    return 1;
}

static void sb_put(struct sbuf *b, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (!sb_reserve(b, n)) return;
    memcpy(b->d + b->len, s, n);
    b->len += n;
    b->d[b->len] = 0;
}

static void sb_printf(struct sbuf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char tmp[1024];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof tmp) {
        char *big = (char *)malloc((size_t)n + 1);
        if (!big) return;
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        sb_put(b, big);
        free(big);
        return;
    }
    sb_put(b, tmp);
}

/* JSON 字符串（带引号）：转义 " \ 与控制字符；UTF-8 其它字节原样输出 */
static void sb_json_str(struct sbuf *b, const char *s)
{
    sb_put(b, "\"");
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
            case '"': sb_put(b, "\\\""); break;
            case '\\': sb_put(b, "\\\\"); break;
            case '\n': sb_put(b, "\\n"); break;
            case '\r': sb_put(b, "\\r"); break;
            case '\t': sb_put(b, "\\t"); break;
            default:
                if (*p < 0x20) sb_printf(b, "\\u%04x", *p);
                else {
                    char c = (char)*p;
                    if (!sb_reserve(b, 1)) return;
                    b->d[b->len++] = c;
                    b->d[b->len] = 0;
                }
        }
    }
    sb_put(b, "\"");
}

/* 类型 → 可读串（声明签名用；不追求与 sema 的 type_str 逐字一致） */
static void type_text(struct sbuf *b, const struct mc_type *t)
{
    if (!t) { sb_put(b, "void"); return; }
    switch (t->tkind) {
        case MT_PRIMARY:
            sb_put(b, t->name ? t->name : "?");
            if (t->generics && t->generics->params) {
                sb_put(b, "<");
                int first = 1;
                for (const struct mc_node *g = t->generics->params; g; g = g->next) {
                    if (!first) sb_put(b, ", ");
                    first = 0;
                    type_text(b, ((const struct mc_type *)g));
                }
                sb_put(b, ">");
            }
            break;
        case MT_PTR: type_text(b, t->elem); sb_put(b, "*"); break;
        case MT_REF: type_text(b, t->elem); sb_put(b, "&"); break;
        case MT_ARRAY: type_text(b, t->elem); sb_put(b, "[]"); break;
        default: sb_put(b, "?"); break;
    }
}

static void params_text(struct sbuf *b, const struct mc_node *params)
{
    sb_put(b, "(");
    int first = 1;
    for (const struct mc_node *p = params; p; p = p->next) {
        if (p->kind != MCN_PARAM) continue;
        const struct mc_param *pa = (const struct mc_param *)p;
        if (!first) sb_put(b, ", ");
        first = 0;
        if (pa->varargs) sb_put(b, "...");
        type_text(b, pa->type);
        if (pa->name) { sb_put(b, " "); sb_put(b, pa->name); }
    }
    sb_put(b, ")");
}

static unsigned line0(const mc_src_loc *loc) { return loc && loc->line > 0 ? loc->line - 1 : 0; }
static unsigned col0(const mc_src_loc *loc) { return loc ? loc->col : 0; }

/* 符号表构建：files 去重 + symbols 顺序输出 */
struct symctx {
    struct sbuf files;      /* JSON 数组内容（不含方括号） */
    int nfiles;
    const char *file_seen[256];
    struct sbuf symbols;    /* JSON 数组内容（不含方括号） */
    int nsym;
};

static const char *file_of(const struct mc_node *n, const char *fallback)
{
    return (n && n->src_file) ? n->src_file : fallback;
}

static void remember_file(struct symctx *c, const char *file)
{
    if (!file) return;
    for (int i = 0; i < c->nfiles; i++)
        if (strcmp(c->file_seen[i], file) == 0) return;
    if (c->nfiles >= 256) return;
    c->file_seen[c->nfiles++] = file;
    if (c->nfiles > 1) sb_put(&c->files, ",");
    sb_json_str(&c->files, file);
}

/* 追加一条符号；detail 直接给已拼好的文本 */
static void add_symbol(struct symctx *c, const char *name, const char *kind,
                       const char *file, const mc_src_loc *loc,
                       const char *container, const char *detail)
{
    if (!name) return;
    remember_file(c, file);
    if (c->nsym++ > 0) sb_put(&c->symbols, ",");
    sb_put(&c->symbols, "{\"name\":");
    sb_json_str(&c->symbols, name);
    sb_put(&c->symbols, ",\"kind\":");
    sb_json_str(&c->symbols, kind);
    sb_put(&c->symbols, ",\"file\":");
    sb_json_str(&c->symbols, file ? file : "");
    sb_printf(&c->symbols, ",\"line\":%u,\"col\":%u", line0(loc), col0(loc));
    sb_put(&c->symbols, ",\"container\":");
    sb_json_str(&c->symbols, container ? container : "");
    sb_put(&c->symbols, ",\"detail\":");
    sb_json_str(&c->symbols, detail ? detail : "");
    sb_put(&c->symbols, "}");
}

/* implements 项 → 可读类型串（`I` / `I<s32>`；泛型实参取 mc_param 的 type） */
static void implements_text(struct sbuf *b, const struct mc_node *idn)
{
    if (!idn || idn->kind != MCN_IDENT) { sb_put(b, "?"); return; }
    const struct mc_ident *id = (const struct mc_ident *)idn;
    sb_put(b, id->name ? id->name : "?");
    if (id->generics && id->generics->params) {
        sb_put(b, "<");
        int first = 1;
        for (const struct mc_node *g = id->generics->params; g; g = g->next) {
            if (g->kind != MCN_PARAM) continue;
            if (!first) sb_put(b, ", ");
            first = 0;
            const struct mc_param *pa = (const struct mc_param *)g;
            if (pa->type) type_text(b, pa->type);
            else sb_put(b, pa->name ? pa->name : "?");
        }
        sb_put(b, ">");
    }
}

/* 类/接口/枚举符号 + `parent` / `implements` 字段（LSP implementation / type hierarchy 用） */
static void add_class_symbol(struct symctx *c, const struct mc_class *cl, const char *file,
                             const char *kind, const char *detail)
{
    if (!cl || !cl->name) return;
    remember_file(c, file);
    if (c->nsym++ > 0) sb_put(&c->symbols, ",");
    sb_put(&c->symbols, "{\"name\":");
    sb_json_str(&c->symbols, cl->name);
    sb_put(&c->symbols, ",\"kind\":");
    sb_json_str(&c->symbols, kind);
    sb_put(&c->symbols, ",\"file\":");
    sb_json_str(&c->symbols, file ? file : "");
    sb_printf(&c->symbols, ",\"line\":%u,\"col\":%u", line0(&cl->base.loc), col0(&cl->base.loc));
    sb_put(&c->symbols, ",\"container\":\"\"");
    sb_put(&c->symbols, ",\"detail\":");
    sb_json_str(&c->symbols, detail ? detail : "");
    if (cl->parent) {
        sb_put(&c->symbols, ",\"parent\":");
        sb_json_str(&c->symbols, cl->parent);
    }
    if (cl->implements) {
        sb_put(&c->symbols, ",\"implements\":[");
        int first = 1;
        for (const struct mc_node *im = cl->implements; im; im = im->next) {
            if (!first) sb_put(&c->symbols, ",");
            first = 0;
            struct sbuf tmp = {0};
            implements_text(&tmp, im);
            sb_json_str(&c->symbols, tmp.d ? tmp.d : "?");
            free(tmp.d);
        }
        sb_put(&c->symbols, "]");
    }
    if (cl->generics && cl->generics->params) {
        sb_put(&c->symbols, ",\"typeParams\":[");
        int tfirst = 1;
        for (const struct mc_node *gp = cl->generics->params; gp; gp = gp->next) {
            const struct mc_param *pa = (const struct mc_param *)gp;
            if (!pa->name) continue;
            if (!tfirst) sb_put(&c->symbols, ",");
            tfirst = 0;
            sb_json_str(&c->symbols, pa->name);
        }
        sb_put(&c->symbols, "]");
    }
    sb_put(&c->symbols, "}");
}

static const char *class_kind_text(enum mc_class_kind k)
{
    switch (k) {
        case MCK_INTERFACE: return "interface";
        case MCK_ABSTRACT: return "abstractClass";
        case MCK_ENUM: return "enum";
        default: return "class";
    }
}

/* 成员一条：detail 由调用方拼 */
static void add_member(struct symctx *c, const struct mc_member *m, const char *kind,
                       const char *cls_name, const char *file)
{
    char detail[512] = {0};
    if (m->base.kind == MCN_OVERRIDE) {
        const struct mc_override *o = (const struct mc_override *)m;
        snprintf(detail, sizeof detail, "override %s::%s",
                 o->iface ? o->iface : "?", o->iface_method ? o->iface_method : "?");
        add_symbol(c, o->name, kind, file, &o->base.loc, cls_name, detail);
        return;
    }
    if (m->base.kind == MCN_FIELD) {
        struct sbuf tmp = {0};
        type_text(&tmp, m->type);
        snprintf(detail, sizeof detail, "%s", tmp.d ? tmp.d : "");
        free(tmp.d);
    } else if (m->base.kind == MCN_METHOD) {
        struct sbuf tmp = {0};
        type_text(&tmp, m->type);
        struct sbuf sig = {0};
        sb_put(&sig, tmp.d ? tmp.d : "void");
        if (sig.len) sb_put(&sig, " ");
        if (m->name) sb_put(&sig, m->name);
        params_text(&sig, m->params);
        snprintf(detail, sizeof detail, "%s", sig.d ? sig.d : "");
        free(tmp.d);
        free(sig.d);
    } else if (m->base.kind == MCN_CONSTRUCTOR) {
        struct sbuf sig = {0};
        sb_put(&sig, m->name ? m->name : cls_name);
        params_text(&sig, m->params);
        snprintf(detail, sizeof detail, "%s", sig.d ? sig.d : "");
        free(sig.d);
    } else if (m->base.kind == MCN_DESTRUCTOR) {
        snprintf(detail, sizeof detail, "~%s()", cls_name ? cls_name : "");
    } else if (m->base.kind == MCN_TRANSFORM) {
        struct sbuf tmp = {0};
        type_text(&tmp, m->type);
        snprintf(detail, sizeof detail, "transform %s", tmp.d ? tmp.d : "?");
        free(tmp.d);
    } else if (m->base.kind == MCN_FROM) {
        struct sbuf tmp = {0};
        type_text(&tmp, m->type);
        snprintf(detail, sizeof detail, "from %s", tmp.d ? tmp.d : "?");
        free(tmp.d);
    } else if (m->base.kind == MCN_OVERRIDE) {
        const struct mc_override *o = (const struct mc_override *)m;
        snprintf(detail, sizeof detail, "override %s::%s",
                 o->iface ? o->iface : "?", o->iface_method ? o->iface_method : "?");
    } else if (m->base.kind == MCN_ENUM_CONST) {
        const struct mc_enum_const *e = (const struct mc_enum_const *)m;
        snprintf(detail, sizeof detail, "%s%s", e->is_data ? "data " : "", m->name ? m->name : "");
    }
    const char *nm = m->name;
    if (!nm && m->base.kind == MCN_TRANSFORM) nm = "transform";
    if (!nm && m->base.kind == MCN_FROM) nm = "from";
    add_symbol(c, nm, kind, file, &m->base.loc, cls_name, detail);
}

char *mc_symbols_json(const struct mc_node *root)
{
    struct symctx c;
    memset(&c, 0, sizeof c);

    for (const struct mc_node *n = root; n; n = n->next) {
        if (n->kind == MCN_METHOD) {
            const struct mc_member *m = (const struct mc_member *)n;
            const char *file = file_of(n, NULL);
            struct sbuf sig = {0};
            type_text(&sig, m->type);
            sb_put(&sig, " ");
            if (m->name) sb_put(&sig, m->name);
            params_text(&sig, m->params);
            add_symbol(&c, m->name, "function", file, &m->base.loc, "", sig.d ? sig.d : "");
            free(sig.d);
        } else if (n->kind == MCN_CLASS) {
            const struct mc_class *cl = (const struct mc_class *)n;
            const char *file = file_of(n, NULL);
            char detail[512] = {0};
            if (cl->parent)
                snprintf(detail, sizeof detail, "%s %s extends %s", class_kind_text(cl->ckind),
                         cl->name ? cl->name : "?", cl->parent);
            else
                snprintf(detail, sizeof detail, "%s %s", class_kind_text(cl->ckind), cl->name ? cl->name : "?");
            add_class_symbol(&c, cl, file, class_kind_text(cl->ckind), detail);
            for (const struct mc_node *m = cl->members; m; m = m->next) {
                const char *kind = NULL;
                switch (m->kind) {
                    case MCN_FIELD: kind = "field"; break;
                    case MCN_METHOD: kind = "method"; break;
                    case MCN_CONSTRUCTOR: kind = "constructor"; break;
                    case MCN_DESTRUCTOR: kind = "destructor"; break;
                    case MCN_TRANSFORM: kind = "transform"; break;
                    case MCN_FROM: kind = "from"; break;
                    case MCN_OVERRIDE: kind = "override"; break;
                    case MCN_ENUM_CONST: kind = "enumConstant"; break;
                    default: break;
                }
                if (m->kind == MCN_ENUM_CONST) {
                    const struct mc_enum_const *ec = (const struct mc_enum_const *)m;
                    char d[256];
                    snprintf(d, sizeof d, "%s", ec->is_data ? "assoc-data constant" : "value constant");
                    add_symbol(&c, ec->name, "enumConstant", file, &ec->base.loc, cl->name, d);
                } else if (kind) {
                    add_member(&c, (const struct mc_member *)m, kind, cl->name, file);
                }
            }
        } else if (n->kind == MCN_ANNOT_DECL) {
            const struct mc_annot_decl *a = (const struct mc_annot_decl *)n;
            const char *file = file_of(n, NULL);
            add_symbol(&c, a->name, "annotation", file, &n->loc, "", "annotation");
            for (const struct mc_node *p = a->params; p; p = p->next) {
                if (p->kind != MCN_PARAM) continue;
                const struct mc_param *pa = (const struct mc_param *)p;
                struct sbuf tmp = {0};
                type_text(&tmp, pa->type);
                char d[256];
                snprintf(d, sizeof d, "%s %s", tmp.d ? tmp.d : "?", pa->name ? pa->name : "?");
                free(tmp.d);
                add_symbol(&c, pa->name, "annotationParam", file, &pa->base.loc, a->name, d);
            }
        }
    }

    /* 命名空间索引：每个编译单元声明的 `package.namespace` 路径
     * 供 LSP / 外部工具做 import 补全与「这份文件属于哪个命名空间」查询（只解析语法即可得到） */
    struct sbuf nsjson = {0};
    {
        struct { int unit; char pkg[512]; char ns[128]; int lib; const char *file; } units[64];
        int nu = 0;
        for (const struct mc_node *n = root; n; n = n->next) {
            int u = n->unit_id;
            int idx = -1;
            for (int i = 0; i < nu; i++) if (units[i].unit == u) { idx = i; break; }
            if (idx < 0) {
                if (nu >= 64) continue;
                idx = nu++;
                units[idx].unit = u;
                units[idx].pkg[0] = 0;
                units[idx].ns[0] = 0;
                units[idx].lib = 0;
                units[idx].file = n->src_file;
            }
            if (n->kind == MCN_PACKAGE) {
                const struct mc_lexpath *lp = (const struct mc_lexpath *)n;
                size_t off = 0;
                for (int i = 0; i < lp->nsegs && off + 2 < sizeof units[idx].pkg; i++)
                    off += (size_t)snprintf(units[idx].pkg + off, sizeof units[idx].pkg - off,
                                            "%s%s", i ? "." : "", lp->segs[i]);
            } else if (n->kind == MCN_NAMESPACE) {
                const struct mc_ident *id = (const struct mc_ident *)n;
                if (id->name) snprintf(units[idx].ns, sizeof units[idx].ns, "%s", id->name);
            } else if (n->kind == MCN_LIBRARY) {
                const struct mc_lexpath *lp = (const struct mc_lexpath *)n;
                units[idx].lib = 1;
                if (lp->nsegs > 0 && lp->segs[0])
                    snprintf(units[idx].ns, sizeof units[idx].ns, "%s", lp->segs[0]);
            }
        }
        int first = 1;
        for (int i = 0; i < nu; i++) {
            if (!units[i].ns[0]) continue;
            if (!first) sb_put(&nsjson, ",");
            first = 0;
            sb_put(&nsjson, "{\"path\":");
            char path[640];
            snprintf(path, sizeof path, "%s%s%s", units[i].pkg, units[i].pkg[0] ? "." : "", units[i].ns);
            sb_json_str(&nsjson, path);
            sb_put(&nsjson, ",\"library\":");
            sb_put(&nsjson, units[i].lib ? "true" : "false");
            if (units[i].file) {
                sb_put(&nsjson, ",\"file\":");
                sb_json_str(&nsjson, units[i].file);
            }
            sb_put(&nsjson, "}");
        }
    }

    struct sbuf out = {0};
    sb_put(&out, "{\"format\":\"mortise-symbols/1\",\"files\":[");
    if (c.files.d) sb_put(&out, c.files.d);
    sb_put(&out, "],\"namespaces\":[");
    if (nsjson.d) sb_put(&out, nsjson.d);
    sb_put(&out, "],\"symbols\":[");
    if (c.symbols.d) sb_put(&out, c.symbols.d);
    sb_put(&out, "]}\n");
    free(nsjson.d);

    free(c.files.d);
    free(c.symbols.d);
    return out.d;
}

char *mc_refs_json(const struct mc_node *root, const char *doc_file)
{
    (void)root;
    struct sbuf files = {0}, refs = {0};
    const char *seen[512];
    int nseen = 0;
    int nref = 0;
    for (const struct mc_ref *r = mc_sema_refs(); r; r = r->next) {
        if (doc_file && (!r->file || strcmp(r->file, doc_file) != 0)) continue;
        for (int i = 0; i < 2; i++) {
            const char *f = i == 0 ? r->file : r->decl_file;
            if (!f) continue;
            int dup = 0;
            for (int k = 0; k < nseen && !dup; k++)
                if (strcmp(seen[k], f) == 0) dup = 1;
            if (dup || nseen >= 512) continue;
            seen[nseen++] = f;
            if (nseen > 1) sb_put(&files, ",");
            sb_json_str(&files, f);
        }
        if (nref++ > 0) sb_put(&refs, ",");
        sb_put(&refs, "{\"name\":");
        sb_json_str(&refs, r->name);
        sb_put(&refs, ",\"kind\":");
        sb_json_str(&refs, r->kind ? r->kind : "unknown");
        sb_put(&refs, ",\"file\":");
        sb_json_str(&refs, r->file ? r->file : "");
        sb_printf(&refs, ",\"line\":%u,\"col\":%u",
                  r->loc.line > 0 ? r->loc.line - 1 : 0, r->loc.col);
        sb_put(&refs, ",\"declFile\":");
        sb_json_str(&refs, r->decl_file ? r->decl_file : "");
        sb_printf(&refs, ",\"declLine\":%u,\"declCol\":%u",
                  r->decl_loc.line > 0 ? r->decl_loc.line - 1 : 0, r->decl_loc.col);
        if (r->type) {
            sb_put(&refs, ",\"type\":");
            sb_json_str(&refs, r->type);
        }
        sb_put(&refs, "}");
    }
    /* 调用边（LSP call hierarchy）：callee = 声明位置，caller = 所在函数声明，call* = 调用点 */
    struct sbuf calls = {0};
    int ncall = 0;
    for (const struct mc_call_edge *e = mc_sema_call_edges(); e; e = e->next) {
        /* doc-only：只保留「从本文档发出」的调用边（调用层级看当前函数的出边） */
        if (doc_file && (!e->caller_file || strcmp(e->caller_file, doc_file) != 0)) continue;
        if (ncall++ > 0) sb_put(&calls, ",");
        sb_put(&calls, "{\"name\":");
        sb_json_str(&calls, e->callee_name);
        sb_put(&calls, ",\"kind\":");
        sb_json_str(&calls, e->kind ? e->kind : "function");
        sb_put(&calls, ",\"file\":");
        sb_json_str(&calls, e->callee_file ? e->callee_file : "");
        sb_printf(&calls, ",\"line\":%u,\"col\":%u",
                  e->callee_loc.line > 0 ? e->callee_loc.line - 1 : 0, e->callee_loc.col);
        sb_put(&calls, ",\"callerName\":");
        sb_json_str(&calls, e->caller_name ? e->caller_name : "");
        sb_put(&calls, ",\"callerFile\":");
        sb_json_str(&calls, e->caller_file ? e->caller_file : "");
        sb_printf(&calls, ",\"callerLine\":%u,\"callerCol\":%u",
                  e->caller_loc.line > 0 ? e->caller_loc.line - 1 : 0, e->caller_loc.col);
        sb_put(&calls, ",\"callFile\":");
        sb_json_str(&calls, e->caller_file ? e->caller_file : "");
        sb_printf(&calls, ",\"callLine\":%u,\"callCol\":%u",
                  e->call_loc.line > 0 ? e->call_loc.line - 1 : 0, e->call_loc.col);
        sb_put(&calls, "}");
    }
    struct sbuf out = {0};
    sb_put(&out, "{\"format\":\"mortise-refs/1\",\"files\":[");
    if (files.d) sb_put(&out, files.d);
    sb_put(&out, "],\"refs\":[");
    if (refs.d) sb_put(&out, refs.d);
    sb_put(&out, "],\"calls\":[");
    if (calls.d) sb_put(&out, calls.d);
    sb_put(&out, "]}\n");
    free(calls.d);
    free(files.d);
    free(refs.d);
    return out.d;
}

char *mc_tokens_json(const char *const *files, const mc_token *const *toks,
                     const int *counts, int nfiles)
{
    struct sbuf out = {0}, tarr = {0};
    int ntok = 0;
    sb_put(&out, "{\"format\":\"mortise-tokens/1\",\"files\":[");
    for (int i = 0; i < nfiles; i++) {
        if (i) sb_put(&out, ",");
        sb_json_str(&out, files && files[i] ? files[i] : "");
    }
    sb_put(&out, "],\"tokens\":[");
    for (int i = 0; i < nfiles; i++) {
        const mc_token *arr = toks ? toks[i] : NULL;
        int n = counts ? counts[i] : 0;
        for (int k = 0; k < n; k++) {
            const mc_token *t = &arr[k];
            if (t->kind == MTC_EOF) continue;
            if (ntok++ > 0) sb_put(&tarr, ",");
            sb_put(&tarr, "{\"file\":");
            sb_json_str(&tarr, files && files[i] ? files[i] : "");
            sb_printf(&tarr, ",\"line\":%u,\"col\":%u,\"len\":%zu,\"kind\":",
                      t->loc.line > 0 ? t->loc.line - 1 : 0, t->loc.col, t->len);
            sb_json_str(&tarr, mc_token_kind_name(t->kind));
            if (t->kind == MTC_PUNCT) {
                sb_put(&tarr, ",\"op\":");
                sb_json_str(&tarr, mc_punct_op_name(t->op));
            }
            sb_put(&tarr, ",\"text\":");
            sb_json_str(&tarr, t->text ? t->text : "");
            sb_put(&tarr, "}");
        }
    }
    if (tarr.d) sb_put(&out, tarr.d);
    sb_put(&out, "]}\n");
    free(tarr.d);
    return out.d;
}
