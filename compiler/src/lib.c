/* SPDX-License-Identifier: Apache-2.0 */
/* lib.c — `.lib` 消费侧实现（规范 15.4 阶段 2）
 *   1) 从 ELF 里取出 `.mortise` 段（阶段 1 的文本行格式）
 *   2) 逐行解析成**外部声明** AST 节点（函数 / 类 / 字段 / 方法 / 构造器 / 析构 / transform / from / 枚举常量）
 *
 * 节点的用途：
 *   - sema：注册进全局符号表 → `import <pkg>.<ns>::m;` 与限定名 `<ns>::m` 无需库源码即可解析，
 *           签名（返回/形参类型）按元数据校验
 *   - codegen：`find_mc_class`/`find_class` 找到它们 → `new 库里的类` 用元数据的分配大小与
 *           **导出虚表符号**初始化对象、方法按元数据槽位间接分派、构造函数按 `<sym>_ctor` 调用
 *
 * 与规范 15.4.5 对应的口径：签名（含类型）与类型布局都来自元数据，故跨库调用仍做编译期类型检查
 * 尚未覆盖：成员级访问修饰符、元数据里的 implements 清单、
 * 注解表 / 泛型实例表 / syscall 表（阶段 3） */
#define _POSIX_C_SOURCE 200809L
#include "lib.h"

#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

/* `impl` 行的暂存项：解析完整段后再解析成接口类指针
 * 接口类可能写在类之后，也可能在**另一个库**里（后者等全部库加载完，见 mc_lib_link_parents） */
struct impl_pending { char *cls; char *iface; struct impl_pending *next; };

/* ABI 3 元数据行 `ext` / `exp` 的保留项（消费侧解析并保留；当前不参与类型检查） */
struct mc_lib_sym {
    char *kind;              /* fn / var */
    char *sym;
    char *name;              /* exp 行的对外名（ext 行 NULL） */
    struct mc_lib_sym *next;
};

/* ---------- 已加载的库 ---------- */
struct mc_lib {
    char *file;              /* 命令行给出的文件名 */
    char *path;              /* 元数据 `path` 行的规范路径（<package>.<namespace>） */
    struct mc_node *decls;   /* 本库的外部声明链 */
    struct mc_node *decls_tail;  /* 链尾（解析期间边解析边追加，见 parse_metadata） */
    char **deps;             /* 依赖清单（`dep` 行，不含 `runtime`）：供调用方**传递加载** */
    int  ndeps;
    struct impl_pending *pending_impls;  /* 本库内解析不到的 impl（接口在依赖库里），待全库加载后补 */
    int direct;         /* 本次编译**直接**使用（--lib / 自动发现）；依赖递归加载的为 0 */
    int bounds_check;   /* `.mortise` 的 `cgopt bounds-check`（构建该库时的码生选项） */
    char *enum_init;    /* `eninit` 行：库内枚举关联数据单例的初始化函数符号（可空） */
    struct mc_lib_sym *exts;   /* `ext` 行：单元引用的外部符号 */
    struct mc_lib_sym *exps;   /* `exp` 行：对外符号 */
    struct mc_lib *next;
};

static struct mc_lib *g_libs = NULL;
static struct mc_lib *g_libs_tail = NULL;

int mc_lib_loaded(void) { return g_libs != NULL; }

int mc_lib_count(void)
{
    int n = 0;
    for (struct mc_lib *l = g_libs; l; l = l->next) n++;
    return n;
}

struct mc_node *mc_lib_decls_of(int i)
{
    for (struct mc_lib *l = g_libs; l; l = l->next, i--)
        if (i == 0) return l->decls;
    return NULL;
}

const char *mc_lib_enum_init_sym(int i)
{
    for (struct mc_lib *l = g_libs; l; l = l->next, i--)
        if (i == 0) return l->enum_init;
    return NULL;
}

const char *mc_lib_path_of(int i)
{
    for (struct mc_lib *l = g_libs; l; l = l->next, i--)
        if (i == 0) return l->path;
    return NULL;
}


/* 该库构建时的码生选项（P2：用于消费侧一致性校验） */
int mc_lib_bounds_check(int i)
{
    struct mc_lib *l = g_libs;
    for (int k = 0; l && k < i; k++) l = l->next;
    return l ? l->bounds_check : 0;
}

/* 该库对应的文件路径（错误消息用） */
const char *mc_lib_file_of(int i)
{
    struct mc_lib *l = g_libs;
    for (int k = 0; l && k < i; k++) l = l->next;
    return l ? l->file : "?";
}

int mc_lib_ndeps(int i)
{
    for (struct mc_lib *l = g_libs; l; l = l->next, i--)
        if (i == 0) return l->ndeps;
    return 0;
}

const char *mc_lib_dep_of(int i, int k)
{
    for (struct mc_lib *l = g_libs; l; l = l->next, i--)
        if (i == 0) return (k >= 0 && k < l->ndeps) ? l->deps[k] : NULL;
    return NULL;
}

void mc_lib_mark_direct(int i)
{
    for (struct mc_lib *l = g_libs; l; l = l->next, i--)
        if (i == 0) { l->direct = 1; return; }
}

int mc_lib_is_direct(int i)
{
    for (struct mc_lib *l = g_libs; l; l = l->next, i--)
        if (i == 0) return l->direct;
    return 0;
}


/* ---------- ELF 读取（只取 `.mortise` 段的字节） ---------- */
static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const unsigned char *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

/* 取出名为 `.mortise` 的节内容（malloc + NUL 结尾），*outlen 为节字节数
 * 节内容是**多条 .asciz**（NUL 分隔）：用节长度解析，不用 strlen */
static char *read_mortise_section(const unsigned char *f, size_t n, size_t *outlen,
                                  char *errbuf, size_t errlen)
{
    if (n < 64 || memcmp(f, "\x7f""ELF", 4) != 0) {
        snprintf(errbuf, errlen, "not an ELF file");
        return NULL;
    }
    if (f[4] != 2 || f[5] != 1) {   /* ELFCLASS64 / ELFDATA2LSB */
        snprintf(errbuf, errlen, "unsupported ELF class/endianness (need ELF64 little-endian)");
        return NULL;
    }
    /* 只有 ET_REL（.o）与 ET_DYN（--shared 库）才是库形态
     * **链接产物（ET_EXEC）会继承库对象的 `.mortise` 段** ⇒ 不能按「有没有元数据段」判定：
     * 那样目录索引会把可执行文件当成库候选（实测：ld 出来的 app.elf 被 --deps-json 报成库）
     * 显式 `--lib <可执行文件>` 同样在这里得到诊断 */
    unsigned e_type = (unsigned)rd16(f + 16);
    if (e_type != 1 && e_type != 3) {
        snprintf(errbuf, errlen,
                 "not a relocatable object or shared library (ELF type %u; a linked executable "
                 "and other ELF types cannot be used as a library)", e_type);
        return NULL;
    }
    uint64_t shoff = rd64(f + 40);
    uint16_t shentsize = rd16(f + 58);
    uint16_t shnum = rd16(f + 60);
    uint16_t shstrndx = rd16(f + 62);
    /* 边界检查用「减法」形式：`shoff + shentsize*shnum` 这类求和会**整数回绕**，
     * 恶意/损坏的 `.o` 能让检查通过并读越界（外部输入，按不可信数据对待） */
    if (shoff == 0 || shnum == 0 || shentsize < 64 ||
        shoff > n || (uint64_t)shentsize * shnum > n - shoff) {
        snprintf(errbuf, errlen, "bad section header table");
        return NULL;
    }
    const unsigned char *shstr = NULL;
    uint64_t shstr_sz = 0;
    if (shstrndx < shnum) {
        const unsigned char *s = f + shoff + (uint64_t)shentsize * shstrndx;
        uint64_t off = rd64(s + 24), sz = rd64(s + 32);
        if (off <= n && sz <= n - off) { shstr = f + off; shstr_sz = sz; }
    }
    if (!shstr || shstr_sz == 0) { snprintf(errbuf, errlen, "missing section name string table"); return NULL; }
    for (uint16_t i = 0; i < shnum; i++) {
        const unsigned char *s = f + shoff + (uint64_t)shentsize * i;
        uint32_t nameoff = rd32(s + 0);
        uint64_t off = rd64(s + 24), sz = rd64(s + 32);
        if (off > n || sz > n - off) continue;
        /* 节名偏移必须落在节名字符串表内，且表内必须有终止 NUL（缺 NUL 时下面的 strcmp 读越界） */
        if ((uint64_t)nameoff >= shstr_sz) continue;
        const char *nm = (const char *)(shstr + nameoff);
        if (memchr(nm, '\0', (size_t)(shstr_sz - nameoff)) == NULL) continue;
        if (strcmp(nm, ".mortise") != 0) continue;
        char *buf = (char *)malloc((size_t)sz + 1);
        if (!buf) { snprintf(errbuf, errlen, "out of memory"); return NULL; }
        memcpy(buf, f + off, (size_t)sz);
        buf[sz] = '\0';
        if (outlen) *outlen = (size_t)sz;
        return buf;
    }
    snprintf(errbuf, errlen, "no .mortise metadata section (was this file produced by `mortisec --obj`?)");
    return NULL;
}

/* ---------- AST 构造辅助 ---------- */
static struct mc_type *mk_type(enum mc_type_kind k, const char *name, struct mc_type *elem)
{
    struct mc_type *t = (struct mc_type *)calloc(1, sizeof *t);
    t->base.kind = MCN_TYPE;
    t->tkind = k;
    t->name = name ? strdup(name) : NULL;
    t->elem = elem;
    t->from_external = 1;
    return t;
}

/* 元数据类型编码（反解 meta_type_into）：`s32` / `Counter` / `char[]` / `T*` / `T&` / `T[]*`
 * 编码顺序是「基础名在前，后缀由内到外」，故顺序扫描后缀逐层包裹 */
static struct mc_type *parse_type(const char *s)
{
    if (!s || strcmp(s, "-") == 0) return NULL;
    int ro = 0, vol = 0;
    for (;;) {
        if (strncmp(s, "readonly:", 9) == 0) { ro = 1; s += 9; }
        else if (strncmp(s, "volatile:", 9) == 0) { vol = 1; s += 9; }
        else break;
    }
    char base[256];
    size_t bi = 0;
    const char *p = s;
    while (*p && *p != '[' && *p != '*' && *p != '&' && bi + 1 < sizeof base) base[bi++] = *p++;
    base[bi] = '\0';
    struct mc_type *t = mk_type(MT_PRIMARY, base, NULL);
    while (*p) {
        if (p[0] == '[' && p[1] == ']') { t = mk_type(MT_ARRAY, NULL, t); p += 2; }
        else if (*p == '*') { t = mk_type(MT_PTR, NULL, t); p++; }
        else if (*p == '&') { t = mk_type(MT_REF, NULL, t); p++; }
        else p++;   /* 未知后缀：跳过（保守，不静默改变类型） */
    }
    if (ro) t->is_readonly = 1;
    if (vol) t->is_volatile = 1;
    return t;
}

static enum mc_access parse_access(const char *s)
{
    if (!s) return MA_NONE;
    if (strcmp(s, "public") == 0) return MA_PUBLIC;
    if (strcmp(s, "private") == 0) return MA_PRIVATE;
    if (strcmp(s, "self") == 0) return MA_SELF;
    return MA_NONE;   /* "package" / "-"：同 package 可见 */
}

static struct mc_param *mk_param(struct mc_type *t)
{
    struct mc_param *p = (struct mc_param *)calloc(1, sizeof *p);
    p->base.kind = MCN_PARAM;
    p->type = t;
    p->name = NULL;
    return p;
}

static struct mc_member *mk_member(enum mc_node_kind k)
{
    struct mc_member *m = (struct mc_member *)calloc(1, sizeof *m);
    m->base.kind = k;
    m->base.is_external = 1;
    m->ext_slot = -1;
    return m;
}

static void append_node(struct mc_node **head, struct mc_node **tail, struct mc_node *n)
{
    if (!*head) *head = n; else (*tail)->next = n;
    *tail = n;
}

/* ---------- 元数据解析 ---------- */
static char *next_tok(char **p)
{
    while (**p == ' ' || **p == '\t') (*p)++;
    if (!**p) return NULL;
    char *s = *p;
    while (**p && **p != ' ' && **p != '\t') (*p)++;
    if (**p) { **p = '\0'; (*p)++; }
    return s;
}

static struct mc_class *find_ext_class(struct mc_lib *l, const char *sym)
{
    if (!sym) return NULL;
    for (struct mc_node *n = l->decls; n; n = n->next)
        if (n->kind == MCN_CLASS && ((struct mc_class *)n)->symname &&
            strcmp(((struct mc_class *)n)->symname, sym) == 0)
            return (struct mc_class *)n;
    return NULL;
}

/* 按**源码名**找本库的类（元数据 `cls` 的 parent 记的是源码名） */
static struct mc_class *find_ext_class_by_name(struct mc_lib *l, const char *name)
{
    if (!name) return NULL;
    for (struct mc_node *n = l->decls; n; n = n->next)
        if (n->kind == MCN_CLASS && ((struct mc_class *)n)->name &&
            strcmp(((struct mc_class *)n)->name, name) == 0)
            return (struct mc_class *)n;
    return NULL;
}

/* 元数据整数解析（槽号 / 槽数 / 字段偏移大小）：非数字、有残留字符、超范围 → -1
 * 元数据是不可信输入，上限挡住天文数字导致的码生循环 */
static int parse_num(const char *s, int allow_neg, int max, int *out)
{
    if (!s || !*s) return -1;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!end || *end) return -1;          /* 有非数字残留 */
    if (v < 0) {
        if (!allow_neg || v < -1) return -1;   /* 只允许 -1（= 非虚方法，没有槽位） */
    } else if (v > max) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

/* 外部声明里的**类型**：把同库中的类按源码名解析并盖章（`mc_type.resolved`）
 * 导入方的 `class_type_name`（码生）/`type_compatible`（sema）因此按**类身份**走，
 * 两个 namespace 里的同名类不会混淆 */
static void stamp_ext_type(struct mc_lib *l, struct mc_type *t)
{
    if (!t) return;
    if (t->tkind == MT_PRIMARY) {
        if (t->name && !t->resolved) t->resolved = find_ext_class_by_name(l, t->name);
        if (t->generics)
            for (struct mc_node *g = t->generics->params; g; g = g->next)
                stamp_ext_type(l, ((struct mc_param *)g)->type);
    } else {
        stamp_ext_type(l, t->elem);
    }
}

static void stamp_ext_member(struct mc_lib *l, const struct mc_node *m)
{
    if (m->kind == MCN_FIELD || m->kind == MCN_METHOD || m->kind == MCN_CONSTRUCTOR ||
        m->kind == MCN_DESTRUCTOR || m->kind == MCN_TRANSFORM || m->kind == MCN_FROM) {
        const struct mc_member *mm = (const struct mc_member *)m;
        stamp_ext_type(l, mm->type);
        for (const struct mc_node *p = mm->params; p; p = p->next)
            stamp_ext_type(l, ((struct mc_param *)p)->type);
    }
}

/* 签名键长度上限（设计 §1.1/§5）：元数据行本身的上限是 1024 字节，签名键再单独收紧 ——
 * 它会被拼进发射符号与虚表槽键（下游按数百字节的缓冲拼接），过长一律拒绝加载 */
#define EXT_SIG_MAX 512

/* 校验签名键文本：`$0`（无参）或 `$` + 逐形参类型键，只含符号安全字符（字母/数字/_/$）
 * 返回 0 = 合法，1 = 畸形，2 = 超长
 * 元数据是不可信输入：畸形键会让外部成员的符号/槽键与源码侧算出的键对不上
 * （链接期缺符号，或虚分派进错实现），加载期拒绝 */
static int ext_sig_check(const char *sig)
{
    if (!sig || sig[0] != '$') return 1;
    size_t n = strlen(sig);
    if (n < 2) return 1;                     /* 只有 '$'：没有类型键 */
    if (n > EXT_SIG_MAX) return 2;
    for (size_t i = 1; i < n; i++) {
        unsigned char c = (unsigned char)sig[i];
        int safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_' || c == '$';
        if (!safe) return 1;
    }
    /* '$0' 是「无参」的专用写法，不与其它类型键混用（`$0$s32` 说明发射侧不自洽）
     * 其余类型键非空（`$` / `$$` 没有类型键） */
    const char *p = sig + 1;
    int nseg = 0;
    for (;;) {
        const char *q = strchr(p, '$');
        size_t sl = q ? (size_t)(q - p) : strlen(p);
        if (sl == 0) return 1;
        if (sl == 1 && p[0] == '0') {
            if (nseg != 0 || q) return 1;
            break;
        }
        nseg++;
        if (!q) break;
        p = q + 1;
    }
    return 0;
}

/* 解析一段 `.mortise` 文本（NUL 分隔的行）
 * **边解析边挂到 `l->decls`**：`fld`/`mth`/`vtb`/`enumc` 行只带类符号名，
 * 需要回查**已经解析过的**类；解析完再赋值时 `l->decls` 在解析期间恒为 NULL，
 * 合法元数据会被误判成 "orphan 'fld' line"
 * 成功返回 0；元数据破损时返回 -1 并把原因写入 errbuf（`l->decls` 的中间产物由调用方丢弃） */
static int parse_metadata(struct mc_lib *l, const char *buf, size_t len,
                          char *errbuf, size_t errlen)
{
    struct mc_class *cur_cls = NULL;
    struct mc_node *last_sub = NULL;      /* 最近一个会带 `param` 行的成员（函数/方法/构造/from） */
    int seen_header = 0;
    /* `impl` 行先记下来，**解析完整段之后**再解析成接口类指针：接口类可能写在类之后 */
    struct impl_pending *pendings = NULL;

    const char *p = buf;
    const char *end = buf + len;
    while (p < end && *p) {
        char line[1024];
        size_t n = strlen(p);
        if (n >= sizeof line) {   /* 外部元数据：超长行必须报错，不能静默截断后继续解析 */
            snprintf(errbuf, errlen, "metadata line too long (%zu bytes)", n);
            return -1;
        }
        memcpy(line, p, n);
        line[n] = '\0';
        p += strlen(p) + 1;

        char *q = line;
        char *cmd = next_tok(&q);
        if (!cmd) continue;

        if (strcmp(cmd, "MORTISE") == 0) {
            char *abi = next_tok(&q), *arch = next_tok(&q), *endian = next_tok(&q);
            seen_header = 1;
            if (!abi || strcmp(abi, "5") != 0) {
                snprintf(errbuf, errlen, "unsupported metadata ABI version ('%s', this compiler speaks 5)",
                         abi ? abi : "?");
                return -1;
            }
            /* 规范 15.4.3：头记录 ABI 版本 / 目标架构 / 端序；三项都要写全且与本编译器一致 ——
             * 缺字段或目标不符一律拒绝（会把别的目标的库当本目标用）
             * 多余字段同样拒绝：头格式变了就升 ABI 版本
             * 只接受 ABI 2：方法/构造器的发射符号与虚表槽键都带签名，ABI 1 库无法链接 */
            if (!arch || !endian) {
                snprintf(errbuf, errlen, "malformed MORTISE header (need 'MORTISE <abi> <arch> <endian>')");
                return -1;
            }
            if (strcmp(arch, "x86_64") != 0) {
                snprintf(errbuf, errlen, "library targets '%s', this compiler targets x86_64", arch);
                return -1;
            }
            if (strcmp(endian, "little") != 0) {
                snprintf(errbuf, errlen, "library is '%s'-endian, this compiler targets little-endian", endian);
                return -1;
            }
            if (next_tok(&q)) {
                snprintf(errbuf, errlen, "malformed MORTISE header (unexpected extra field)");
                return -1;
            }
        } else if (strcmp(cmd, "eninit") == 0) {
            char *sym = next_tok(&q);
            if (!sym) { snprintf(errbuf, errlen, "malformed 'eninit' line"); return -1; }
            l->enum_init = strdup(sym);
        } else if (strcmp(cmd, "cgopt") == 0) {
            /* 构建该库时的**码生选项**（P2）；未知选项静默忽略：元数据是向后兼容的
             * 文本格式（新编译器写入、旧读取器跳过），与未知行同一规则 */
            char *o;
            while ((o = next_tok(&q)) != NULL)
                if (strcmp(o, "bounds-check") == 0) l->bounds_check = 1;
        } else if (strcmp(cmd, "path") == 0) {
            /* 立刻登记：`path` 行在所有 fn/cls 行之前，节点的 `src_file` 要用它做可见性诊断的
             * 「声明方文件」—— 用库规范路径，不用命令行给的 .o 路径（诊断与调用形式无关） */
            char *v = next_tok(&q);
            l->path = (v && strcmp(v, "-") != 0) ? strdup(v) : NULL;
        } else if (strcmp(cmd, "unit") == 0 || strcmp(cmd, "dep") == 0) {
            /* unit：源文件名（诊断用）；dep：依赖清单 —— 记下**除 runtime 以外**的规范路径，
             * 调用方（main.c）据此把本库依赖的库也读进来（规范 15.4.2 的传递解析） */
            if (strcmp(cmd, "dep") == 0) {
                char *d = next_tok(&q);
                if (d && strcmp(d, "runtime") != 0) {
                    l->deps = (char **)realloc(l->deps, sizeof(char *) * (size_t)(l->ndeps + 1));
                    l->deps[l->ndeps++] = strdup(d);
                }
            }
        } else if (strcmp(cmd, "fn") == 0 || strcmp(cmd, "asmfn") == 0) {
            int is_asm_builtin = cmd[0] == 'a';
            char *sym = next_tok(&q), *vis = next_tok(&q), *pkg = next_tok(&q);
            char *ns = next_tok(&q), *name = next_tok(&q), *ret = next_tok(&q);
            char *npar = next_tok(&q);
            (void)npar;
            if (!sym || !name || !ns) {
                snprintf(errbuf, errlen, "malformed '%s' line", is_asm_builtin ? "asmfn" : "fn");
                return -1;
            }
            struct mc_member *m = mk_member(MCN_METHOD);
            m->name = strdup(name);
            m->symname = strdup(sym);
            m->decl_pkg = (pkg && strcmp(pkg, "-") != 0) ? strdup(pkg) : NULL;
            m->decl_ns = strdup(ns);
            m->access = parse_access(vis);
            m->type = parse_type(ret);
            m->is_abstract = 0;
            m->is_builtin_asm = is_asm_builtin;
            m->base.src_file = l->path ? l->path : l->file;
            append_node(&l->decls, &l->decls_tail, (struct mc_node *)m);
            last_sub = (struct mc_node *)m;
            cur_cls = NULL;
        } else if (strcmp(cmd, "var") == 0) {
            /* var <sym> <vis> <pkg> <ns> <name> <type> <size> <align> <section> <readonly> */
            char *sym = next_tok(&q), *vis = next_tok(&q), *pkg = next_tok(&q);
            char *ns = next_tok(&q), *name = next_tok(&q), *ty = next_tok(&q);
            char *sz = next_tok(&q), *al = next_tok(&q), *sec = next_tok(&q), *ro = next_tok(&q);
            if (!sym || !vis || !pkg || !ns || !name || !ty || !sz || !al || !sec || !ro) {
                snprintf(errbuf, errlen, "malformed 'var' line");
                return -1;
            }
            if (sec[0] != '.' || sec[1] == '\0' || strlen(sec) > 127) {
                snprintf(errbuf, errlen, "malformed 'var' line (section must be a '.'-prefixed name)");
                return -1;
            }
            for (const char *sc = sec + 1; *sc; sc++) {
                unsigned char ch = (unsigned char)*sc;
                if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                      (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '$' || ch == '-')) {
                    snprintf(errbuf, errlen, "malformed 'var' line (invalid section name '%s')", sec);
                    return -1;
                }
            }
            int size_v = 0, align_v = 0, ro_v = 0;
            if (parse_num(sz, 0, 1 << 24, &size_v) != 0 ||
                parse_num(al, 0, 65536, &align_v) != 0 ||
                parse_num(ro, 0, 1, &ro_v) != 0) {
                snprintf(errbuf, errlen, "implausible 'var' line layout '%s'/'%s'/'%s'", sz, al, ro);
                return -1;
            }
            struct mc_type *vt = parse_type(ty);
            if (!vt) { snprintf(errbuf, errlen, "malformed 'var' line type '%s'", ty); return -1; }
            struct mc_global *g = (struct mc_global *)calloc(1, sizeof *g);
            if (!g) { snprintf(errbuf, errlen, "out of memory"); return -1; }
            g->base.kind = MCN_GLOBAL;
            g->base.is_external = 1;
            g->base.src_file = l->path ? l->path : l->file;
            g->name = strdup(name);
            g->symname = strdup(sym);
            g->decl_pkg = (strcmp(pkg, "-") != 0) ? strdup(pkg) : NULL;
            g->decl_ns = strdup(ns);
            g->access = parse_access(vis);
            g->type = vt;
            g->is_readonly = ro_v ? 1 : (vt->is_readonly ? 1 : 0);
            if (g->is_readonly) vt->is_readonly = 1;
            g->size = size_v;
            g->align = align_v;
            g->section = strcmp(sec, ".rodata") == 0 ? 2 : (strcmp(sec, ".bss") == 0 ? 1 : 0);
            if (g->section == 2) {
                if (strcmp(sec, ".rodata") != 0) g->attr_section = strdup(sec);
            } else if (g->section == 1) {
                if (strcmp(sec, ".bss") != 0) g->attr_section = strdup(sec);
            } else if (strcmp(sec, ".data") != 0) {
                g->attr_section = strdup(sec);
            }
            append_node(&l->decls, &l->decls_tail, (struct mc_node *)g);
            last_sub = NULL;
            cur_cls = NULL;
        } else if (strcmp(cmd, "ext") == 0) {
            char *kind = next_tok(&q), *sym = next_tok(&q);
            if (!kind || !sym || (strcmp(kind, "fn") != 0 && strcmp(kind, "var") != 0)) {
                snprintf(errbuf, errlen, "malformed 'ext' line");
                return -1;
            }
            struct mc_lib_sym *e = (struct mc_lib_sym *)calloc(1, sizeof *e);
            if (!e) { snprintf(errbuf, errlen, "out of memory"); return -1; }
            e->kind = strdup(kind); e->sym = strdup(sym); e->name = NULL;
            struct mc_lib_sym **pp = &l->exts;
            while (*pp) pp = &(*pp)->next;
            *pp = e;
        } else if (strcmp(cmd, "exp") == 0) {
            char *kind = next_tok(&q), *sym = next_tok(&q), *name = next_tok(&q);
            if (!kind || !sym || !name || (strcmp(kind, "fn") != 0 && strcmp(kind, "var") != 0)) {
                snprintf(errbuf, errlen, "malformed 'exp' line");
                return -1;
            }
            struct mc_lib_sym *e = (struct mc_lib_sym *)calloc(1, sizeof *e);
            if (!e) { snprintf(errbuf, errlen, "out of memory"); return -1; }
            e->kind = strdup(kind); e->sym = strdup(sym); e->name = strdup(name);
            struct mc_lib_sym **pp = &l->exps;
            while (*pp) pp = &(*pp)->next;
            *pp = e;
        } else if (strcmp(cmd, "ann") == 0) {
            /* 注解声明（规范 15.1/15.4.4）：注册成外部 SYM_ANNOT，使 `import <pkg>.<ns>::Name` 可用 */
            char *vis = next_tok(&q), *pkg = next_tok(&q), *ns = next_tok(&q), *name = next_tok(&q);
            (void)next_tok(&q);                    /* 参数个数：由 aparam 行体现 */
            if (!name || !ns) { snprintf(errbuf, errlen, "malformed 'ann' line"); return -1; }
            struct mc_annot_decl *ad = (struct mc_annot_decl *)calloc(1, sizeof *ad);
            ad->base.kind = MCN_ANNOT_DECL;
            ad->base.is_external = 1;
            ad->base.src_file = l->path ? l->path : l->file;
            ad->name = strdup(name);
            ad->decl_pkg = (pkg && strcmp(pkg, "-") != 0) ? strdup(pkg) : NULL;
            ad->decl_ns = strdup(ns);
            ad->access = parse_access(vis);
            append_node(&l->decls, &l->decls_tail, (struct mc_node *)ad);
            last_sub = (struct mc_node *)ad;
            cur_cls = NULL;
        } else if (strcmp(cmd, "aext") == 0) {
            /* 父注解链（规范 15.1.1）：只带名字，与源码里的 `extends A, B` 一致 */
            char *pn = next_tok(&q);
            if (!last_sub || last_sub->kind != MCN_ANNOT_DECL) {
                snprintf(errbuf, errlen, "orphan 'aext' (no preceding 'ann')");
                return -1;
            }
            struct mc_annot_decl *ad = (struct mc_annot_decl *)last_sub;
            if (pn && ad->nextends < 32) {
                ad->extends = (char **)realloc(ad->extends, sizeof(char *) * (size_t)(ad->nextends + 1));
                ad->extends[ad->nextends++] = strdup(pn);
            }
        } else if (strcmp(cmd, "aparam") == 0) {
            char *pn = next_tok(&q), *pt = next_tok(&q), *pd = next_tok(&q);
            if (!last_sub || last_sub->kind != MCN_ANNOT_DECL) {
                snprintf(errbuf, errlen, "orphan 'aparam' (no preceding 'ann')");
                return -1;
            }
            struct mc_annot_decl *ad = (struct mc_annot_decl *)last_sub;
            /* 注解参数与**形参**同构（sema 的 annot_param 按 mc_param 读），不能建成 mc_field */
            struct mc_param *f = (struct mc_param *)calloc(1, sizeof *f);
            f->base.kind = MCN_PARAM;
            f->base.is_external = 1;
            f->name = pn ? strdup(pn) : NULL;
            f->type = pt ? parse_type(pt) : NULL;
            if (pd && strcmp(pd, "1") == 0) {
                /* 只带「有默认值」这一事实：用户注解不展开取值，使用点只需判断省略是否合法
                 * 占位成一个整型字面量节点（类型检查不会读到它的值） */
                struct mc_int_lit *ph = (struct mc_int_lit *)calloc(1, sizeof *ph);
                ph->base.kind = MCN_INT_LIT;
                ph->value = 0;
                f->default_value = (struct mc_node *)ph;
            }
            if (ad->params) {
                struct mc_node *t = ad->params;
                while (t->next) t = t->next;
                t->next = (struct mc_node *)f;
            } else {
                ad->params = (struct mc_node *)f;
            }
        } else if (strcmp(cmd, "cls") == 0) {
            char *sym = next_tok(&q), *kind = next_tok(&q), *vis = next_tok(&q), *pkg = next_tok(&q);
            char *ns = next_tok(&q), *name = next_tok(&q), *alloc = next_tok(&q), *fsize = next_tok(&q);
            char *copy = next_tok(&q), *dtor = next_tok(&q), *parent = next_tok(&q);
            (void)next_tok(&q); (void)next_tok(&q);   /* nfield / nmeth：由 fld/mth 行体现 */
            if (!sym || !kind || !name || !ns) { snprintf(errbuf, errlen, "malformed 'cls' line"); return -1; }
            struct mc_class *c = (struct mc_class *)calloc(1, sizeof *c);
            c->base.kind = MCN_CLASS;
            c->base.is_external = 1;
            c->base.src_file = l->path ? l->path : l->file;
            c->name = strdup(name);
            c->symname = strdup(sym);
            c->decl_pkg = (pkg && strcmp(pkg, "-") != 0) ? strdup(pkg) : NULL;
            c->decl_ns = strdup(ns);
            c->access = parse_access(vis);
            c->ckind = strcmp(kind, "interface") == 0 ? MCK_INTERFACE :
                       strcmp(kind, "abstract") == 0 ? MCK_ABSTRACT :
                       strcmp(kind, "enum") == 0 ? MCK_ENUM : MCK_CLASS;
            /* 布局字段与 `fld`/`mth`/`vtb` 一样按**不可信输入**校验：负/天文数字会让码生
             * 分配负字节或写出越界（实测 alloc -8 让 `__alloc` 返回 0 字节块 → 生成程序 SIGSEGV） */
            int alloc_sz = 0, fields_sz = 0, copy_flag = 0, dtor_flag = 0;
            if (parse_num(alloc, 0, 1 << 20, &alloc_sz) != 0 ||
                parse_num(fsize, 0, 1 << 20, &fields_sz) != 0 ||
                parse_num(copy, 0, 1, &copy_flag) != 0 ||
                parse_num(dtor, 0, 1, &dtor_flag) != 0) {
                snprintf(errbuf, errlen, "implausible class layout '%s'/'%s' in 'cls' line",
                         alloc ? alloc : "-", fsize ? fsize : "-");
                return -1;
            }
            c->is_copy = copy_flag;
            c->parent = (parent && strcmp(parent, "-") != 0) ? strdup(parent) : NULL;
            c->ext_alloc_size = alloc_sz;
            c->ext_fields_size = fields_sz;
            c->ext_has_dtor = dtor_flag;
            append_node(&l->decls, &l->decls_tail, (struct mc_node *)c);
            cur_cls = c;
            last_sub = NULL;
            if (c->ext_has_dtor) {
                /* 合成一个析构占位成员：class_has_dtor / 作用域释放路径据此调用 `<sym>_dtor` */
                struct mc_member *d = mk_member(MCN_DESTRUCTOR);
                d->name = strdup("~");
                d->symname = strdup(sym);
                d->base.is_external = 1;
                d->base.src_file = l->path ? l->path : l->file;
                d->ext_is_dtor = 1;
                c->members = (struct mc_node *)d;
            }
        } else if (strcmp(cmd, "calign") == 0) {
            /* calign <cls> <align>：类对齐（#align 与自然对齐取大；缺省 = 8）
             * 只发射 != 8 的类，旧元数据没有该行时按 8 处理 */
            char *csym = next_tok(&q), *al = next_tok(&q);
            struct mc_class *c = (cur_cls && csym && cur_cls->symname &&
                                  strcmp(cur_cls->symname, csym) == 0) ? cur_cls : find_ext_class(l, csym);
            if (!c || !al) { snprintf(errbuf, errlen, "orphan 'calign' line"); return -1; }
            int av = 0;
            if (parse_num(al, 1, 65536, &av) != 0 || (av & (av - 1)) != 0) {
                snprintf(errbuf, errlen, "implausible class alignment '%s' in 'calign' line", al);
                return -1;
            }
            c->ext_align = av;
            last_sub = NULL;
        } else if (strcmp(cmd, "gparams") == 0) {
            /* 泛型接口参数表：`gparams <sym> <T1> <T2> ...`
             * 只记录名字（类型参数无边界时消费侧只需按名替换）—— 让 `I<s32>` 能在消费侧特化 */
            char *sym = next_tok(&q);
            if (!sym) { snprintf(errbuf, errlen, "malformed 'gparams' line"); return -1; }
            struct mc_class *gc = NULL;
            for (struct mc_node *d = l->decls; d; d = d->next) {
                if (d->kind != MCN_CLASS) continue;
                struct mc_class *cc = (struct mc_class *)d;
                if (cc->symname && strcmp(cc->symname, sym) == 0) { gc = cc; break; }
            }
            if (!gc) { snprintf(errbuf, errlen, "orphan 'gparams' (no matching 'cls')"); return -1; }
            struct mc_generics *g = (struct mc_generics *)calloc(1, sizeof *g);
            g->base.kind = MCN_TYPE;
            struct mc_node **gtail = &g->params;
            for (;;) {
                char *tn = next_tok(&q);
                if (!tn) break;
                struct mc_param *gp = (struct mc_param *)calloc(1, sizeof *gp);
                gp->base.kind = MCN_PARAM;
                gp->name = strdup(tn);
                *gtail = (struct mc_node *)gp;
                gtail = &gp->base.next;
            }
            gc->generics = g;
        } else if (strcmp(cmd, "fld") == 0) {
            char *csym = next_tok(&q), *fname = next_tok(&q);
            char *off = next_tok(&q), *sz = next_tok(&q), *ty = next_tok(&q), *vis = next_tok(&q);
            struct mc_class *c = (cur_cls && csym && cur_cls->symname &&
                                  strcmp(cur_cls->symname, csym) == 0) ? cur_cls : find_ext_class(l, csym);
            if (!c || !fname) { snprintf(errbuf, errlen, "orphan 'fld' line"); return -1; }
            last_sub = NULL;   /* 字段不带 param 行：stray param 不得改到前一个方法的签名 */
            struct mc_member *f = mk_member(MCN_FIELD);
            f->name = strdup(fname);
            f->type = parse_type(ty);
            if (parse_num(off, 0, 1 << 20, &f->ext_offset) != 0 ||
                parse_num(sz, 0, 1 << 20, &f->ext_size) != 0) {
                snprintf(errbuf, errlen, "implausible field layout '%s'/'%s' in 'fld' line",
                         off ? off : "-", sz ? sz : "-");
                return -1;
            }
            f->access = parse_access(vis);   /* 成员级访问修饰符（规范 6.2）；缺省 = 同 package */
            f->base.src_file = l->path ? l->path : l->file;
            /* 追加到类成员链尾（析构占位可能已在链上） */
            struct mc_node **pp = &c->members;
            while (*pp) pp = &(*pp)->next;
            *pp = (struct mc_node *)f;
        } else if (strcmp(cmd, "smth") == 0) {
            /* 静态方法（ABI 5 增量行）：smth <cls> <name> <symbol> <ret> <n> <vis> <sig> [param…]
             * 形参类型**内联**在本行（不跟 param 行）：旧读取器整行忽略，不会把后续子行挂到前一条方法 */
            char *csym = next_tok(&q), *mname = next_tok(&q), *msym = next_tok(&q);
            char *ret = next_tok(&q), *npar = next_tok(&q), *vis = next_tok(&q), *sig = next_tok(&q);
            struct mc_class *c = (cur_cls && csym && cur_cls->symname &&
                                  strcmp(cur_cls->symname, csym) == 0) ? cur_cls : find_ext_class(l, csym);
            if (!c || !mname) { snprintf(errbuf, errlen, "orphan 'smth' line"); return -1; }
            int np = 0;
            if (parse_num(npar, 0, 64, &np) != 0) {
                snprintf(errbuf, errlen, "implausible parameter count '%s' in 'smth' line: %s::%s",
                         npar ? npar : "-", c->name ? c->name : "?", mname);
                return -1;
            }
            if (!sig || strcmp(sig, "-") == 0) {
                snprintf(errbuf, errlen,
                         "library static method '%s::%s' has no signature key (metadata ABI 2 requires it)",
                         c->name ? c->name : "?", mname);
                return -1;
            }
            int sc = ext_sig_check(sig);
            if (sc == 2) {
                snprintf(errbuf, errlen,
                         "signature key too long (%zu > %d bytes) in 'smth' line: %s::%s",
                         strlen(sig), EXT_SIG_MAX, c->name ? c->name : "?", mname);
                return -1;
            }
            if (sc != 0) {
                snprintf(errbuf, errlen,
                         "malformed signature key '%.80s' in 'smth' line: %s::%s "
                         "(expected '$' then symbol-safe type keys)",
                         sig, c->name ? c->name : "?", mname);
                return -1;
            }
            if (!msym || strcmp(msym, "-") == 0 || !msym[0]) {
                snprintf(errbuf, errlen, "malformed 'smth' line: static method '%s::%s' has no symbol",
                         c->name ? c->name : "?", mname);
                return -1;
            }
            struct mc_type *rt = parse_type(ret);
            if (!rt || !rt->name || !rt->name[0]) {
                snprintf(errbuf, errlen, "malformed 'smth' line type '%s': %s::%s",
                         ret ? ret : "-", c->name ? c->name : "?", mname);
                return -1;
            }
            struct mc_member *m = mk_member(MCN_METHOD);
            m->is_static = 1;
            m->name = strdup(mname);
            m->symname = strdup(msym);
            m->type = rt;
            m->sig_text = strdup(sig);
            m->access = parse_access(vis);
            m->base.src_file = l->path ? l->path : l->file;
            for (int i = 0; i < np; i++) {
                char *pt = next_tok(&q);
                if (!pt) {
                    snprintf(errbuf, errlen,
                             "malformed 'smth' line: expected %d parameter type(s) for %s::%s",
                             np, c->name ? c->name : "?", mname);
                    return -1;
                }
                int va = 0;
                if (strncmp(pt, "...", 3) == 0) { va = 1; pt += 3; }
                struct mc_type *pty = parse_type(pt);
                if (!pty || !pty->name || !pty->name[0]) {
                    snprintf(errbuf, errlen, "malformed parameter type in 'smth' line: %s::%s",
                             c->name ? c->name : "?", mname);
                    return -1;
                }
                struct mc_param *pa = mk_param(pty);
                pa->varargs = va;
                if (m->params) {
                    struct mc_node *t = m->params;
                    while (t->next) t = t->next;
                    t->next = (struct mc_node *)pa;
                } else {
                    m->params = (struct mc_node *)pa;
                }
            }
            if (next_tok(&q)) {
                snprintf(errbuf, errlen, "malformed 'smth' line (too many parameter types): %s::%s",
                         c->name ? c->name : "?", mname);
                return -1;
            }
            /* 同类静态重载按同名同签名去重；静态与实例方法同名一律拒绝（与源码侧一致） */
            for (const struct mc_node *x = c->members; x; x = x->next) {
                if (x->kind != MCN_METHOD) continue;
                const struct mc_member *om = (const struct mc_member *)x;
                if (!om->name || strcmp(om->name, m->name) != 0) continue;
                if (om->is_static != m->is_static) {
                    snprintf(errbuf, errlen,
                             "method '%s::%s' is declared as both static and instance in library metadata",
                             c->name ? c->name : "?", m->name);
                    return -1;
                }
                if (om->is_static && om->sig_text && strcmp(om->sig_text, m->sig_text) == 0) {
                    snprintf(errbuf, errlen,
                             "duplicate static method signature '%s%s' in library class '%s'",
                             m->name, m->sig_text, c->name ? c->name : "?");
                    return -1;
                }
            }
            struct mc_node **pp = &c->members;
            while (*pp) pp = &(*pp)->next;
            *pp = (struct mc_node *)m;
            last_sub = NULL;   /* 形参内联在本行：后续 stray param 行按 orphan 拒绝 */
        } else if (strcmp(cmd, "mth") == 0) {
            char *csym = next_tok(&q), *kind = next_tok(&q), *mname = next_tok(&q);
            char *slot = next_tok(&q), *msym = next_tok(&q), *ret = next_tok(&q);
            char *npar = next_tok(&q), *vis = next_tok(&q);   /* npar 已由 param 行体现 */
            char *sig = next_tok(&q);   /* 第 9 字段：签名键（元数据 ABI 2） */
            (void)npar;
            struct mc_class *c = (cur_cls && csym && cur_cls->symname &&
                                  strcmp(cur_cls->symname, csym) == 0) ? cur_cls : find_ext_class(l, csym);
            if (!c || !kind || !mname) { snprintf(errbuf, errlen, "orphan 'mth' line"); return -1; }
            struct mc_member *m = NULL;
            if (strcmp(kind, "ctor") == 0) m = mk_member(MCN_CONSTRUCTOR);
            else if (strcmp(kind, "dtor") == 0) m = mk_member(MCN_DESTRUCTOR);
            else if (strcmp(kind, "transform") == 0) m = mk_member(MCN_TRANSFORM);
            else if (strcmp(kind, "from") == 0) m = mk_member(MCN_FROM);
            else m = mk_member(MCN_METHOD);   /* method / abstract（未知种类按方法处理） */
            /* 方法/构造器的发射符号与虚表槽键都按签名拼 → method/abstract/ctor
             * 必带签名键；dtor/transform/from 没有重载概念，写 '-'（缺省同样接受）
             * 一个类可以有多条 ctor 行（构造器重载），但签名必须互不相同 */
            if (m->base.kind == MCN_METHOD || m->base.kind == MCN_CONSTRUCTOR) {
                if (!sig || strcmp(sig, "-") == 0) {
                    snprintf(errbuf, errlen,
                             "library method '%s::%s' has no signature key (metadata ABI 2 requires it)",
                             c->name ? c->name : "?", mname);
                    return -1;
                }
                int sc = ext_sig_check(sig);
                if (sc == 2) {
                    snprintf(errbuf, errlen,
                             "signature key too long (%zu > %d bytes) in 'mth' line: %s::%s",
                             strlen(sig), EXT_SIG_MAX, c->name ? c->name : "?", mname);
                    return -1;
                }
                if (sc != 0) {
                    snprintf(errbuf, errlen,
                             "malformed signature key '%.80s' in 'mth' line: %s::%s "
                             "(expected '$' then symbol-safe type keys)",
                             sig, c->name ? c->name : "?", mname);
                    return -1;
                }
                m->sig_text = strdup(sig);
            } else if (sig && strcmp(sig, "-") != 0) {
                snprintf(errbuf, errlen,
                         "unexpected signature key '%.80s' in 'mth' line: %s::%s "
                         "(only method/abstract/ctor carry one)",
                         sig, c->name ? c->name : "?", mname);
                return -1;
            }
            m->name = strdup(mname);
            m->type = parse_type(ret);
            if (parse_num(slot, 1, 4096, &m->ext_slot) != 0) {
                snprintf(errbuf, errlen, "implausible vtable slot '%s' in 'mth' line", slot ? slot : "-");
                return -1;
            }
            if (msym && strcmp(msym, "-") != 0) m->symname = strdup(msym);
            m->is_abstract = (strcmp(kind, "abstract") == 0);
            m->access = parse_access(vis);   /* 成员级访问修饰符（规范 6.2）；缺省 = 同 package */
            m->base.src_file = l->path ? l->path : l->file;
            /* 静态与实例方法同名（不区分签名）：与源码侧同一规则，元数据也不接受 */
            for (const struct mc_node *x = c->members; x; x = x->next) {
                if (x->kind != MCN_METHOD) continue;
                const struct mc_member *om = (const struct mc_member *)x;
                if (!om->is_static || !om->name || !om->name[0] || strcmp(om->name, m->name) != 0) continue;
                snprintf(errbuf, errlen,
                         "method '%s::%s' is declared as both static and instance in library metadata",
                         c->name ? c->name : "?", m->name);
                return -1;
            }
            /* 同类同 name+sig 的重复主行 → 元数据与源码侧「同签名即重复声明」的规则冲突 */
            if (m->sig_text) {
                for (const struct mc_node *x = c->members; x; x = x->next) {
                    if (x->kind != m->base.kind) continue;
                    const struct mc_member *om = (const struct mc_member *)x;
                    if (!om->sig_text || strcmp(om->sig_text, m->sig_text) != 0) continue;
                    if (m->base.kind == MCN_METHOD &&
                        (!om->name || strcmp(om->name, m->name) != 0)) continue;
                    if (m->base.kind == MCN_CONSTRUCTOR) {
                        snprintf(errbuf, errlen,
                                 "duplicate constructor signature '%s' in library class '%s'",
                                 m->sig_text, c->name ? c->name : "?");
                    } else {
                        snprintf(errbuf, errlen,
                                 "duplicate method signature '%s%s' in library class '%s'",
                                 m->name, m->sig_text, c->name ? c->name : "?");
                    }
                    return -1;
                }
            }
            if (m->base.kind == MCN_FROM) {
                /* from 的源码变量名：元数据不记，语义上无关（成员查询只用类型/参数） */
                m->from_var = NULL;
                /* 追加到成员链尾 */
                struct mc_node **pp = &c->members;
                while (*pp) pp = &(*pp)->next;
                *pp = (struct mc_node *)m;
            } else {
                /* 析构占位已存在时不重复追加（class_has_dtor 只关心存在性） */
                if (m->base.kind == MCN_DESTRUCTOR && c->ext_has_dtor) {
                    /* 更新已有析构占位的符号名即可 */
                    for (struct mc_node *x = c->members; x; x = x->next)
                        if (x->kind == MCN_DESTRUCTOR) { ((struct mc_member *)x)->symname = m->symname ? m->symname : ((struct mc_member *)x)->symname; }
                } else {
                    struct mc_node **pp = &c->members;
                    while (*pp) pp = &(*pp)->next;
                    *pp = (struct mc_node *)m;
                }
            }
            last_sub = (struct mc_node *)m;
        } else if (strcmp(cmd, "vtb") == 0) {
            char *csym = next_tok(&q), *vtsym = next_tok(&q), *nslot = next_tok(&q), *dropsym = next_tok(&q);
            struct mc_class *c = (cur_cls && csym && cur_cls->symname &&
                                  strcmp(cur_cls->symname, csym) == 0) ? cur_cls : find_ext_class(l, csym);
            if (!c) { snprintf(errbuf, errlen, "orphan 'vtb' line"); return -1; }
            last_sub = NULL;
            c->ext_vtsym = vtsym ? strdup(vtsym) : NULL;
            c->ext_drop = (dropsym && strcmp(dropsym, "-") != 0) ? strdup(dropsym) : NULL;
            if (parse_num(nslot, 0, 4096, &c->ext_nslot) != 0) {
                snprintf(errbuf, errlen, "implausible vtable slot count '%s' in 'vtb' line", nslot ? nslot : "-");
                return -1;
            }
        } else if (strcmp(cmd, "enumc") == 0) {
            char *csym = next_tok(&q), *ename = next_tok(&q), *val = next_tok(&q);
            struct mc_class *c = (cur_cls && csym && cur_cls->symname &&
                                  strcmp(cur_cls->symname, csym) == 0) ? cur_cls : find_ext_class(l, csym);
            if (!c || !ename) { snprintf(errbuf, errlen, "orphan 'enumc' line"); return -1; }
            last_sub = NULL;
            struct mc_enum_const *ec = (struct mc_enum_const *)calloc(1, sizeof *ec);
            ec->base.kind = MCN_ENUM_CONST;
            ec->base.is_external = 1;
            ec->name = strdup(ename);
            ec->ival = val ? strtoll(val, NULL, 10) : 0;
            ec->is_data = 0;
            struct mc_node **pp = &c->members;
            while (*pp) pp = &(*pp)->next;
            *pp = (struct mc_node *)ec;
        } else if (strcmp(cmd, "impl") == 0) {
            char *csym = next_tok(&q), *isym = next_tok(&q);
            if (!csym || !isym) { snprintf(errbuf, errlen, "malformed 'impl' line"); return -1; }
            struct impl_pending *np = (struct impl_pending *)calloc(1, sizeof *np);
            np->cls = strdup(csym);
            np->iface = strdup(isym);
            np->next = pendings;
            pendings = np;
        } else if (strcmp(cmd, "param") == 0) {
            char *ty = next_tok(&q);
            char *va = next_tok(&q);   /* 可选尾标 `v` = 可变参数（`T... x`） */
            if (!last_sub) { snprintf(errbuf, errlen, "orphan 'param' line"); return -1; }
            struct mc_param *pa = mk_param(parse_type(ty));
            if (va && strcmp(va, "v") == 0) pa->varargs = 1;
            struct mc_node **pp;
            if (last_sub->kind == MCN_OVERRIDE) pp = &((struct mc_override *)last_sub)->params;
            else pp = &((struct mc_member *)last_sub)->params;
            while (*pp) pp = &(*pp)->next;
            *pp = (struct mc_node *)pa;
        } else {
            /* 未知行类型忽略：元数据是**向后兼容**的文本格式，
             * 新版本编译器会写入本版本不认识的表（注解表/泛型实例表等） */
        }
    }
    if (!seen_header) { snprintf(errbuf, errlen, "missing MORTISE header line"); return -1; }

    /* 第二遍之前：**外部 `from` 成员的源类型回填**
     * 元数据 `mth … from` 的 `type` 字段写的是**目标类身份**（格式如此），源类型只在
     * 随后的 `param` 行；而 sema/codegen 的转换匹配（user_conv_exists / find_from_src）
     * 都按成员 `type` 找源类型 ⇒ 不回填则**跨库 from 转换不可用**（实测：编译能过、运行崩溃）
     * 本单元源码里的 `from <源> v` 的 `type` 本来就是源类型，无需处理 */
    for (struct mc_node *dn = l->decls; dn; dn = dn->next) {
        if (dn->kind != MCN_CLASS) continue;
        for (struct mc_node *m = ((struct mc_class *)dn)->members; m; m = m->next) {
            if (m->kind != MCN_FROM) continue;
            struct mc_member *mm = (struct mc_member *)m;
            if (!mm->params) continue;
            struct mc_param *p0 = (struct mc_param *)mm->params;
            if (p0->type) mm->type = p0->type;
        }
    }

    /* 第二遍（本库内部解析）
     *  - `impl <类符号> <接口符号>` → 给该类挂一条 implements 项并**指向接口类指针**：
     *    导入方的 `type_is_subclass` 按类指针比较（跨库 is-a 判定，如 `Value& v = c;`）
     *  - `cls ... <parent>`（源码名）→ 解析到同库的类（外部类的父链，供 is-a 与布局用）
     * 跨**另一个库**的接口/父类本阶段看不到，留到 mc_lib_link_parents（全部库加载后按依赖闭包补） */
    for (struct impl_pending *pw = pendings, *pw_next = NULL; pw; pw = pw_next) {
        pw_next = pw->next;   /* 下面可能把 pw 挂到 l->pending_impls，先存后继 */
        struct mc_class *cls = find_ext_class(l, pw->cls);
        struct mc_class *ifc = find_ext_class(l, pw->iface);
        if (!cls || !ifc) {
            /* 接口不在本库：留到 mc_lib_link_parents（全部库加载后按依赖闭包补） */
            pw->next = l->pending_impls;
            l->pending_impls = pw;
            continue;
        }
        struct mc_ident *id = (struct mc_ident *)calloc(1, sizeof *id);
        id->base.kind = MCN_IDENT;
        id->base.is_external = 1;
        id->name = strdup(ifc->name);
        id->iface_resolved = ifc;
        struct mc_node **pp = &cls->implements;
        while (*pp) pp = &(*pp)->next;
        *pp = (struct mc_node *)id;
        free(pw->cls); free(pw->iface); free(pw);
    }
    for (struct mc_node *n = l->decls; n; n = n->next) {
        if (n->kind == MCN_CLASS) {
            struct mc_class *c = (struct mc_class *)n;
            if (c->parent && !c->parent_resolved)
                c->parent_resolved = find_ext_class_by_name(l, c->parent);
            for (const struct mc_node *m = c->members; m; m = m->next) stamp_ext_member(l, m);
        } else if (n->kind == MCN_METHOD) {
            stamp_ext_member(l, n);
        } else if (n->kind == MCN_GLOBAL) {
            stamp_ext_type(l, ((struct mc_global *)n)->type);
        }
    }
    return 0;
}

/* ---------- 跨库父类 / 接口解析（全部库加载完后调用） ---------- */
/* 一个库的类可以继承**另一个库**（作为 `--lib` 依赖加载）的类、实现它的接口
 * 单库解析阶段只看得到自己的 decls，这里按**依赖闭包**补齐 `parent_resolved` 与
 * implements 的 `iface_resolved`
 * 父类按源码名（元数据 `parent` 记源码名），接口按**符号名**（元数据 `impl` 记的是接口符号）
 * 闭包内同名多义保持未解析 */
static struct mc_lib *lib_by_path(const char *path)
{
    if (!path) return NULL;
    for (struct mc_lib *l = g_libs; l; l = l->next)
        if (l->path && strcmp(l->path, path) == 0) return l;
    return NULL;
}

/* 在 owner 的依赖闭包里找类：按**依赖距离**由近到远逐层找，某个距离上唯一命中才算
 * 同一层多个同名 → 置 *ambiguous（跨库真正歧义）
 * 直接依赖先找：「自己的直接父类」不会让位给传递依赖里的同名类 */
static struct mc_class *find_class_in_closure(struct mc_lib *owner, const char *name, int by_sym,
                                              int *ambiguous)
{
    if (ambiguous) *ambiguous = 0;
    if (!name || !owner) return NULL;
    struct mc_lib *level[256], *next[256];
    int nlevel = 1, nvis = 0;
    struct mc_lib *visited[256];
    level[0] = owner;
    visited[nvis++] = owner;
    while (nlevel > 0) {
        struct mc_class *hit = NULL;
        for (int i = 0; i < nlevel; i++) {
            for (struct mc_node *n = level[i]->decls; n; n = n->next) {
                if (n->kind != MCN_CLASS) continue;
                struct mc_class *c = (struct mc_class *)n;
                const char *key = by_sym ? c->symname : c->name;
                if (!key || strcmp(key, name) != 0) continue;
                if (hit && hit != c) { if (ambiguous) *ambiguous = 1; return NULL; }
                hit = c;
            }
        }
        if (hit) return hit;
        int nnext = 0;
        for (int i = 0; i < nlevel; i++) {
            for (int k = 0; k < level[i]->ndeps; k++) {
                struct mc_lib *d = lib_by_path(level[i]->deps[k]);
                if (!d) continue;
                int seen = 0;
                for (int v = 0; v < nvis; v++) if (visited[v] == d) { seen = 1; break; }
                if (seen) continue;
                if (nvis < 256) visited[nvis++] = d;
                if (nnext < 256) next[nnext++] = d;
            }
        }
        for (int i = 0; i < nnext; i++) level[i] = next[i];
        nlevel = nnext;
    }
    return NULL;
}

/* 把一个签名 / 字段里的类型名解析到**声明库的依赖闭包**里（按依赖距离由近到远，
 * 同距离同名多义保持未解析）
 * 名字可能是源码名，也可能是「依赖库实例的限定符号名」 */
static void link_ext_type(struct mc_lib *owner, struct mc_type *t)
{
    if (!t) return;
    if (t->tkind == MT_PRIMARY) {
        if (t->name && !t->resolved) {
            int amb = 0;
            struct mc_class *c = find_class_in_closure(owner, t->name, 0, &amb);
            if (!c) c = find_class_in_closure(owner, t->name, 1, &amb);
            if (c) t->resolved = c;
            /* 解析不到/歧义 → 保持 NULL：sema 侧把「外部声明的未解析名」当显式错误
             * （不走 error type 短路），坏元数据因此变成编译错误 */
        }
    } else {
        link_ext_type(owner, t->elem);
    }
}

static void link_ext_member_types(struct mc_lib *owner, const struct mc_node *m)
{
    if (m->kind == MCN_GLOBAL) {
        link_ext_type(owner, ((const struct mc_global *)m)->type);
        return;
    }
    if (m->kind != MCN_FIELD && m->kind != MCN_METHOD && m->kind != MCN_CONSTRUCTOR &&
        m->kind != MCN_DESTRUCTOR && m->kind != MCN_TRANSFORM && m->kind != MCN_FROM)
        return;
    const struct mc_member *mm = (const struct mc_member *)m;
    link_ext_type(owner, mm->type);
    for (const struct mc_node *p = mm->params; p; p = p->next)
        link_ext_type(owner, ((struct mc_param *)p)->type);
}

/* 元数据里的标量类型名（与 sema 的 is_basic_name 同集；lib.c 不依赖 sema） */
static int ext_basic_name(const char *n)
{
    static const char *names[] = {
        "void", "bool", "char", "u8", "u16", "u32", "u64", "s8", "s16", "s32", "s64",
        "f32", "f64", "usize", "ssize", "uptr", "sptr", NULL
    };
    if (!n) return 0;
    for (int i = 0; names[i]; i++) if (strcmp(n, names[i]) == 0) return 1;
    return 0;
}

/* 校验一条外部声明类型：未解析的非标量名 = 坏元数据（唯一例外是**泛型模板类**的成员：
 * 那里的 `T` / `Holder$T` 是类型参数，元数据不记录模板参数表，无法区分，故跳过）
 * 返回 1 = 有问题（*bad 写入第一个未解析名） */
/* 泛型骨架（类名形如 Box$T）：名字尾段全大写 → 允许未具体化的类型参数 */
static int lib_skeleton_name(const char *name)
{
    const char *d = name ? strrchr(name, '$') : NULL;
    if (!d || !d[1]) return 0;
    for (const char *p = d + 1; *p; p++)
        if (!(*p >= 'A' && *p <= 'Z')) return 0;
    return 1;
}

static int ext_type_unresolved(const struct mc_type *t, int allow_params, const char **bad)
{
    if (!t) return 0;
    if (t->tkind == MT_PRIMARY) {
        if (t->resolved || ext_basic_name(t->name)) return 0;
        if (allow_params) return 0;
        if (bad) *bad = t->name;
        return 1;
    }
    return ext_type_unresolved(t->elem, allow_params, bad);
}

static int ext_member_unresolved(const struct mc_node *m, int allow_params, const char **bad)
{
    if (m->kind != MCN_FIELD && m->kind != MCN_METHOD && m->kind != MCN_CONSTRUCTOR &&
        m->kind != MCN_DESTRUCTOR && m->kind != MCN_TRANSFORM && m->kind != MCN_FROM)
        return 0;
    const struct mc_member *mm = (const struct mc_member *)m;
    if (ext_type_unresolved(mm->type, allow_params, bad)) return 1;
    for (const struct mc_node *p = mm->params; p; p = p->next)
        if (ext_type_unresolved(((struct mc_param *)p)->type, allow_params, bad)) return 1;
    return 0;
}

/* 坏元数据检查：函数 / 注解参数 / **已具体化的实例类**（类名带 `$`）的类型必须能解析
 * 解析不到时返回 -1 并写 errbuf（调用方据此拒绝加载），类型检查不会落到 error type 短路 */
static int check_ext_types(struct mc_lib *l, char *errbuf, size_t errlen)
{
    for (struct mc_node *n = l->decls; n; n = n->next) {
        const char *bad = NULL;
        if (n->kind == MCN_METHOD) {
            if (ext_member_unresolved(n, 0, &bad)) goto bad;
        } else if (n->kind == MCN_GLOBAL) {
            if (ext_type_unresolved(((const struct mc_global *)n)->type, 0, &bad)) goto bad;
        } else if (n->kind == MCN_ANNOT_DECL) {
            const struct mc_annot_decl *ad = (const struct mc_annot_decl *)n;
            for (const struct mc_node *p = ad->params; p; p = p->next)
                if (ext_type_unresolved(((const struct mc_param *)p)->type, 0, &bad)) goto bad;
        } else if (n->kind == MCN_CLASS) {
            const struct mc_class *c = (const struct mc_class *)n;
            int allow_params = 1;
            if (c->name && strchr(c->name, '$') && !lib_skeleton_name(c->name))
                allow_params = 0;   /* 实例类：类型必须已具体化 */
            /* 布局自洽：alloc = 16（虚表 + drop）+ fsize（字段区）+ 8（字段掩码，copy 类没有）
             * 字段落在字段区内；不自洽的布局会让码生写出分配之外（实测 alloc 0/8 破坏堆） */
            int calign = c->ext_align > 0 ? c->ext_align : 8;
            int want_alloc = 16 + c->ext_fields_size + (c->is_copy ? 0 : 8);
            int want_aligned = (want_alloc + calign - 1) & ~(calign - 1);
            if (c->ext_fields_size < 16 || c->ext_fields_size % 8 != 0 ||
                c->ext_alloc_size != want_aligned) {
                snprintf(errbuf, errlen,
                         "implausible class layout in 'cls' line: alloc=%d fsize=%d copy=%d "
                         "(expected alloc=%d)",
                         c->ext_alloc_size, c->ext_fields_size, c->is_copy, want_aligned);
                return -1;
            }
            for (const struct mc_node *m = c->members; m; m = m->next) {
                const char *bad2 = NULL;
                if (m->kind == MCN_FIELD) {
                    const struct mc_member *f = (const struct mc_member *)m;
                    if (f->ext_offset < 16 || f->ext_size < 0 ||
                        f->ext_offset + f->ext_size > 16 + c->ext_fields_size) {
                        snprintf(errbuf, errlen,
                                 "implausible field layout in 'fld' line: %s.%s offset=%d size=%d "
                                 "(fields area is %d..%d)",
                                 c->name ? c->name : "?", f->name ? f->name : "?",
                                 f->ext_offset, f->ext_size, 16, 16 + c->ext_fields_size);
                        return -1;
                    }
                } else if (m->kind == MCN_METHOD || m->kind == MCN_OVERRIDE) {
                    const struct mc_member *mm = (const struct mc_member *)m;
                    /* 非抽象虚方法：槽号落在该类的 vtb 槽数内（抽象方法可登记在
                     * 抽象类/接口上而没有 vtb 行） */
                    if (mm->ext_slot >= 0 && !mm->is_abstract &&
                        mm->ext_slot >= c->ext_nslot) {
                        snprintf(errbuf, errlen,
                                 "implausible vtable slot %d in 'mth' line: %s.%s but 'vtb' "
                                 "declares only %d slot(s)",
                                 mm->ext_slot, c->name ? c->name : "?",
                                 mm->name ? mm->name : "?", c->ext_nslot);
                        return -1;
                    }
                }
                if (ext_member_unresolved(m, allow_params, &bad2)) { bad = bad2; goto bad; }
            }
        }
        continue;
    bad:
        snprintf(errbuf, errlen,
                 "library '%s' metadata references type '%s' that cannot be resolved "
                 "(unknown, or ambiguous across the dependency closure)",
                 l->path ? l->path : (l->file ? l->file : "?"), bad ? bad : "?");
        return -1;
    }
    return 0;
}

int mc_lib_link_parents(char *errbuf, size_t errlen)
{
    if (errbuf && errlen) errbuf[0] = 0;
    for (struct mc_lib *l = g_libs; l; l = l->next) {
        for (struct impl_pending *pw = l->pending_impls, *next = NULL; pw; pw = next) {
            next = pw->next;
            struct mc_class *cls = find_ext_class(l, pw->cls);
            int amb_i = 0;
            struct mc_class *ifc = cls ? find_class_in_closure(l, pw->iface, 1, &amb_i) : NULL;
            if (cls && ifc) {
                struct mc_ident *id = (struct mc_ident *)calloc(1, sizeof *id);
                id->base.kind = MCN_IDENT;
                id->base.is_external = 1;
                id->name = strdup(ifc->name);
                id->iface_resolved = ifc;
                struct mc_node **pp = &cls->implements;
                while (*pp) pp = &(*pp)->next;
                *pp = (struct mc_node *)id;
            }
            free(pw->cls);
            free(pw->iface);
            free(pw);
        }
        l->pending_impls = NULL;
        for (struct mc_node *n = l->decls; n; n = n->next) {
            if (n->kind != MCN_CLASS) continue;
            struct mc_class *c = (struct mc_class *)n;
            if (!c->parent || c->parent_resolved) continue;
            int amb = 0;
            struct mc_class *p = find_class_in_closure(l, c->parent, 0, &amb);
            if (p) c->parent_resolved = p;
            else if (amb) c->parent_ambiguous = 1;
        }
        /* 签名 / 字段里的**跨库实例类型**（如依赖库已预编译的 `Holder$s32`）：单库解析阶段
         * 各库尚未全部加载，这里按名字/符号名跨库补解析（类型被当作 error type 放行） */
        for (struct mc_node *n = l->decls; n; n = n->next) {
            if (n->kind == MCN_CLASS) {
                const struct mc_class *c = (const struct mc_class *)n;
                for (const struct mc_node *m = c->members; m; m = m->next) link_ext_member_types(l, m);
            } else if (n->kind == MCN_ANNOT_DECL) {
                const struct mc_annot_decl *ad = (const struct mc_annot_decl *)n;
                for (const struct mc_node *p = ad->params; p; p = p->next)
                    link_ext_type(l, ((const struct mc_param *)p)->type);
            } else {
                link_ext_member_types(l, n);
            }
        }
        if (check_ext_types(l, errbuf, errlen) != 0) return -1;
    }
    return 0;
}

/* ---------- 对外入口 ---------- */
/* 只读一个库文件的**规范路径**（元数据 `path` 行），**不注册**该库
 * 用途：按规范路径给目录建索引（规范 15.4.2「编译器按此索引」，不看裸文件名），
 * 于是 `--lib demo.lib.libmath` 能命中目录里任意文件名的库对象
 * 返回 1 命中（out 写入路径）、0 该文件非库或没有 path 行、-1 读文件失败 */
/* 读 `.mortise` 元数据里的某一单行字段（`path `/`unit `）：只读文件、不注册库
 * 目录 / 超限 / 非库对象都按「静默跳过」返回 0（索引时用） */
static int read_meta_field(const char *file, const char *prefix, char *out, size_t outn,
                           char *errbuf, size_t errlen)
{
    if (errlen) errbuf[0] = '\0';
    /* 只认**普通文件**：`fopen` 一个目录在 Linux 上会成功，而 `fseek(SEEK_END)`/`ftell` 会给出
     * LONG_MAX，于是 malloc(0x7fff…)，ASan 以 allocation-size-too-big 中止
     * 目录索引会遍历目录项，这里先挡住目录（大小另有 64 MiB 上限） */
    struct stat st;
    if (stat(file, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    if ((unsigned long long)st.st_size > (64ull << 20)) return 0;
    FILE *f = fopen(file, "rb");
    if (!f) { snprintf(errbuf, errlen, "cannot read '%s'", file); return -1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long sz = ftell(f);
    rewind(f);
    if (sz <= 0 || (unsigned long)sz > (64u << 20)) { fclose(f); return 0; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); snprintf(errbuf, errlen, "out of memory"); return -1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(buf); return -1; }
    fclose(f);
    size_t len = 0;
    char *meta = read_mortise_section(buf, (size_t)sz, &len, errbuf, errlen);
    free(buf);
    if (!meta) return 0;                     /* 非库对象：索引时静默跳过 */
    size_t plen = strlen(prefix);
    for (char *p = meta; p < meta + len; p += strlen(p) + 1) {
        if (strncmp(p, prefix, plen) == 0) {
            snprintf(out, outn, "%s", p + plen);
            free(meta);
            return 1;
        }
    }
    free(meta);
    return 0;
}

int mc_lib_read_path(const char *file, char *out, size_t outn, char *errbuf, size_t errlen)
{
    return read_meta_field(file, "path ", out, outn, errbuf, errlen);
}

int mc_lib_read_unit(const char *file, char *out, size_t outn, char *errbuf, size_t errlen)
{
    return read_meta_field(file, "unit ", out, outn, errbuf, errlen);
}

int mc_lib_load(const char *path, char *errbuf, size_t errlen)
{
    if (errlen) errbuf[0] = '\0';
    /* 去重按**规范化路径**（realpath）：同一个库用不同写法（相对/绝对/带 ./）加载不应算两次 ——
     * sema 的「同名外部符号」检查会把同一份库报成冲突 */
    char canon[PATH_MAX];
    const char *key = realpath(path, canon) ? canon : path;
    for (struct mc_lib *l = g_libs; l; l = l->next)
        if (strcmp(l->file, key) == 0) return 0;   /* 已加载 */

    /* 与 mc_lib_read_path 同样的护栏：目录 / 畸形文件不能让 ftell 的返回值直接进 malloc */
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(errbuf, errlen, "not a regular file: '%s'", path);
        return -1;
    }
    if ((unsigned long long)st.st_size > (64ull << 20)) {
        snprintf(errbuf, errlen, "library file too large: '%s'", path);
        return -1;
    }
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(errbuf, errlen, "cannot read library file '%s'", path); return -1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); snprintf(errbuf, errlen, "cannot seek '%s'", path); return -1; }
    long sz = ftell(f);
    rewind(f);
    if (sz <= 0 || (unsigned long)sz > (64u << 20)) {
        fclose(f); snprintf(errbuf, errlen, "empty or implausibly large library file '%s'", path); return -1;
    }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); snprintf(errbuf, errlen, "out of memory"); return -1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf);
        snprintf(errbuf, errlen, "cannot read library file '%s'", path);
        return -1;
    }
    fclose(f);

    char *meta = NULL;
    size_t metalen = 0;
    meta = read_mortise_section(buf, (size_t)sz, &metalen, errbuf, errlen);
    free(buf);
    if (!meta) return -1;

    struct mc_lib *l = (struct mc_lib *)calloc(1, sizeof *l);
    l->file = strdup(key);
    /* 解析期间边解析边把声明挂到 l->decls（`fld`/`mth`/`vtb`/`enumc` 要回查已解析的类）
     * 失败时整条链作废、不登记该库（空库是合法的：decls == NULL） */
    int prc = parse_metadata(l, meta, metalen, errbuf, errlen);
    free(meta);
    if (prc != 0) return -1;
    if (!l->path) {
        /* 元数据没有 path 行：退化为文件名（去目录与扩展名），保证 import 至少有个键 */
        const char *base = path;
        for (const char *q = path; *q; q++) if (*q == '/') base = q + 1;
        l->path = strdup(base);
        char *dot = strrchr(l->path, '.');
        if (dot && (strcmp(dot, ".o") == 0 || strcmp(dot, ".lib") == 0)) *dot = '\0';
    }
    if (g_libs_tail) g_libs_tail->next = l; else g_libs = l;
    g_libs_tail = l;
    return 0;
}
