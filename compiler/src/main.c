/* SPDX-License-Identifier: Apache-2.0 */
/* main.c — Mortise 编译器入口
 * 阶段一：驱动词法分析与语法分析，两种输出：
 *   <file.mortise>         打印 token 流（词法回归测试）
 *   --parse <file.mortise> 打印 AST（语法回归测试）
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <ctype.h>
#include <sys/wait.h>
#include <unistd.h>

/* 单次编译的输入文件上限（--stdlib 的目录递归结果也算在内）
 * 标准库现有 65 个文件，应用源文件与依赖源文件必须能在此基础上追加 */
#define MC_MAX_INPUTS 4096      /* 一次调用的输入文件上限（--stdlib 追加的也算） */

#include "edition.h"
#include "token.h"
#include "lexer.h"
#include "parser.h"
#include "sema.h"
#include "symbols.h"
#include "codegen.h"
#include "elf.h"
#include "lib.h"

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    if (sz < 0) { fclose(f); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    return buf;
}

/* 读取并解析一个源文件 → 顶层声明链（出错返回 NULL）
 * 多文件合并编译复用此函数：把各文件的顶层声明链首尾相连成一个编译单元
 * 合并后每个文件的 package / namespace / import 上下文由 tag_unit 标记的 unit_id 区分，
 * sema/codegen 据此按命名空间解析*/
/* quiet=1：失败时**不打印**（用于扫描候选源文件，只想知道它是否为某个库的提供方） */
static struct mc_node *parse_file_q(const char *path, int quiet)
{
    char *src = read_file(path);
    if (!src) { if (!quiet) fprintf(stderr, "cannot read file: %s\n", path); return NULL; }
    mc_lexer *lx = mc_lexer_create(src);
    int cap = 256, ntok = 0;
    mc_token *arr = (mc_token *)malloc(sizeof(mc_token) * (size_t)cap);
    if (!arr) { mc_lexer_destroy(lx); free(src); return NULL; }
    for (;;) {
        if (ntok >= cap) { cap *= 2; arr = (mc_token *)realloc(arr, sizeof(mc_token) * (size_t)cap); }
        mc_token t = mc_lex_next_token(lx);
        if (t.text) t.text = strdup(t.text);
        arr[ntok++] = t;
        if (t.kind == MTC_EOF) break;
    }
    if (mc_lex_has_error(lx)) {
        if (!quiet) fprintf(stderr, "lex error: %s\n", mc_lex_error(lx));
        for (int i = 0; i < ntok; i++) free(arr[i].text);
        free(arr); mc_lexer_destroy(lx); free(src);
        return NULL;
    }
    mc_lexer_destroy(lx);
    struct mc_node *root = mc_parse(arr, ntok);
    if (mc_parser_has_error() || !root) {
        if (!quiet) fprintf(stderr, "%s: parse error: %s\n", path, mc_parser_error());
        root = NULL;
    }
    for (int i = 0; i < ntok; i++) free(arr[i].text);
    free(arr);
    free(src);
    return root;
}

static struct mc_node *parse_file(const char *path) { return parse_file_q(path, 0); }

/* 把 b 的顶层声明链接到 a 末尾，返回新的头 */
static struct mc_node *chain_append(struct mc_node *a, struct mc_node *b)
{
    if (!a) return b;
    if (!b) return a;
    struct mc_node *t = a;
    while (t->next) t = t->next;
    t->next = b;
    return a;
}

/* 标记某个输入文件的全部顶层声明：unit_id（文件序号）+ src_file（文件名）
 * package / namespace / import 都是**按文件**作用的（规范 4/5），合并为一个编译单元后
 * 仍要能区分每个声明属于哪个文件、每条引用来自哪个文件 */
static void tag_unit(struct mc_node *root, int unit_id, const char *path)
{
    /* `src_file` 会被 sema 的可见性判定反复 strcmp（`access_visible_from`），要**活到进程结束**
     * 按 import 自动并入的单元传的是栈缓冲，块作用域一结束就悬垂（ASan：stack-use-after-scope），
     * 这里统一复制一份 */
    const char *stable = path ? strdup(path) : NULL;
    for (struct mc_node *n = root; n; n = n->next) {
        n->unit_id = unit_id;
        n->src_file = stable;
    }
}

/* 是否存在顶层入口 `main` */
static int has_main(const struct mc_node *root)
{
    for (const struct mc_node *n = root; n; n = n->next)
        if (n->kind == MCN_METHOD && ((struct mc_member *)n)->name &&
            strcmp(((struct mc_member *)n)->name, "main") == 0) return 1;
    return 0;
}

static void print_token(const mc_token *t)
{
    const char *text = t->text ? t->text : "";
    printf("%4u:%-3u %-9s %s\n",
           t->loc.line, t->loc.col,
           mc_token_kind_name(t->kind), text);
    if (t->kind == MTC_PUNCT) {
        printf("        punct op = %s\n", mc_punct_op_name(t->op));
    }
}

/* 无模式（历史行为）：打印 token 流，供 test-lex 回归比对 */
static int dump_tokens_file(const char *path)
{
    char *src = read_file(path);
    if (!src) { fprintf(stderr, "cannot read file: %s\n", path); return 1; }
    mc_lexer *lx = mc_lexer_create(src);
    int cap = 256, ntok = 0;
    mc_token *arr = (mc_token *)malloc(sizeof(mc_token) * (size_t)cap);
    if (!arr) { mc_lexer_destroy(lx); free(src); return 1; }
    for (;;) {
        if (ntok >= cap) { cap *= 2; arr = (mc_token *)realloc(arr, sizeof(mc_token) * (size_t)cap); }
        mc_token t = mc_lex_next_token(lx);
        if (t.text) t.text = strdup(t.text);
        arr[ntok++] = t;
        if (t.kind == MTC_EOF) break;
    }
    if (mc_lex_has_error(lx)) {
        fprintf(stderr, "lex error: %s\n", mc_lex_error(lx));
        for (int i = 0; i < ntok; i++) free(arr[i].text);
        free(arr); mc_lexer_destroy(lx); free(src);
        return 1;
    }
    mc_lexer_destroy(lx);
    int cnt = 0;
    for (int i = 0; i < ntok; i++) {
        if (arr[i].kind == MTC_EOF) break;
        print_token(&arr[i]);
        cnt++;
    }
    printf("tokens: %d\n", cnt);
    for (int i = 0; i < ntok; i++) free(arr[i].text);
    free(arr);
    free(src);
    return 0;
}

/* `--tokens-json`：导出词法 token（不解析语法；LSP semanticTokens 用）；lex 出错也输出已收集部分 */
static int dump_tokens_json_files(const char *const *inputs, int n)
{
    const char **files = (const char **)calloc((size_t)(n > 0 ? n : 1), sizeof *files);
    const mc_token **toks = (const mc_token **)calloc((size_t)(n > 0 ? n : 1), sizeof *toks);
    int *counts = (int *)calloc((size_t)(n > 0 ? n : 1), sizeof *counts);
    if (!files || !toks || !counts) { free(files); free(toks); free(counts); return 1; }
    int rc = 0;
    for (int i = 0; i < n; i++) {
        files[i] = inputs[i];
        char *src = read_file(inputs[i]);
        if (!src) { fprintf(stderr, "cannot read file: %s\n", inputs[i]); rc = 1; continue; }
        mc_lexer *lx = mc_lexer_create(src);
        int cap = 256, ntok = 0;
        mc_token *arr = (mc_token *)malloc(sizeof(mc_token) * (size_t)cap);
        if (arr) {
            for (;;) {
                if (ntok >= cap) {
                    cap *= 2;
                    arr = (mc_token *)realloc(arr, sizeof(mc_token) * (size_t)cap);
                    if (!arr) break;
                }
                mc_token t = mc_lex_next_token(lx);
                if (t.text) t.text = strdup(t.text);
                arr[ntok++] = t;
                if (t.kind == MTC_EOF) break;
            }
        }
        if (mc_lex_has_error(lx)) {
            fprintf(stderr, "lex error: %s\n", mc_lex_error(lx));
            rc = 1;
        }
        mc_lexer_destroy(lx);
        free(src);
        toks[i] = arr;
        counts[i] = ntok;
    }
    char *json = mc_tokens_json(files, toks, counts, n);
    if (!json) rc = 1;
    else { fputs(json, stdout); free(json); }
    for (int i = 0; i < n; i++) {
        if (!toks[i]) continue;
        for (int k = 0; k < counts[i]; k++) free(toks[i][k].text);
        free((void *)toks[i]);
    }
    free(files); free(toks); free(counts);
    return rc;
}

/* 判断路径是否是**普通文件**
 * `fopen` 对目录同样成功，按 `fopen` 判存在会把同名目录当成库候选
 * （`import demo.util` 在 cwd 有 `demo/` 时命中 `./demo`），随后 mc_lib_load 报
 * `error: not a regular file: './demo'` 并污染 stderr
 * 探测只接受普通文件，目录按「不存在」继续往下找 */
static int file_exists(const char *p)
{
    struct stat st;
    if (stat(p, &st) != 0) return 0;
    if (!S_ISREG(st.st_mode)) return 0;
    return 1;
}

/* 取路径的目录部分（无 '/' 时用 "."） */
static void dir_of(const char *path, char *out, size_t n)
{
    const char *slash = strrchr(path, '/');
    if (!slash) { snprintf(out, n, "."); return; }
    size_t k = (size_t)(slash - path);
    if (k == 0) k = 1;
    if (k >= n) k = n - 1;
    memcpy(out, path, k);
    out[k] = '\0';
}

/* 在目录 dir 里按「依赖的规范路径」找文件（规范 15.4.2 的按包路径查库）
 * 依次试三种形态 × 三种后缀：
 *   <路径>            `demo.lib.libbase`
 *   <路径的点换 />    `demo/lib/libbase`（包目录布局）
 *   <路径的末段>      `libbase`（扁平安装）
 * 后缀为 ""、".o"、".lib" */
static int dep_try(const char *dir, const char *dep, char *out, size_t n)
{
    static const char *sfx[3] = {"", ".o", ".lib"};
    char alt[512];
    const char *ls = dep;
    for (const char *q = dep; *q; q++) if (*q == '.') ls = q + 1;
    size_t k = 0;
    for (const char *q = dep; *q && k + 1 < sizeof alt; q++) alt[k++] = (*q == '.') ? '/' : *q;
    alt[k] = '\0';
    for (int variant = 0; variant < 3; variant++) {
        const char *nm = variant == 0 ? dep : (variant == 1 ? alt : ls);
        for (int si = 0; si < 3; si++) {
            snprintf(out, n, "%s/%s%s", dir, nm, sfx[si]);
            if (file_exists(out)) return 1;
        }
    }
    return 0;
}

/* 目录索引：按元数据的**规范路径**（`path` 行）找库（规范 15.4.2：按规范路径索引，
 * 不看裸文件名）；目录里的库文件可以任意命名（`weird-name.o` 也能被
 * `--lib demo.lib.libmath` 命中）；索引按目录惰性建立、进程内缓存 */
struct dir_index { const char *dir; char **paths; char **files; int n; };
#define MC_MAX_DIR_INDEX 8
#define MC_MAX_DIR_ENTRIES 4096

static struct dir_index g_idxs[MC_MAX_DIR_INDEX];
static int g_nidxs;

static const char *index_lookup(const char *dir, const char *want)
{
    struct dir_index *ix = NULL;
    for (int i = 0; i < g_nidxs; i++)
        if (strcmp(g_idxs[i].dir, dir) == 0) { ix = &g_idxs[i]; break; }
    if (!ix) {
        if (g_nidxs >= MC_MAX_DIR_INDEX) return NULL;
        ix = &g_idxs[g_nidxs++];
        ix->dir = strdup(dir);
        ix->n = 0;
        ix->paths = (char **)calloc(MC_MAX_DIR_ENTRIES, sizeof(char *));
        ix->files = (char **)calloc(MC_MAX_DIR_ENTRIES, sizeof(char *));
        DIR *d = opendir(dir);
        if (!d || !ix->paths || !ix->files) { if (d) closedir(d); return NULL; }
        struct dirent *e;
        while ((e = readdir(d)) != NULL && ix->n < MC_MAX_DIR_ENTRIES) {
            if (e->d_name[0] == '.') continue;
            char full[1024], canon[512], err[256];
            snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
            if (!file_exists(full)) continue;   /* 目录/符号链接目标非普通文件：不作库候选 */
            if (mc_lib_read_path(full, canon, sizeof canon, err, sizeof err) != 1) continue;
            ix->paths[ix->n] = strdup(canon);
            ix->files[ix->n] = strdup(full);
            ix->n++;
        }
        closedir(d);
    }
    for (int i = 0; i < ix->n; i++)
        if (strcmp(ix->paths[i], want) == 0) return ix->files[i];
    return NULL;
}

/* 在目录里找一个库：先按文件名形态（快路径），再按元数据规范路径（规范 15.4.2） */
static int find_lib_in_dir(const char *dir, const char *want, char *out, size_t n)
{
    if (dep_try(dir, want, out, n)) return 1;
    const char *hit = index_lookup(dir, want);
    if (hit) { snprintf(out, n, "%s", hit); return 1; }
    return 0;
}

static int lib_loaded_with_path(const char *want);
static const char *explicit_lib_file(const char *canon);

/* 加载一个库文件，并**递归**加载它依赖清单里的库（规范 15.4.4 的 `dep` 行）
 * 应用只给 `--lib A` 时，编译器顺着 A 的依赖把 B 也读进来（B 的对象仍由链接器解析）
 * 深度上限兜底循环依赖；重复的库由 mc_lib_load 按文件路径去重 */
static int load_one(const char *file, const char **libdirs, int nlibdirs, int depth)
{
    char errbuf[512];
    int before = mc_lib_count();
    if (mc_lib_load(file, errbuf, sizeof errbuf) != 0) {
        fprintf(stderr, "error: %s\n", errbuf);
        return -1;
    }
    if (mc_lib_count() == before) return 0;   /* 已加载过（去重） */
    if (depth == 0) mc_lib_mark_direct(mc_lib_count() - 1);   /* --lib / 自动发现 = 直接依赖 */
    if (depth >= 32) {
        fprintf(stderr, "error: library dependency chain too deep (>= 32) at '%s'\n", file);
        return -1;
    }
    int idx = mc_lib_count() - 1;
    char dir[512];
    dir_of(file, dir, sizeof dir);
    int nd = mc_lib_ndeps(idx);
    for (int k = 0; k < nd; k++) {
        const char *dep = mc_lib_dep_of(idx, k);
        if (!dep) continue;
        if (lib_loaded_with_path(dep)) continue;   /* 依赖已加载（含 --lib 顺序在后的情况） */
        const char *expl = explicit_lib_file(dep);
        if (expl) {
            if (load_one(expl, libdirs, nlibdirs, depth + 1) != 0) return -1;
            continue;
        }
        char cand[1024];
        int found = find_lib_in_dir(dir, dep, cand, sizeof cand);
        for (int d = 0; !found && d < nlibdirs; d++)
            found = find_lib_in_dir(libdirs[d], dep, cand, sizeof cand);
        if (!found) {
            fprintf(stderr, "error: library \"%s\" depends on \"%s\", which was not found",
                    file, dep);
            for (int d = 0; d < nlibdirs; d++)
                fprintf(stderr, "%s%s", d ? ", " : " (searched: ", libdirs[d]);
            if (nlibdirs) fprintf(stderr, ")");
            fprintf(stderr, "\n");
            return -1;
        }
        if (load_one(cand, libdirs, nlibdirs, depth + 1) != 0) return -1;
    }
    return 0;
}

/* 加载一个库对象文件（`.o` / `.lib`，规范 15.4 阶段 2）
 *   - 参数是存在的文件 → 直接加载
 *   - 都未命中时按 `--libdir` 顺序查找 `<dir>/<名字>`、`<dir>/<名字>.o`、`<dir>/<名字>.lib`
 *     （规范 15.4.2：私有库目录在系统目录之前查找）
 *   - 都找不到 → 编译期硬错误（规范 15.4.2「缺库是编译期错误」）
 * 加载后会递归加载它的依赖清单（见 load_one） */
static int load_library(const char *arg, const char **libdirs, int nlibdirs)
{
    char cand[1024];
    /* 显式给出的路径存在但非普通文件（目录/设备等）⇒ 精确诊断
     * 「按名字探测」那条路静默跳过目录（见 file_exists 的注释） */
    struct stat st;
    if (stat(arg, &st) == 0 && !S_ISREG(st.st_mode)) {
        fprintf(stderr, "error: not a regular file: '%s'\n", arg);
        return -1;
    }
    if (file_exists(arg)) return load_one(arg, libdirs, nlibdirs, 0);
    /* 目录形式：与依赖查找同一套命名规则（`demo.lib.libmath` / `demo/lib/libmath` / `libmath`，
     * 各配 ``/`.o`/`.lib` 三种后缀）——系统库目录里通常只放末段名（如 `libmath.lib`） */
    for (int i = 0; i < nlibdirs; i++)
        if (find_lib_in_dir(libdirs[i], arg, cand, sizeof cand)) return load_one(cand, libdirs, nlibdirs, 0);
    fprintf(stderr, "error: library \"%s\" not found", arg);
    for (int i = 0; i < nlibdirs; i++) fprintf(stderr, "%s%s", i ? ", " : " (searched: ", libdirs[i]);
    if (nlibdirs) fprintf(stderr, ")");
    fprintf(stderr, "\n");
    return -1;
}

/* ---- 规范 15.4.2 ①/②：由 import **自动**发现提供方 ----
 * `import` 解析成点分路径后按序查找：① 本工程源码（存在且比已安装 `.lib` 新 → 从源码编译）
 * ② 系统库目录 / `--libdir`（读元数据）；显式 `--lib` 已覆盖的路径不自动发现 */

/* 点分拼接：segs → "a.b.c" */
static const char *join_dots(char **segs, int n, char *buf, size_t bufn)
{
    size_t k = 0;
    buf[0] = '\0';
    for (int i = 0; i < n; i++) {
        size_t l = strlen(segs[i]);
        if (k + l + 2 > bufn) break;
        if (i) buf[k++] = '.';
        memcpy(buf + k, segs[i], l);
        k += l;
    }
    buf[k] = '\0';
    return buf;
}

/* 已解析单元的**库规范路径** = <package>.<namespace>（规范 15.4.1）；非库单元返回 0 */
static int unit_lib_path(struct mc_node *root, char *out, size_t outn)
{
    char pkg[256] = "", ns[256] = "";
    for (struct mc_node *n = root; n; n = n->next) {
        struct mc_lexpath *lp = NULL;
        if (n->kind == MCN_PACKAGE) lp = (struct mc_lexpath *)n;
        else if (n->kind == MCN_LIBRARY) lp = (struct mc_lexpath *)n;
        if (!lp) continue;
        if (n->kind == MCN_PACKAGE) join_dots(lp->segs, lp->nsegs, pkg, sizeof pkg);
        else join_dots(lp->segs, lp->nsegs, ns, sizeof ns);
    }
    if (!ns[0]) return 0;                       /* 普通 namespace 非库（规范 15.4.1） */
    snprintf(out, outn, "%s%s%s", pkg, pkg[0] ? "." : "", ns);
    return 1;
}

/* f 这个源文件是否提供库路径 want（静默解析，失败就当非） */
static int source_provides(const char *f, const char *want)
{
    /* 文本预筛：没有 `library namespace` 的源文件不可能是库单元（省掉大量解析） */
    char *txt = read_file(f);
    if (!txt) return 0;
    int maybe = strstr(txt, "library namespace") != NULL;
    free(txt);
    if (!maybe) return 0;
    struct mc_node *r = parse_file_q(f, 1);
    if (!r) return 0;
    char got[512];
    return unit_lib_path(r, got, sizeof got) && strcmp(got, want) == 0;
}

static long long mtime_of(const char *f)
{
    struct stat st;
    return stat(f, &st) == 0 ? (long long)st.st_mtime : -1;
}

/* 已加载的库里有 want 这个规范路径吗（显式 --lib 覆盖 → 不再自动发现） */
static int lib_loaded_with_path(const char *want)
{
    for (int i = 0; i < mc_lib_count(); i++) {
        const char *p = mc_lib_path_of(i);
        if (p && strcmp(p, want) == 0) return 1;
    }
    return 0;
}

/* 显式 `--lib` 的**规范路径索引**：依赖查找与命令行顺序无关
 * 场景：`--lib /A/liba.o --lib /B/libb.o` 且 libb 依赖 liba —— 先加载 libb 时，
 * 它的 `dep` 只按目录找会找不到 liba（liba 是后面的参数、位于另一个目录）
 * 加载前先把全部显式 `--lib` 的元数据路径读出来（`mc_lib_read_path` 只读 path 行、不注册） */
/* `--lib` 个数上限；标准库自身就有 30 个库单元，32 的上限在工作区再有 3 个自有库时
 * 就报 `too many --lib`（**exit 2 用法错误**，看起来更像库损坏）→ 取 128
 * 「依赖链过深」是另一条独立上限（32 层，见 load_one） */
#define MC_MAX_LIBS 128
/* 显式 `--lib` 的规范路径索引容量：必须与 MC_MAX_LIBS 一致；超出部分查不到依赖 */
#define MC_MAX_EXPL_LIBS MC_MAX_LIBS
static struct { char path[512]; char file[1024]; } g_expl_libs[MC_MAX_EXPL_LIBS];
static int g_nexpl_libs;

static void index_explicit_libs(const char *const *libs, int nlibs,
                                const char *const *libdirs, int nlibdirs)
{
    for (int i = 0; i < nlibs && g_nexpl_libs < MC_MAX_EXPL_LIBS; i++) {
        char cand[1024];
        const char *file = NULL;
        if (file_exists(libs[i])) {
            file = libs[i];
        } else {
            for (int d = 0; d < nlibdirs && !file; d++)
                if (find_lib_in_dir(libdirs[d], libs[i], cand, sizeof cand)) file = cand;
        }
        if (!file) continue;
        char canon[512], err[256];
        if (mc_lib_read_path(file, canon, sizeof canon, err, sizeof err) != 1) continue;
        int dup = 0;
        for (int k = 0; k < g_nexpl_libs; k++)
            if (strcmp(g_expl_libs[k].path, canon) == 0) { dup = 1; break; }
        if (dup) continue;
        snprintf(g_expl_libs[g_nexpl_libs].path, sizeof g_expl_libs[0].path, "%s", canon);
        snprintf(g_expl_libs[g_nexpl_libs].file, sizeof g_expl_libs[0].file, "%s", file);
        g_nexpl_libs++;
    }
}

/* 显式 `--lib` 里提供了这个规范路径的库文件（没有则 NULL） */
static const char *explicit_lib_file(const char *canon)
{
    for (int i = 0; i < g_nexpl_libs; i++)
        if (strcmp(g_expl_libs[i].path, canon) == 0) return g_expl_libs[i].file;
    return NULL;
}

/* 在目录里找提供 want 的源文件（非递归，只认 .mortise/.mor，跳过输入文件本身） */
static int find_source_in_dir(const char *dir, const char *want, char *const *inputs, int ninputs,
                             char *out, size_t outn)
{
    DIR *dp = opendir(dir);
    if (!dp) return 0;
    struct dirent *e;
    int scanned = 0, hit = 0;
    while (!hit && (e = readdir(dp)) != NULL && ++scanned < 512) {
        if (e->d_name[0] == '.') continue;
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || (strcmp(dot, ".mortise") != 0 && strcmp(dot, ".mor") != 0)) continue;
        char full[1024];
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (!file_exists(full)) continue;   /* 目录（如 `foo.mortise/`）非源码 */
        int is_input = 0;
        for (int i = 0; i < ninputs; i++) if (strcmp(inputs[i], full) == 0) is_input = 1;
        if (is_input) continue;
        if (source_provides(full, want)) { snprintf(out, outn, "%s", full); hit = 1; }
    }
    closedir(dp);
    return hit;
}

/* `--prefer-source`：源码提供方优先于已安装的 .lib（`unit` 行记录的源文件也参与查找）
 * 库只导出固定泛型实例时，新实参组合只能靠源码重编特化 */
static int g_prefer_source = 0;
/* `--stdlib <dir>`：把目录里全部 `*.mortise`（排序后）追加为输入 —— 让
 * `mortise build app.mor --stdlib <stdlib/mortise>` 这类用法不必手写 20+ 个文件
 * 已作为输入出现的路径不重复添加；目录打不开/为空视为错误 */
static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* 递归收集 `dir` 下的 `*.mortise`（含**子目录**）
 *
 * 标准库目录分层（如 `stdlib/mortise/util/iterable.mortise`），`--stdlib <目录>` 收录整棵树
 *
 * 细节：
 *  - 跳过隐藏项（`.` 开头）与符号链接循环（`lstat` 判目录，不跟随链接）
 *  - 目录深度上限 8 层
 *  - 排序用完整路径（`qsort` + `strcmp`）：**同一调用内的输入顺序稳定**，产物可复现
 *  - 上限 512 项 */
#define MC_STDLIB_MAX_FILES 512
#define MC_STDLIB_MAX_DEPTH 8

struct mc_stdlib_scan {
    char *files[MC_STDLIB_MAX_FILES];
    int n;
    int overflow;
};

static void stdlib_scan_dir(const char *dir, int depth, struct mc_stdlib_scan *out)
{
    if (depth > MC_STDLIB_MAX_DEPTH) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;             /* `.` / `..` / 隐藏项 */
        char full[4352];
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            stdlib_scan_dir(full, depth + 1, out);      /* 子目录：递归 */
            continue;
        }
        size_t len = strlen(e->d_name);
        if (len <= 8 || strcmp(e->d_name + len - 8, ".mortise") != 0) continue;
        if (!S_ISREG(st.st_mode)) continue;
        if (out->n >= MC_STDLIB_MAX_FILES) { out->overflow = 1; continue; }
        out->files[out->n++] = strdup(full);
    }
    closedir(d);
}

/* `--stdlib-exclude <文件>`：从 `--stdlib` 收录结果里**排除**指定文件
 *
 * 编辑器把未保存的缓冲区写成同目录临时快照（`.mortise-check-*.mortise`）再交给编译器时，
 * `--stdlib` 会把被快照替代的**原文件**也收录进来 ⇒ 同一批声明进入单元两次，报
 * `duplicate declaration of function 'println' in namespace 'io'`
 * 路径按 `realpath` 归一后比较（相对/绝对、`./x`、尾斜杠都能命中） */
#define MC_STDLIB_MAX_EXCLUDES 64
static char *g_stdlib_excludes[MC_STDLIB_MAX_EXCLUDES];
static int g_stdlib_nexcludes = 0;

static void add_stdlib_exclude(const char *path)
{
    if (!path || !path[0]) return;
    if (g_stdlib_nexcludes >= MC_STDLIB_MAX_EXCLUDES) {
        fprintf(stderr, "warning: too many --stdlib-exclude (max %d); ignoring '%s'\n",
                MC_STDLIB_MAX_EXCLUDES, path);
        return;
    }
    char resolved[4096];
    const char *keep = realpath(path, resolved) ? resolved : path;
    g_stdlib_excludes[g_stdlib_nexcludes++] = strdup(keep);
}

static int stdlib_is_excluded(const char *path)
{
    if (!path) return 0;
    char resolved[4096];
    const char *norm = realpath(path, resolved) ? resolved : path;
    for (int i = 0; i < g_stdlib_nexcludes; i++)
        if (strcmp(g_stdlib_excludes[i], norm) == 0) return 1;
    return 0;
}

/* 标准库旧根迁移：分层后根目录是 `stdlib/mortise`，旧根 `stdlib/mortise/lang` 只剩核心层 5 个库
 * 传旧根时的症状：
 *
 *     cannot resolve import: namespace 'stdio' of package 'mortise.io' is not declared in this unit
 *     (did you mean 'std'?)          <- 只有核心层被收录，建议里才出现 std
 *
 * 报错本身指不到「--stdlib 传错了」；旧根**向上归一**到父目录（与两个编辑器的 normalizeStdlib
 * 同一规则），并打一条 warning 说明改了什么：不静默，也不影响自定义 `x/lang/` 布局
 * 归一条件：父目录名恰好是 `mortise`，且父目录确有 .mortise */
static const char *normalize_legacy_stdlib_root(const char *dir, char *buf, size_t bufn)
{
    size_t n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/') n--;                      /* 去掉尾斜杠 */
    char tmp[4096];
    if (n >= sizeof tmp) return dir;
    memcpy(tmp, dir, n);
    tmp[n] = '\0';
    const char *base = strrchr(tmp, '/');
    const char *leaf = base ? base + 1 : tmp;
    if (strcmp(leaf, "lang") != 0) return dir;
    /* 父目录名必须是 mortise */
    char parent[4096];
    size_t plen = base ? (size_t)(base - tmp) : 1;
    if (plen == 0 || plen >= sizeof parent) return dir;
    memcpy(parent, tmp, plen);
    parent[plen] = '\0';
    const char *pbase = strrchr(parent, '/');
    const char *pleaf = pbase ? pbase + 1 : parent;
    if (strcmp(pleaf, "mortise") != 0) return dir;
    /* 父目录确实有 .mortise 才算分层根 */
    struct mc_stdlib_scan probe;
    probe.n = 0;
    probe.overflow = 0;
    stdlib_scan_dir(parent, 0, &probe);
    for (int i = 0; i < probe.n; i++) free(probe.files[i]);
    if (probe.n == 0) return dir;
    snprintf(buf, bufn, "%s", parent);
    return buf;
}

static int append_stdlib_inputs(const char *dir_in, const char **inputs, int *pninputs)
{
    struct stat st;
    char upgraded[4096];
    const char *dir = normalize_legacy_stdlib_root(dir_in, upgraded, sizeof upgraded);
    if (dir != dir_in)
        fprintf(stderr, "warning: --stdlib: '%s' is the pre-layering root (only the core layer lives there); "
                        "using the parent '%s' instead\n",
                dir_in, dir);
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "error: --stdlib: cannot open directory '%s'\n", dir);
        return -1;
    }
    struct mc_stdlib_scan scan;
    scan.n = 0;
    scan.overflow = 0;
    stdlib_scan_dir(dir, 0, &scan);
    if (scan.overflow)
        fprintf(stderr, "warning: --stdlib: more than %d *.mortise files under '%s'; only the first %d are used\n",
                MC_STDLIB_MAX_FILES, dir, MC_STDLIB_MAX_FILES);
    if (scan.n == 0) {
        fprintf(stderr, "error: --stdlib: no *.mortise in '%s' (searched subdirectories too)\n", dir);
        return -1;
    }
    qsort(scan.files, (size_t)scan.n, sizeof scan.files[0], cmp_str);
    for (int i = 0; i < scan.n; i++) {
        if (stdlib_is_excluded(scan.files[i])) { free(scan.files[i]); continue; }   /* --stdlib-exclude */
        int dup = 0;
        for (int k = 0; k < *pninputs && !dup; k++)
            if (strcmp(inputs[k], scan.files[i]) == 0) dup = 1;
        if (dup) { free(scan.files[i]); continue; }
        if (*pninputs >= MC_MAX_INPUTS) {
            fprintf(stderr, "error: too many input files (--stdlib adds %d)\n", scan.n);
            for (int k = i; k < scan.n; k++) free(scan.files[k]);
            return -1;
        }
        inputs[(*pninputs)++] = scan.files[i];
    }
    return 0;
}

/* --deps-json：自动并入的源码清单（discover_imports 产出，模式分支打印） */
static char g_deps_extra[32][1024];
static int g_deps_nextra = 0;

/* 自动并入源码的上限（显式输入不受此限，另受 argv 上限 64 约束） */
#define MC_MAX_EXTRA_SRC 32

/* 走一遍 root 里的 import，按规范 15.4.2 的 ①② 决定「并入源码」还是「加载库」
 * extra：需要并入本次编译的源码路径（最多 8 个），由调用方解析后 prepend */
static void discover_imports(struct mc_node *root, char *const *inputs, int ninputs,
                             const char **libdirs, int nlibdirs, char (*extra)[1024], int *nextra,
                             int *ndropped)
{
    char seen[64][512];
    int nseen = 0;
    for (struct mc_node *n = root; n; n = n->next) {
        if (n->kind != MCN_IMPORT_SIMPLE && n->kind != MCN_IMPORT_NS && n->kind != MCN_IMPORT_STAR2) continue;
        struct mc_lexpath *lp = (struct mc_lexpath *)n;
        /* 库路径可能比 import 的命名空间短 → 从最长前缀开始试 */
        for (int cut = lp->nsegs; cut >= 1; cut--) {
            char p[512];
            join_dots(lp->segs, cut, p, sizeof p);
            if (!p[0]) continue;
            int dup = 0;
            for (int i = 0; i < nseen; i++) if (strcmp(seen[i], p) == 0) dup = 1;
            if (dup) continue;
            if (nseen < 64) snprintf(seen[nseen++], sizeof seen[0], "%s", p);
            if (lib_loaded_with_path(p)) continue;                 /* 显式 --lib 已覆盖 */
            int provided = 0;
            for (int i = 0; i < ninputs && !provided; i++) provided = source_provides(inputs[i], p);
            if (provided) continue;                                /* 已在本次输入里 */
            /* 库提供方：输入文件所在目录 → 当前目录 → --libdir / 系统目录 */
            char libfile[1024] = "";
            {
                char cand[1024], dir[512];
                for (int i = 0; i < ninputs && !libfile[0]; i++) {
                    dir_of(inputs[i], dir, sizeof dir);
                    if (find_lib_in_dir(dir, p, cand, sizeof cand)) snprintf(libfile, sizeof libfile, "%s", cand);
                }
                if (!libfile[0] && find_lib_in_dir(".", p, cand, sizeof cand))
                    snprintf(libfile, sizeof libfile, "%s", cand);
                for (int i = 0; i < nlibdirs && !libfile[0]; i++)
                    if (find_lib_in_dir(libdirs[i], p, cand, sizeof cand))
                        snprintf(libfile, sizeof libfile, "%s", cand);
            }
            /* 源码提供方：当前目录 + 输入文件所在目录（非递归） */
            char srcfile[1024] = "";
            {
                char dirs[8][512], d[512];
                int ndirs = 0;
                dir_of(".", d, sizeof d);
                snprintf(dirs[ndirs++], sizeof dirs[0], "%s", d);
                for (int i = 0; i < ninputs && ndirs < 8; i++) {
                    dir_of(inputs[i], d, sizeof d);
                    int dupd = 0;
                    for (int k = 0; k < ndirs; k++) if (strcmp(dirs[k], d) == 0) dupd = 1;
                    if (!dupd) snprintf(dirs[ndirs++], sizeof dirs[0], "%s", d);
                }
                for (int k = 0; k < ndirs && !srcfile[0]; k++)
                    find_source_in_dir(dirs[k], p, inputs, ninputs, srcfile, sizeof srcfile);
            }
            /* 没有同目录源码时，回退到库元数据 `unit` 行记录的构建源文件（若仍在磁盘上） */
            if (!srcfile[0] && libfile[0]) {
                char usrc[1024] = "";
                char uerr[128];
                if (mc_lib_read_unit(libfile, usrc, sizeof usrc, uerr, sizeof uerr) == 1 &&
                    file_exists(usrc))
                    snprintf(srcfile, sizeof srcfile, "%s", usrc);
            }
/* 规范 ①：源码存在且（无库 / 比库新 / --prefer-source）→ 并入编译，其余情况用库 */
            if (srcfile[0] && (g_prefer_source || !libfile[0] || mtime_of(srcfile) > mtime_of(libfile))) {
                int already = 0;
                for (int i = 0; i < *nextra; i++) if (strcmp(extra[i], srcfile) == 0) already = 1;
                if (already) continue;
                /* 自动并入源码的上限：**超出明确报错**，不静默丢弃
                 * 静默丢弃会留下「cannot resolve import」这类指不到根因的错误
                 * （实测：10 个源码提供方时，第 9/10 个被丢掉） */
                if (*nextra < MC_MAX_EXTRA_SRC) snprintf(extra[(*nextra)++], 1024, "%s", srcfile);
                else (*ndropped)++;
            } else if (libfile[0]) {
                /* **前缀猜测**可能命中的是另一份**同名库**（元数据路径与所猜前缀不同，
                 * 且该路径已由 `--lib` 加载过）—— 再加载会触发「同名外部符号」误报
                 * 发现阶段是猜测，先读候选的元数据路径：已加载 ⇒ 跳过 */
                char candpath[512], cerr[256];
                if (mc_lib_read_path(libfile, candpath, sizeof candpath, cerr, sizeof cerr) == 1 &&
                    lib_loaded_with_path(candpath)) {
                    continue;
                }
                load_one(libfile, libdirs, nlibdirs, 0);
            }
            break;   /* 命中一个前缀即止 */
        }
    }
}

/* `--elf` 无法把库对象链进来（内置汇编器要求符号全定义）→ 明确报错 */
static int reject_elf_with_lib(const char *argv0)
{
    if (!mc_lib_loaded()) return 0;
    fprintf(stderr, "error: --elf cannot link a library: the built-in assembler emits a standalone "
                    "executable and library symbols would stay undefined.\n"
                    "       use `--obj` and link with the library object (ld), e.g.\n"
                    "       %s --obj --lib <lib.o> app.mortise -o app.o && ld -e _start -o app.elf app.o <lib.o>\n",
            argv0);
    return 1;
}

/* 规范 15.2 的构建工具入口：`mortise <子命令> [文件...] [选项...]`
 * 子命令只是把内部开关放到 argv[1]（个数不变），随后走同一套参数解析；无子命令用法不变
 * `run`/`iso`/`install` 依赖 Tenon 的 Makefile/MUFS（把产物写进 disk.img），不在本仓库 → 报错 */
static const char *g_subcmd_name = NULL;
/* `mortise build` 子命令：仓库布局下自动追加随附标准库（bare --elf 与测试路径不受影响） */

/* ---- --diagnostics-json：把 stderr 诊断收集成机器可读 JSON ----
 * 做法：检查期间把 stderr 重定向到临时文件，退出时（atexit）解析回 JSON 输出到 stdout
 * lex/parse/sema/警告/运行时前后所有诊断（无论来自哪个阶段）都收进来 */
static FILE *g_diag_tmp = NULL;
static int g_diag_saved_fd = -1;
static int g_diag_json = 0;
static int g_diag_warn_as_err = 0;

static void diag_json_string(FILE *o, const char *s)
{
    fputc('"', o);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { fputc('\\', o); fputc(c, o); }
        else if (c == '\n') fputs("\\n", o);
        else if (c == '\r') fputs("\\r", o);
        else if (c == '\t') fputs("\\t", o);
        else if (c < 0x20) fprintf(o, "\\u%04x", c);
        else fputc(c, o);
    }
    fputc('"', o);
}

/* 解析一行诊断，形如：
 *   `sema error: line 5 col 3: msg` / `warning: line 2 col 1: msg`
 *   `path: parse error: msg` / `lex error: msg`
 * 返回 1 表示是诊断行；file/severity/msg 写入调用方缓冲 */
static int diag_json_parse_line(char *line, char *file, size_t fcap,
                                unsigned *ln, unsigned *col, char *sev, size_t scap,
                                char *msg, size_t mcap)
{
    static const char *marks[] = { "lex error: ", "parse error: ", "sema error: ", "warning: " };
    char *m = NULL;
    int is_warn = 0;
    for (size_t k = 0; k < sizeof marks / sizeof marks[0]; k++) {
        m = strstr(line, marks[k]);
        if (m) { is_warn = (k == 3); break; }
    }
    if (!m) return 0;
    if (strstr(line, "semantic check failed") || strstr(line, "treated as errors")) return 0;
    file[0] = '\0';
    if (m > line) {
        size_t n = (size_t)(m - line);
        if (n >= fcap) n = fcap - 1;
        memcpy(file, line, n);
        file[n] = '\0';
        while (n > 0 && (file[n - 1] == ' ' || file[n - 1] == ':')) file[--n] = '\0';
    }
    snprintf(sev, scap, "%s", is_warn ? "warning" : "error");
    const char *p = m + strlen(marks[is_warn ? 3 : 2]);
    if (!is_warn) {
        if (strncmp(m, "lex", 3) == 0) p = m + strlen("lex error: ");
        else if (strncmp(m, "parse", 5) == 0) p = m + strlen("parse error: ");
        else p = m + strlen("sema error: ");
    }
    *ln = 0; *col = 0;
    unsigned a = 0, b = 0;
    if (sscanf(p, " line %u col %u:", &a, &b) == 2) {
        *ln = a; *col = b;
        const char *r = strstr(p, ": ");
        if (r) p = r + 2;
    }
    /* 单行诊断（parse/lex）把位置写在消息末尾：`expected type name (line 3 col 12)` */
    char loc[64];
    snprintf(loc, sizeof loc, "%s", p);
    char *lp = strstr(loc, "(line ");
    if (*ln == 0 && lp) {
        unsigned a2 = 0, b2 = 0;
        if (sscanf(lp, "(line %u col %u)", &a2, &b2) == 2) {
            *ln = a2; *col = b2;
            size_t keep = (size_t)(lp - loc);
            while (keep > 0 && loc[keep - 1] == ' ') keep--;
            loc[keep] = '\0';
            p = loc;
        }
    }
    snprintf(msg, mcap, "%s", p);
    return 1;
}

static void diag_json_finish(void)
{
    if (!g_diag_tmp) return;
    fflush(stderr);
    if (g_diag_saved_fd >= 0) { dup2(g_diag_saved_fd, 2); close(g_diag_saved_fd); g_diag_saved_fd = -1; }
    fflush(g_diag_tmp);
    fseek(g_diag_tmp, 0, SEEK_SET);
    printf("{\"format\":\"mortise-diagnostics/1\",\"warningsAsErrors\":%s,\"diagnostics\":[",
           g_diag_warn_as_err ? "true" : "false");
    char line[2048];
    int first = 1;
    while (fgets(line, sizeof line, g_diag_tmp)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (n == 0) continue;
        char file[512], sev[16], msg[1600];
        unsigned ln = 0, col = 0;
        if (!diag_json_parse_line(line, file, sizeof file, &ln, &col, sev, sizeof sev, msg, sizeof msg))
            continue;
        if (!first) printf(",");
        first = 0;
        printf("{\"file\":"); diag_json_string(stdout, file);
        printf(",\"line\":%u,\"col\":%u,\"severity\":", ln, col); diag_json_string(stdout, sev);
        printf(",\"message\":"); diag_json_string(stdout, msg);
        printf("}");
    }
    printf("]}\n");
    fflush(stdout);
    fclose(g_diag_tmp);
    g_diag_tmp = NULL;
}

static void diag_json_begin(void)
{
    g_diag_tmp = tmpfile();
    if (!g_diag_tmp) { fprintf(stderr, "warning: --diagnostics-json: cannot create temp file; falling back to stderr\n"); g_diag_json = 0; return; }
    fflush(stderr);
    g_diag_saved_fd = dup(2);
    if (g_diag_saved_fd < 0 || dup2(fileno(g_diag_tmp), 2) < 0) {
        fprintf(stderr, "warning: --diagnostics-json: cannot redirect stderr\n");
        g_diag_json = 0;
        if (g_diag_tmp) { fclose(g_diag_tmp); g_diag_tmp = NULL; }
        return;
    }
    atexit(diag_json_finish);
}
static int g_auto_stdlib_build = 0;   /* 本次调用的子命令名（用于二进制模式的默认输出名） */

/* 工具链标识：界面版本 / 元数据 ABI / 语言 edition / 构建 commit（Makefile 注入）
 * 版本号 FEATURE.UPDATE.PATCH 的 FEATURE = 支持的最新 edition（规范 §18.1）
 * 输出一行一个键值，构建工具按行解析（Kerf 锁工具链） */
#ifndef MC_VERSION_STRING
#define MC_VERSION_STRING "1.0.0"
#endif
#ifndef MC_GIT_COMMIT
#define MC_GIT_COMMIT "unknown"
#endif
#define MC_METADATA_ABI 5

/* 语言特性登记表：当前所有特性均 since edition 1（规范 §18.2） */
const struct mc_edition_feature mc_edition_features[] = {
    { "core-language", 1 },
    { "array-literal", 1 },
    { "inline-asm", 1 },
    { "global-data", 1 },
    { "compiler-attributes", 1 },
    { "volatile-qualifier", 1 },
    { "enum-associated-data", 1 },
    { "threads", 1 },
    { "iteration-contract", 1 },
};
const int mc_edition_feature_count =
    (int)(sizeof mc_edition_features / sizeof mc_edition_features[0]);
int mc_current_edition = MC_DEFAULT_EDITION;

/* 当前 edition 是否包含从 since 起可用的特性 */
int mc_edition_has(int since)
{
    return mc_current_edition >= since;
}

/* --edition 值 → 规范整数 edition；未知或超出支持范围返回 0 */
int mc_edition_resolve(const char *text, int *out)
{
    if (!text || !*text) return 0;
    char *end = NULL;
    long v = strtol(text, &end, 10);
    if (!end || *end) return 0;
    /* 旧年份别名：2026 等价 edition 1 */
    if (v == 2026) v = 1;
    if (v < 1 || v > MC_EDITION_LATEST) return 0;
    if (out) *out = (int)v;
    return 1;
}

static void print_version(int edition)
{
    printf("mortisec %s\n", MC_VERSION_STRING);
    printf("abi %d\n", MC_METADATA_ABI);
    printf("edition %d\n", edition);
    printf("commit %s\n", MC_GIT_COMMIT);
    printf("target host x86_64 little-endian\n");
}

static const struct { const char *name; const char *flag; } g_subcmds[] = {
    {"build",  "--elf"},     /* 产出可执行 ELF（规范 15.2：mortise build） */
    {"symbols", "--symbols-json"},   /* 声明级符号 JSON（LSP 用，只解析语法） */
    {"refs", "--refs-json"},         /* 语义引用 JSON（LSP 用，跑 sema） */
    {"tokens", "--tokens-json"},     /* 词法 token JSON（LSP 用） */
    {"deps",   "--deps-json"},       /* 依赖 JSON（构建工具集成用） */
    {"check",  "--check"},   /* 只做词法/语法/语义检查 */
    {"parse",  "--parse"},
    {"emit",   "--emit"},    /* 产出汇编（调试/自检） */
    {"obj",    "--obj"},     /* ET_REL 目标文件（库单元 / 可链接单元） */
    {"shared", "--shared"},  /* ET_DYN 共享对象（.lib 形态，规范 15.4.3） */
    {"lib",    "--shared"},
    {NULL, NULL},
};

/* 子命令 → 内部开关；命中返回 1 并把 argv[1] 换成开关，命中 run/iso/install 直接给出可操作的报错 */
static int cli_subcommand(int argc, char **argv)
{
    if (argc < 2 || argv[1][0] == '-') return 0;
    if (strcmp(argv[1], "help") == 0) {
        printf("mortise <子命令> [文件...] [选项...]\n"
               "  build <入口.mor> -o <输出.elf>   产出可执行 ELF（规范 15.2）\n"
               "  check|parse|emit|obj|shared ...  只检查 / 产出汇编 / 目标文件 / 共享对象\n"
               "  run <入口.mor> [-- 程序参数...]   本机编译并立即执行（Linux 宿主；退出码透传）\n"
               "  iso|install                      需要 Tenon 工具链（不在本仓库）\n"
               "选项：--lib <库> --libdir <目录> --syslibdir <目录> --prefer-source --bounds-check --check-leaks --warnings [--warnings-as-errors] --heap-size <bytes> -g/--debug\n");
        return -1;
    }
    if (strcmp(argv[1], "version") == 0) {
        printf("mortise compiler (ABI 5, x86_64 little-endian)\n");
        return -1;
    }
    if (strcmp(argv[1], "iso") == 0 || strcmp(argv[1], "install") == 0) {
        fprintf(stderr, "error: 'mortise %s' needs the Tenon toolchain (Makefile / MUFS disk.img), which is "
                        "not part of this repository; use 'mortise build' to produce the ELF\n", argv[1]);
        return -2;
    }
    for (int k = 0; g_subcmds[k].name; k++)
        if (strcmp(argv[1], g_subcmds[k].name) == 0) {
            g_subcmd_name = g_subcmds[k].name;
            if (strcmp(g_subcmds[k].name, "build") == 0) g_auto_stdlib_build = 1;
            argv[1] = (char *)g_subcmds[k].flag;   /* 个数不变：按开关解析 */
            return 1;
        }
    return 0;   /* 非子命令 → 当作文件参数（旧用法） */
}

/* 用法文本：`--help`（stdout，退出码 0）与参数错误（stderr，退出码 2）共用一份，
 * 两处共用一份；tests/tools/check-doc-sync.py 核对这里列出的选项与源码里的选项一致 */
static void usage(const char *prog, FILE *out)
{
    fprintf(out,
            "usage: %s [--parse|--symbols-json|--refs-json|--tokens-json|--check|--emit|--elf|--obj|--shared] [--lib <file>] [--libdir <dir>]\n"
            "          [--syslibdir <dir>] [--prefer-source] [--bounds-check] [--warnings [--warnings-as-errors]] [--heap-size <bytes>] [-g|--debug] [-o <out>] [-h|--help] <file.mortise>...\n"
            "       multiple input files are compiled together into one unit\n"
            "       --parse : 打印 AST\n"
            "       --deps-json   : 打印依赖 JSON（输入文件 / 已加载库 / 自动并入源码；构建工具集成用）\n"
            "       --diagnostics-json : 诊断（错误+警告）以 JSON 输出到 stdout（隐含 --check；编辑器/CI 集成用）\n"
            "       --symbols-json: 打印声明级符号 JSON（LSP documentSymbol/definition/rename 用；只解析语法）\n"
            "       --refs-json   : 打印语义引用 JSON（LSP 精确定义/引用/重命名用；跑 sema、允许带错误输出已解析部分）\n"
            "       --refs-doc-only: --refs-json 只导出第一个输入文件（当前文档）的引用；额外输入仅用于声明定位（LSP 用）\n"
            "       --tokens-json : 打印词法 token JSON（LSP semanticTokens 用；只做词法）\n"
            "       --check : 只做语义/类型检查\n"
            "       --emit  : 打印 x86_64 汇编文本\n"
            "       --elf   : 可执行 ELF（ET_EXEC，需要 main）\n"
            "       --obj   : 可链接目标文件（ET_REL）；无 main 的单元按库单元编译\n"
            "                （规范 15.4.1）并附加 .mortise 元数据段\n"
            "       --freestanding: 强制库单元码生（不发射运行时与 _start）；仅与 --obj / --emit 组合；\n"
            "                定义 main 或引用运行时符号时报错（退出码 2，不写输出）\n"
            "       --shared: 共享对象（ET_DYN，规范 15.4.3 的 .lib 形态：.dynsym/.dynstr/.mortise）\n"
            "       --lib   : 读入库对象文件的 .mortise 元数据（规范 15.4 阶段 2）；\n"
            "                import 库符号不再需要库源码；--libdir 追加查找目录\n"
            "       --syslibdir: 系统库目录（默认 /sys/lib，规范 15.4.2；在 --libdir 之后查找）\n"
            "       --stdlib <dir>: 把目录及子目录里全部 *.mortise（按路径排序）追加为输入（标准库源码\n"
            "                        随入口一起编译；可执行单元默认开启死代码消除）\n"
            "       --stdlib-exclude <文件>: 从 --stdlib 结果里排除该文件（编辑器用：被缓冲区快照替代\n"
            "                        的原文件不再收录，同一批声明只进单元一次；可重复）\n"
            "       --target <host|tenon|windows>: 目标平台（默认 host = Linux 宿主语义，回归用；\n"
            "                        tenon = Tenon 内核用户态：入口不读栈上 argc/argv、\n"
            "                        退出走 SYS_EXIT(28)、控制台输出走 SYS_MORTISE_WRITE(11)；\n"
            "                        windows = PE32+ 可执行（仅 --elf；入口与退出经 KERNEL32\n"
            "                        的 ExitProcess / GetStdHandle / WriteFile，其余产物模式拒绝）\n"
            "       --bounds-check: 数组下标越界检查（调试用，默认关闭）\n"
            "       --check-leaks : 退出时报告未释放堆块（调试用，默认关闭）\n"
            "       --nil-check  : 解引用空指针时打印行号并 exit 139（调试用，默认关闭；仅可执行单元）\n"
            "       --gc   : 死代码消除（**可执行单元默认开启**）：删除从 main 不可达的顶层函数、\n"
            "                其它输入文件从未提及的类/枚举/接口，以及可达类里未使用的 private 方法/转换/字段；\n"
            "                库单元保留全部导出\n"
            "       --no-gc: 关闭死代码消除（保留全部函数/类/方法）\n"
            "       --no-icf: 关闭汇编文本层的函数体去重（ICF；程序单元默认开启，\n"
            "                 合并规范化后同形的函数体/方法体；-g 时自动跳过）\n"
            "       --no-opt: 关闭汇编文本层的窥孔优化（默认开启：删冗余 mov/push/pop、\n"
            "                 转发存储→装载、删不可达指令；-g 时自动跳过）\n"
            "       --prefer-source: 源码提供方优先于已安装的 .lib（含元数据 unit 行记录的源文件）\n"
            "       --warnings: 语言警告（未使用变量/import、未使用私有成员/文件局部函数、不可达代码、非 void 缺 return；默认关闭）\n"
            "       --warnings-as-errors: 警告视为错误（隐含 --warnings；退出码 1）\n"
            "       --heap-size: 堆硬上限字节数（省略/0 = 不限制，由 OS 资源决定；显式范围 [65536, 1GiB]）\n"
            "       -g / --debug: 产出调试行号（.file/.loc；内置汇编器写 DWARF .debug_line）\n"
            "       --edition <整数>: 语言 edition（默认 1；支持 1 与旧别名 2026；源按 edition 选择语义，规范 §18）\n"
            "       --version: 打印工具链标识（mortisec <版本> / abi / edition / commit / target；构建工具解析用）\n"
            "       -o/--output <out>: 输出路径（默认 stdout；子命令 build/obj/shared 未给 -o 时\n"
            "                         默认写到输入文件旁边的 <stem>.elf/.o/.so）\n", prog);
}

/* 读自身可执行路径（/proc/self/exe 优先，取不到时退回 argv[0]） */
static int self_path(char *out, size_t n, const char *argv0)
{
    ssize_t k = readlink("/proc/self/exe", out, n - 1);
    if (k > 0) { out[k] = '\0'; return 0; }
    if (argv0 && strchr(argv0, '/')) { snprintf(out, n, "%s", argv0); return 0; }
    return -1;
}

/* 该标识符是否在「其它输入文件」里以完整单词出现过（`--gc` 类裁剪的保守判据） */
static char *g_gc_texts[MC_MAX_INPUTS];
static const char *g_gc_paths[MC_MAX_INPUTS];
static int g_gc_nfiles = 0;

/* 位置 `at` 是否落在**注释或字符串字面量**里（从文件头单遍扫描到 `at`，只在 GC 期跑一次）
 * 只判断「是否在注释/字符串内」，不区分是注释还是字符串 */
static int pos_in_comment_or_string(const char *text, const char *at)
{
    int in_block = 0, in_line = 0, in_str = 0, in_char = 0, esc = 0;
    for (const char *p = text; p < at; p++) {
        if (esc) { esc = 0; continue; }
        if (in_line) { if (*p == '\n') in_line = 0; continue; }
        if (in_block) { if (p[0] == '*' && p[1] == '/') { in_block = 0; p++; } continue; }
        if (in_str) {
            if (*p == '\\') esc = 1;
            else if (*p == '"') in_str = 0;
            continue;
        }
        if (in_char) {
            if (*p == '\\') esc = 1;
            else if (*p == '\'') in_char = 0;
            continue;
        }
        if (p[0] == '/' && p[1] == '/') { in_line = 1; p++; continue; }
        if (p[0] == '/' && p[1] == '*') { in_block = 1; p++; continue; }
        if (*p == '"') { in_str = 1; continue; }
        if (*p == '\'') { in_char = 1; continue; }
    }
    return in_line || in_block || in_str || in_char;
}

/* 在 `text` 里找独立标识符 `name`（两侧非标识符字符）
 *
 * **注释与字符串字面量里的出现不算引用**：类裁剪按原始源文本 `strstr` 时，注释里写到某个
 * 类名就让该类被当成「被引用」而**保留**，产物显著变大
 * 实测：给 `util/collection.mortise` 加一行提到 `List<T>` 与 `IntList` 的注释，
 * 不 import 它的 `examples/wordcount.mortise` 产物从 25 540 B 涨到 34 406 B；17 行注释涨到
 * 56 145 B（`test-size` 门禁失败） */
static int ident_mentioned_in_text(const char *text, const char *name)
{
    size_t nl = strlen(name);
    const char *p = text;
    while ((p = strstr(p, name)) != NULL) {
        int lb = (p == text) || !(isalnum((unsigned char)p[-1]) || p[-1] == '_');
        const char *q = p + nl;
        int rb = !*q || !(isalnum((unsigned char)*q) || *q == '_');
        if (lb && rb && !pos_in_comment_or_string(text, p)) return 1;
        p += nl;
    }
    return 0;
}

/* 同一文件判定：调用方给的路径可能带不同相对前缀（../stdlib/... vs stdlib/...）
 * basename 相同即视为同一文件；不同时类名在自己文件里出现会被当成「其它文件提及」，
 * 整个类保下来（实测：Instant 因此未被裁剪，wordcount --stdlib +13 KB） */
static int gc_same_file(const char *a, const char *b)
{
    if (!a || !b) return 0;
    if (strcmp(a, b) == 0) return 1;
    const char *ba = strrchr(a, '/');
    const char *bb = strrchr(b, '/');
    if (ba && bb && strcmp(ba, bb) == 0) return 1;
    return 0;
}

/* live_files：本单元里**确实会发射代码**的文件（有保留的顶层函数/类）
 * 文本提及只在这些文件里算数——新加库文件提到 socket/co 的类
 * 就会把那些类在**每个**程序里都保留下来（实测 coio 让 wordcount --stdlib 从 33 KB 涨到 199 KB） */
static const char *const *g_gc_live_files = NULL;
static int g_gc_nlive_files = 0;

static int class_name_mentioned_elsewhere(const char *name, const char *own_file)
{
    for (int i = 0; i < g_gc_nfiles; i++) {
        if (gc_same_file(g_gc_paths[i], own_file)) continue;
        if (!g_gc_texts[i]) continue;
        if (!ident_mentioned_in_text(g_gc_texts[i], name)) continue;
        /* 只在「活文件」里提及才算：活文件为空（还没走到定点）时按旧行为放行 */
        if (g_gc_nlive_files == 0) return 1;
        for (int j = 0; j < g_gc_nlive_files; j++)
            if (gc_same_file(g_gc_live_files[j], g_gc_paths[i])) return 1;
    }
    return 0;
}

static void gc_load_texts(const char **paths, int n)
{
    g_gc_nfiles = 0;
    for (int i = 0; i < n && i < 64; i++) {
        FILE *f = fopen(paths[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz <= 0 || sz > 8 * 1024 * 1024) { fclose(f); continue; }
        char *buf = (char *)malloc((size_t)sz + 1);
        if (!buf) { fclose(f); continue; }
        size_t rd = fread(buf, 1, (size_t)sz, f);
        fclose(f);
        buf[rd] = '\0';
        g_gc_texts[g_gc_nfiles] = buf;
        g_gc_paths[g_gc_nfiles] = paths[i];
        g_gc_nfiles++;
    }
}

/* --gc 的通达性判定辅助：类保留判据与「方法名也算根」共用一个函数，两处判据不漂移 */
static int name_in_keep(const char *const *keep, int nkeep, const char *name)
{
    if (!name) return 0;
    for (int i = 0; i < nkeep; i++)
        if (keep[i] && strcmp(keep[i], name) == 0) return 1;
    return 0;
}

/* 类是否被保留（外部类 / 泛型特化类 / 本文件声明 / 所在文件还有保留函数 / 名字被别的文件提及） */
static int class_is_kept(const struct mc_class *c, const char *entry_file,
                         const char *const *live_files, int nlive)
{
    const char *own = c->base.src_file;
    if (c->base.is_external || !c->name || strchr(c->name, '$')) return 1;
    /* 静态调用边保留声明类（即使类从未实例化）：sema 已在解析 `C.m()` 时标记静态方法 used */
    for (const struct mc_node *m = c->members; m; m = m->next)
        if (m->kind == MCN_METHOD && ((const struct mc_member *)m)->is_static &&
            ((const struct mc_member *)m)->used)
            return 1;
    if (!own || (entry_file && strcmp(own, entry_file) == 0)) return 1;
    for (int i = 0; i < nlive; i++)
        if (strcmp(live_files[i], own) == 0) return 1;
    return class_name_mentioned_elsewhere(c->name, own);
}

/* --gc：可执行单元里删除从 main 不可达的顶层函数（namespace 级函数；类方法/虚表不动）
 * 只对 --elf 程序单元生效；库单元（--obj/--shared）保留全部导出函数
 *
 * **类方法调用的顶层函数也算根**：调用边的 caller_name 是函数/方法短名（类方法记 bump，非 C.bump），keep 表里放的是顶层函数名，「可达类的方法调用同文件顶层函数」这条边在 caller 侧
 * 匹配不上 ⇒ 函数被裁，产物里留下未定义的 call（实测：DeskWin::openLayer 调 addrOf，
 * 产物 elf assemble failed: undefined symbol）
 * 做法：先收集保留的类，把方法名并入 keep_names，再跑函数可达性定点推导
 */
/* ---- --gc 的保留集合（**声明级**精确 + 名字级兜底） ----
 *
 * 顶层函数重载后，只按名字保留会让一次 print(x) 调用保住全部 print 重载（实测 stdlib 产物 +40KB）
 * 两套集合并用：
 *   keep_decls[]  精确集合：根（main / spawnThread 文本扫描），以及**选中声明**的调用边的
 *                 callee（mc_call_edge 带 callee_file + callee_loc，kind == "function"）
 *   keep_names[]  名字级兜底：保留类的方法名（方法调用者按名字匹配），以及方法/构造器
 *                 callee 的名字（沿用旧行为，只影响顶层函数同名时的保守保留）
 * 顶层函数被裁 ⇔ 既不在精确集合，名字也不在名字集合 */

/* 该顶层函数声明是否已在精确集合里 */
static int gc_decl_kept(const struct mc_node *n, const struct mc_node *const *decls, int nd)
{
    for (int i = 0; i < nd; i++)
        if (decls[i] == n) return 1;
    return 0;
}

/* (file, loc) 是否指向某个顶层函数声明的**声明位置**（调用边的 callee 盖章） */
static int gc_decl_is_at(const struct mc_node *n, const char *file, mc_src_loc loc)
{
    if (!n || n->kind != MCN_METHOD || !n->src_file || !file || loc.line == 0) return 0;
    if (n->src_file != file && strcmp(n->src_file, file) != 0) return 0;
    return n->loc.line == loc.line && n->loc.col == loc.col;
}

/* 按调用边给的 (file, loc) 找顶层函数声明节点；找不到（外部/内建函数）返回 NULL */
/* 泛型实例：按符号名定位（同一调用点的多个实例共用 loc，只能靠名字区分） */
static const struct mc_node *gc_find_fn_by_sym(const struct mc_node *root, const char *sym)
{
    if (!sym || !*sym) return NULL;
    for (const struct mc_node *k = root; k; k = k->next) {
        if (k->kind != MCN_METHOD) continue;
        const struct mc_member *m = (const struct mc_member *)k;
        const char *s = (m->symname && m->symname[0]) ? m->symname : m->name;
        if (s && strcmp(s, sym) == 0) return k;
    }
    return NULL;
}

static const struct mc_node *gc_find_fn_decl(const struct mc_node *root, const char *file, mc_src_loc loc)
{
    for (const struct mc_node *n = root; n; n = n->next)
        if (gc_decl_is_at(n, file, loc)) return n;
    return NULL;
}

/* 顶层函数保留：只认精确声明集合
 * call edge 带 (callee_file, callee_loc)，重载按声明区分
 * main / export / spawnThread 根均进入精确集合 */
static int gc_fn_kept(const struct mc_node *n, const struct mc_node *const *decls, int nd,
                      const char *const *names, int nn)
{
    (void)names;
    (void)nn;
    return gc_decl_kept(n, decls, nd);
}

static int prune_unused_top_functions(struct mc_node **phead, const char *entry_file)
{
    struct mc_node *root = *phead;
    const char *keep_names[4096];
    int nkeep_names = 0;
    const struct mc_node *keep_decls[4000];
    int nkeep_decls = 0;
    int dropped = 0;
    const struct mc_node *main_decl = NULL;
    for (const struct mc_node *n = root; n; n = n->next)
        if (n->kind == MCN_METHOD && ((const struct mc_member *)n)->name &&
            strcmp(((const struct mc_member *)n)->name, "main") == 0) {
            main_decl = n;
            break;
        }
    if (!main_decl) return 0;   /* 找不到 main（库单元）→ 不裁剪 */
    keep_names[nkeep_names++] = ((const struct mc_member *)main_decl)->name;
    keep_decls[nkeep_decls++] = main_decl;   /* 根：main 自身（精确） */

    /* export 顶层函数是额外根：外部汇编/C 可按简单名调用 */
    for (const struct mc_node *n = root; n && nkeep_decls < 4000; n = n->next)
        if (n->kind == MCN_METHOD && ((const struct mc_member *)n)->is_export &&
            !gc_decl_kept(n, keep_decls, nkeep_decls))
            keep_decls[nkeep_decls++] = n;

    /* 线程入口是额外的根：sys::spawnThread(worker) 里的 worker 非普通调用，
     * 调用边收集覆盖不到它，不显式保留会当死代码裁掉（产物里 lea 指向不存在的符号）
     * 用文本扫描（与类裁剪同一风格）：spawnThread(之后的标识符一律保留 */
    for (int i = 0; i < g_gc_nfiles; i++) {
        const char *t = g_gc_texts[i];
        if (!t) continue;
        const char *p2 = t;
        while ((p2 = strstr(p2, "spawnThread")) != NULL) {
            p2 += 11;
            while (*p2 == ' ' || *p2 == '\t') p2++;
            if (*p2 != '(') continue;
            p2++;
            while (*p2 == ' ' || *p2 == '\t' || *p2 == '\n' || *p2 == '\r') p2++;
            const char *st = p2;
            while (isalnum((unsigned char)*p2) || *p2 == '_') p2++;
            size_t len = (size_t)(p2 - st);
            if (len == 0 || len >= 256) continue;
            char fname[256];
            memcpy(fname, st, len);
            fname[len] = '\0';
            /* 文本扫描拿不到签名：同名的顶层函数**全部**精确保留（spawnThread(worker) 的实参） */
            for (const struct mc_node *fn = root; fn && nkeep_decls < 4000; fn = fn->next)
                if (fn->kind == MCN_METHOD && ((const struct mc_member *)fn)->name &&
                    strcmp(((const struct mc_member *)fn)->name, fname) == 0 &&
                    !gc_decl_kept(fn, keep_decls, nkeep_decls))
                    keep_decls[nkeep_decls++] = fn;
        }
    }

    /* 保留类的方法名也是根：此时还没做类裁剪，凡 class_is_kept 为真的类，
     * 其方法体一定会发射，方法里调到的顶层函数就要保留 */
    /* ---- 统一不动点：方法根 + 调用闭包 + 类文件收敛 ----
     *
     * 三个互相依赖的量：
     *   keep_decls[]/keep_names[] 被保留的顶层函数声明（精确）与方法名（兜底）
     *   live_files[] 被保留的函数/类所在文件（决定哪些类被视为"可达文件"）
     *   class_is_kept 依赖 live_files，而保留类的方法名又要进 keep_names —— 循环依赖
     *
     * 单趟会漏；实测：`net.mortise` 的 `TcpConn` 只被同文件的 `httpGet` 用，而 `httpGet` 由 main
     * 调用、是保留的；但 `net.mortise` 作为库文件没有保留的顶层函数，第一趟不在 live_files
     * ⇒ TcpConn 判可裁 ⇒ 它的方法名没进 keep ⇒ 它调用的 `tsys::socketListen` 也被裁
     * ⇒ 产物 `undefined symbol` / `cannot resolve class`
     *
     * 三件事放进同一个 while，任何一项变化再走一轮，直到完全稳定
     * 函数调用边**声明精确**（call edge 的 callee_file/callee_loc 指向被选中的重载），方法名/方法边按名字 */
    const char *live_files[64];
    int nlive = 0;
    int fixpoint = 1;
    while (fixpoint) {
        fixpoint = 0;

        /* (a) 已保留的函数所在文件 → live_files */
        for (const struct mc_node *k = root; k && nlive < 64; k = k->next) {
            if (k->kind != MCN_METHOD || !k->src_file) continue;
            if (!gc_fn_kept(k, keep_decls, nkeep_decls, keep_names, nkeep_names)) continue;
            int dup = 0;
            for (int i = 0; i < nlive && !dup; i++)
                if (strcmp(live_files[i], k->src_file) == 0) dup = 1;
            if (!dup) { live_files[nlive++] = k->src_file; fixpoint = 1; }
        }

        /* (b) 保留类：其文件进 live_files，其方法名进 keep */
        for (const struct mc_node *k = root; k && nkeep_names < 4000; k = k->next) {
            if (k->kind != MCN_CLASS) continue;
            const struct mc_class *ck = (const struct mc_class *)k;
            g_gc_live_files = live_files; g_gc_nlive_files = nlive;
            if (!class_is_kept(ck, entry_file, live_files, nlive)) continue;
            if (ck->base.src_file) {
                int dup = 0;
                for (int i = 0; i < nlive && !dup; i++)
                    if (strcmp(live_files[i], ck->base.src_file) == 0) dup = 1;
                if (!dup && nlive < 64) { live_files[nlive++] = ck->base.src_file; fixpoint = 1; }
            }
            /* 类成员挂在 mc_class::members 上（不在顶层链里）；成员名进**名字集合**（调用者匹配用）
             *
             * 构造器/析构器/transform/from 也要进：它们的方法体一样会发射，里面的调用同样
             * 要算「保留类的调用边」；只收 MCN_METHOD 时，构造器里调用的顶层函数会被当死代码裁掉
             * （实测 PollLoop 构造器里的 epoll_create1 包装函数 → assemble undefined symbol） */
            for (const struct mc_node *m = ck->members; m; m = m->next) {
                if (m->kind != MCN_METHOD && m->kind != MCN_OVERRIDE &&
                    m->kind != MCN_CONSTRUCTOR && m->kind != MCN_DESTRUCTOR &&
                    m->kind != MCN_TRANSFORM && m->kind != MCN_FROM) continue;
                const char *nm = (m->kind == MCN_OVERRIDE)
                                   ? ((const struct mc_override *)m)->name
                                   : ((const struct mc_member *)m)->name;
                if ((!nm || !nm[0]) && m->kind == MCN_CONSTRUCTOR) nm = "<ctor>";
                if ((!nm || !nm[0]) && m->kind == MCN_DESTRUCTOR) nm = "<dtor>";
                if (!nm || !nm[0] || name_in_keep(keep_names, nkeep_names, nm)) continue;
                if (nkeep_names >= 4000) break;
                keep_names[nkeep_names++] = nm;
                fixpoint = 1;
            }
        }

        /* (c) 调用闭包（函数边**声明精确**，方法/构造器边名字级）
         *   - 调用者：自身是已保留的顶层函数声明（精确），或名字在名字集合里（类方法 / 兜底）
         *   - 被调 kind == "function"：按 call edge 的 (callee_file, callee_loc) 精确保留**选中的那个**重载
         *     找不到（外部库函数 / 内建 sys::*）→ 不需要发射，忽略
         *   - 被调是方法/构造器：名字进名字集合（沿用旧行为，只影响顶层函数同名的保守保留） */
        for (const struct mc_call_edge *e = mc_sema_call_edges(); e; e = e->next) {
            if (!e->caller_name || !e->callee_name) continue;
            int caller_kept = 0;
            if (e->caller_file && e->caller_loc.line) {
                for (int i = 0; i < nkeep_decls; i++)
                    if (gc_decl_is_at(keep_decls[i], e->caller_file, e->caller_loc)) { caller_kept = 1; break; }
            }
            if (!caller_kept && name_in_keep(keep_names, nkeep_names, e->caller_name)) {
                /* 名字级兜底只对**本单元确实会发射方法体**的文件生效：方法名会撞名
                 * （HttpConn.fill 与别的类的 fill），只看名字会把不相干文件的整个库拉进来 */
                int file_live = 0;
                if (e->caller_file)
                    for (int i = 0; i < nlive; i++)
                        if (live_files[i] && strcmp(live_files[i], e->caller_file) == 0) { file_live = 1; break; }
                if (file_live) caller_kept = 1;
            }
            if (!caller_kept) continue;
            if (e->kind && strcmp(e->kind, "function") == 0) {
                const struct mc_node *cal = NULL;
                if (e->callee_name && strchr(e->callee_name, '$'))
                    cal = gc_find_fn_by_sym(root, e->callee_name);
                if (!cal) cal = gc_find_fn_decl(root, e->callee_file, e->callee_loc);
                if (cal && !gc_decl_kept(cal, keep_decls, nkeep_decls) && nkeep_decls < 4000) {
                    keep_decls[nkeep_decls++] = cal;
                    fixpoint = 1;
                }
            } else {
                if (name_in_keep(keep_names, nkeep_names, e->callee_name)) continue;
                if (nkeep_names >= 4000) break;
                keep_names[nkeep_names++] = strdup(e->callee_name);
                fixpoint = 1;
            }
        }
    }

    struct mc_node *prev = NULL, *n = root;
    while (n) {
        struct mc_node *next = n->next;
        int drop = 0;
        if (n->kind == MCN_METHOD) {
            /* 顶层函数：不在精确集合且名字也不在名字集合 → 可裁 */
            if (!gc_fn_kept(n, keep_decls, nkeep_decls, keep_names, nkeep_names)) drop = 1;
        }
        if (drop) {
            if (prev) prev->next = next; else root = next;
            n->next = NULL;
            dropped++;
        } else {
            prev = n;
        }
        n = next;
    }

    /* 类裁剪：删除在其它输入文件里从未被提及的类/枚举/接口
     * 判据是「文本是否出现该标识符」，非语义可达性（语义路径太多，漏标一个就静默裁掉
     * 仍在使用的类）；自己声明所在的文件不算提及；永不可裁 */
    /* 类→类依赖的闭包：一个保留的类，其成员体里可能 `new` 另一个类（DeskWin 的构造器 new
     * DeskPalette）；只看「本文件还有保留的顶层函数」与「名字被别的文件提及」两条都不覆盖这条边
     * ⇒ DeskPalette 被裁，而 DeskWin 的构造器仍在发射，codegen 报
     * `cannot resolve class in new DeskPalette`
     * 做法：**保留类的源文件并入 live_files**，再迭代到定点（同文件里的类一并保留） */
    {
        int changed_cls = 1;
        while (changed_cls) {
            changed_cls = 0;
            for (const struct mc_node *k = root; k && nlive < 64; k = k->next) {
                if (k->kind != MCN_CLASS) continue;
                const struct mc_class *ck = (const struct mc_class *)k;
                g_gc_live_files = live_files; g_gc_nlive_files = nlive;
                if (!class_is_kept(ck, entry_file, live_files, nlive)) continue;
                if (!ck->base.src_file) continue;
                int dup = 0;
                for (int i = 0; i < nlive && !dup; i++)
                    if (strcmp(live_files[i], ck->base.src_file) == 0) dup = 1;
                if (!dup && nlive < 64) { live_files[nlive++] = ck->base.src_file; changed_cls = 1; }
            }
        }
    }

    /* 闭包补完后 live_files 可能新增文件，那些文件里的类也要保留 —— 再迭代到定点
     * 不迭代时「库文件里的类只在库内部互相 new」会被裁（实测：net 库里 TcpConn 只被 httpGet 用，
     * httpGet 是保留的 ⇒ 文件进 live_files，但 live_files 若在闭包之前定下，TcpConn 仍被裁，
     * codegen 报 cannot resolve class） */
    {
        int again = 1;
        while (again) {
            again = 0;
            for (const struct mc_node *k = root; k && nlive < 64; k = k->next) {
                if (k->kind != MCN_CLASS) continue;
                const struct mc_class *ck = (const struct mc_class *)k;
                g_gc_live_files = live_files; g_gc_nlive_files = nlive;
                if (!class_is_kept(ck, entry_file, live_files, nlive)) continue;
                if (!ck->base.src_file) continue;
                int dup = 0;
                for (int i = 0; i < nlive && !dup; i++)
                    if (strcmp(live_files[i], ck->base.src_file) == 0) dup = 1;
                if (!dup && nlive < 64) { live_files[nlive++] = ck->base.src_file; again = 1; }
            }
        }
    }
    prev = NULL;
    n = root;
    while (n) {
        struct mc_node *next = n->next;
        int drop = 0;
        if (n->kind == MCN_CLASS &&
            !class_is_kept((const struct mc_class *)n, entry_file, live_files, nlive))
            drop = 1;
        if (drop) {
            if (prev) prev->next = next; else root = next;
            n->next = NULL;
            dropped++;
        } else {
            prev = n;
        }
        n = next;
    }
    *phead = root;   /* 头部被删时同步更新调用方的 root */
    return dropped;
}

/* --gc：类成员裁剪
 * 判据为 sema 的 used 标记（与 --warnings 同源）
 * 删除：private 方法、非枚举 private transform/from、未标记 used 的带参构造器、无初值且未标记 used 的字段
 * 不删：override、析构器、无参构造器、枚举构造器、抽象方法、有初值字段
 * 方法进虚表，仅 private 按 used 裁；字段布局在裁剪后重算
 * 外部类与泛型特化类跳过；泛型声明类照常裁剪
 * 仅用于可执行单元 + --gc；库单元保留全部成员 */
static int prune_unused_class_members(struct mc_node *root)
{
    int dropped = 0;
    for (struct mc_node *n = root; n; n = n->next) {
        if (n->kind != MCN_CLASS) continue;
        struct mc_class *c = (struct mc_class *)n;
        if (c->base.is_external) continue;
        if (c->name && strchr(c->name, '$')) continue;   /* 泛型特化实例（防御；正常不在 root 链） */
        int is_enum = (c->ckind == MCK_ENUM);
        struct mc_node *prev = NULL, *m = c->members;
        while (m) {
            struct mc_node *next = m->next;
            int drop = 0;
            if (m->kind == MCN_METHOD) {
                const struct mc_member *f = (const struct mc_member *)m;
                if (f->access == MA_PRIVATE && f->body && !f->used) drop = 1;
            } else if (m->kind == MCN_CONSTRUCTOR) {
                const struct mc_member *f = (const struct mc_member *)m;
                /* 无参构造器不动：字段初始化式合成/隐式 super() 会隐式使用它
                 * 带形参的未调用构造器可安全删（new/super/construct/throw 已标 used） */
                if (!is_enum && f->params && f->body && !f->used) drop = 1;
            } else if (!is_enum && (m->kind == MCN_FROM || m->kind == MCN_TRANSFORM)) {
                const struct mc_member *f = (const struct mc_member *)m;
                if (f->access == MA_PRIVATE && f->body && !f->used) drop = 1;
            } else if (m->kind == MCN_FIELD) {
                const struct mc_member *f = (const struct mc_member *)m;
                if (!f->used && !f->init) drop = 1;
            }
            if (drop) {
                if (prev) prev->next = next; else c->members = next;
                m->next = NULL;
                dropped++;
            } else {
                prev = m;
            }
            m = next;
        }
    }
    return dropped;
}

/* `mortise run <入口.mor> [-- 程序参数...]`：fork 自身编译成临时 ELF → 执行 → 透传退出码 → 清理
 * 返回程序退出码（>128 表示被信号终止，128+signo，与 shell 惯例一致）
 * 默认追加 `--stdlib`：本仓库布局下（`compiler/build/mortisec` → `stdlib/mortise`），
 * `mortise run examples/wordcount.mortise -- file` 不需额外参数
 * 显式给出 `--stdlib` 时不再追加；找不到目录时保持原行为（编译错误照常报出） */
static void run_auto_stdlib(char *out, size_t n, const char *me)
{
    out[0] = '\0';
    if (!me || !me[0]) return;
    char dir[4096];
    snprintf(dir, sizeof dir, "%s", me);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    *slash = '\0';
    int w = snprintf(out, n, "%s/../../stdlib/mortise", dir);
    if (w < 0 || (size_t)w >= n) { out[0] = '\0'; return; }
    struct stat st;
    if (stat(out, &st) != 0 || !S_ISDIR(st.st_mode)) out[0] = '\0';
}

static int cli_run(int argc, char **argv)
{
    int sep = -1;
    for (int i = 2; i < argc; i++)
        if (strcmp(argv[i], "--") == 0) { sep = i; break; }
    int ncompile = (sep < 0 ? argc : sep);
    if (ncompile < 3) {
        fprintf(stderr, "error: 'mortise run' needs an entry file: mortise run <入口.mor> [-- 程序参数...]\n");
        return 2;
    }
    char tmpl[] = "/tmp/mortise-run-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) { fprintf(stderr, "error: cannot create temp file for 'run'\n"); return 2; }
    close(fd);
    char elfpath[4096];
    snprintf(elfpath, sizeof elfpath, "%s.elf", tmpl);
    unlink(tmpl);

    char me[4096];
    if (self_path(me, sizeof me, argv[0]) != 0) {
        fprintf(stderr, "error: cannot locate own executable for 'run'\n");
        return 2;
    }
    char *cargv[160];
    static char autostdlib[4096];
    int cn = 0;
    cargv[cn++] = argv[0];
    cargv[cn++] = (char *)"--elf";
    int user_stdlib = 0;
    for (int i = 2; i < ncompile && cn < 148; i++) {
        cargv[cn++] = argv[i];
        if (strcmp(argv[i], "--stdlib") == 0) user_stdlib = 1;
    }
    if (!user_stdlib) {
        run_auto_stdlib(autostdlib, sizeof autostdlib, me);
        if (autostdlib[0]) {
            cargv[cn++] = (char *)"--stdlib";
            cargv[cn++] = autostdlib;
        }
    }
    cargv[cn++] = (char *)"-o";
    cargv[cn++] = elfpath;
    cargv[cn] = NULL;
    pid_t pid = fork();
    if (pid == 0) { execv(me, cargv); _exit(127); }
    if (pid < 0) { fprintf(stderr, "error: fork failed for 'run'\n"); return 2; }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) { fprintf(stderr, "error: wait failed for 'run'\n"); return 2; }
    int crc = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 1);
    if (crc != 0) { unlink(elfpath); return crc; }

    char *pargv[40];
    int pn = 0;
    pargv[pn++] = elfpath;
    for (int i = sep + 1; sep >= 0 && i < argc && pn < 38; i++) pargv[pn++] = argv[i];
    pargv[pn] = NULL;
    chmod(elfpath, 0755);
    pid = fork();
    if (pid == 0) { execv(elfpath, pargv); _exit(127); }
    if (pid < 0) { unlink(elfpath); return 2; }
    if (waitpid(pid, &st, 0) < 0) { unlink(elfpath); return 2; }
    int prc = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 1);
    unlink(elfpath);
    return prc;
}

/* --deps-json：imports（每条的 file / path / kind / line / unit / member）
 * 供构建工具按文件做依赖解析；unit 下标即 files 数组下标 */
static const char *import_kind_name(int kind)
{
    if (kind == MCN_IMPORT_SIMPLE) return "simple";
    if (kind == MCN_IMPORT_NS) return "ns";
    if (kind == MCN_IMPORT_STAR2) return "star2";
    return "?";
}

/* --deps-json 用：JSON 字符串（转义 " \\ 与控制字符） */
static void print_json_string(FILE *out, const char *s)
{
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
            case '"': fputs("\\\"", out); break;
            case '\\': fputs("\\\\", out); break;
            case '\n': fputs("\\n", out); break;
            case '\r': fputs("\\r", out); break;
            case '\t': fputs("\\t", out); break;
            default:
                if (*p < 0x20) fprintf(out, "\\u%04x", *p);
                else fputc(*p, out);
        }
    }
    fputc('"', out);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "run") == 0) return cli_run(argc, argv);
    {
        int r = cli_subcommand(argc, argv);
        if (r == -1) return 0;
        if (r == -2) return 2;
    }
    /* 用法：mortisec [--parse|--check|--emit|--elf] [-o <out>] <file.mortise>...
     * 可传多个源文件（**多文件合并编译**成一个编译单元）；`-o` 把输出写入文件（默认 stdout）
     * `--lib <文件|名字>` 读入库对象文件的 `.mortise` 元数据作为外部声明表（规范 15.4 阶段 2） */
    int parse_mode = 0, symbols_json_mode = 0, refs_json_mode = 0, refs_doc_only = 0, tokens_json_mode = 0, deps_json_mode = 0, check_mode = 0, emit_mode = 0, elf_mode = 0, obj_mode = 0;
    int shared_mode = 0;   /* ET_DYN 共享对象（规范 15.4.3 的 `.lib` 产物形态） */
    int freestanding = 0;   /* --freestanding：强制库单元码生 + 运行时引用检查 */
    int diagnostics_json_mode = 0;   /* --diagnostics-json：诊断以 JSON 输出到 stdout（隐含 --check） */
    int bounds_check = 0;
    /* 目标平台（`--target`）：host = Linux 宿主（默认，回归用）；tenon = Tenon 内核用户态
     * 只影响入口/退出/运行时错误输出的少量汇编，语言语义与产物主体不变 */
    int target = MC_TARGET_HOST;
    int edition = MC_DEFAULT_EDITION;   /* --edition：语言 edition（规范 §18） */
    int check_leaks = 0;   /* --check-leaks：退出时报告未释放堆块（调试） */
    int nil_check = 0;     /* --nil-check：解引用空指针时打印行号并 exit 139（调试） */
    int warnings = 0;       /* --warnings：语言警告（未使用变量/import/私有成员/文件局部函数、不可达代码、非 void 缺 return） */
    int warnings_as_errors = 0;   /* --warnings-as-errors：警告视为错误（退出码 1） */
    g_prefer_source = 0;          /* --prefer-source：源码优先于 .lib（含元数据 unit 行） */
    long heap_size = 0;         /* --heap-size：堆硬上限；0 = 不限制，按需向 OS 扩展 */
    int debug_info = 0;     /* -g / --debug：产出 .file/.loc（DWARF .debug_line） */
    int gc_functions = 1;   /* 可执行单元默认做死代码消除；--no-gc 关闭（库单元不受影响） */
    int icf = 1;            /* 汇编文本层函数体去重（ICF）：程序单元默认开启；--no-icf 关闭 */
    int opt = 1;            /* 汇编文本层窥孔优化：默认开启；--no-opt 关闭 */
    const char *inputs[MC_MAX_INPUTS];
    int ninputs = 0;
    const char *libs[MC_MAX_LIBS];
    int nlibs = 0;
    const char *libdirs[16];
    const char *syslibdir = "/sys/lib";   /* 规范 15.4.2 ②：系统库目录 */
    int nlibdirs = 0;
    const char *outpath = NULL;
    /* --stdlib：追加该目录（递归）全部 *.mortise 作为输入；可重复给出 ——
     * 平台库（如 tenon 的 mortise.tenon.*）与语言标准库分处不同目录时需要并列 */
    const char *stdlib_dirs[8];
    int nstdlib_dirs = 0;
    const char *stdlib_dir = NULL;   /* 第一个 --stdlib（--deps-json 输出用） */
    int any_mode = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--version") == 0) { print_version(MC_DEFAULT_EDITION); return 0; }
        if (strcmp(a, "--parse") == 0) { parse_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--symbols-json") == 0) { symbols_json_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--refs-json") == 0) { refs_json_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--refs-doc-only") == 0) { refs_doc_only = 1; any_mode = 1; }
        else if (strcmp(a, "--tokens-json") == 0) { tokens_json_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--deps-json") == 0) { deps_json_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--check") == 0) { check_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--diagnostics-json") == 0) { diagnostics_json_mode = 1; check_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--emit") == 0) { emit_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--elf") == 0) { elf_mode = 1; any_mode = 1; }
        else if (strcmp(a, "--obj") == 0) { obj_mode = 1; any_mode = 1; }   /* ET_REL 目标文件（库单元 / 可链接单元） */
        else if (strcmp(a, "--shared") == 0) { shared_mode = 1; any_mode = 1; }   /* ET_DYN 共享对象（`.lib` 形态，规范 15.4.3） */
        else if (strcmp(a, "--freestanding") == 0) freestanding = 1;   /* 强制库单元码生（仅 --obj / --emit） */
        else if (strcmp(a, "--bounds-check") == 0) bounds_check = 1;   /* 数组下标越界检查（调试） */
        else if (strcmp(a, "--target") == 0) {
            /* 目标平台：host（默认，Linux 宿主语义，测试用）/ tenon（Tenon 内核用户态） */
            if (i + 1 >= argc) { fprintf(stderr, "--target requires 'host' or 'tenon'\n"); return 2; }
            const char *tv = argv[++i];
            if (strcmp(tv, "tenon") == 0) target = MC_TARGET_TENON;
            else if (strcmp(tv, "host") == 0) target = MC_TARGET_HOST;
            else if (strcmp(tv, "windows") == 0) target = MC_TARGET_WINDOWS;
            else { fprintf(stderr, "unknown --target '%s' (expected 'host', 'tenon' or 'windows')\n", tv); return 2; }
        }
        else if (strcmp(a, "--edition") == 0) {
            /* --edition：语言 edition（规范 §18.2）；接受整数与旧别名 2026→1 */
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --edition requires a value (supported: %d)\n", MC_DEFAULT_EDITION);
                return 2;
            }
            const char *ev = argv[++i];
            int resolved = 0;
            if (!mc_edition_resolve(ev, &resolved)) {
                fprintf(stderr, "error: unknown edition '%s' (supported: %d)\n", ev, MC_DEFAULT_EDITION);
                return 2;
            }
            edition = resolved;
            mc_current_edition = edition;
        }
        else if (strcmp(a, "--check-leaks") == 0) check_leaks = 1;     /* 退出时检查未释放堆块（调试） */
        else if (strcmp(a, "--nil-check") == 0) nil_check = 1;         /* 解引用空指针检查（调试） */
        else if (strcmp(a, "--gc") == 0) gc_functions = 1;            /* 死代码消除（默认开） */
        else if (strcmp(a, "--no-gc") == 0) gc_functions = 0;         /* 关闭死代码消除 */
        else if (strcmp(a, "--no-icf") == 0) icf = 0;          /* 关闭函数体去重（ICF；程序单元默认开） */
        else if (strcmp(a, "--no-opt") == 0) opt = 0;          /* 关闭窥孔优化（默认开） */
        else if (strcmp(a, "--warnings") == 0) warnings = 1;           /* 语言警告（默认关闭，不影响退出码） */
        else if (strcmp(a, "--warnings-as-errors") == 0) { warnings = 1; warnings_as_errors = 1; }
        else if (strcmp(a, "--prefer-source") == 0) g_prefer_source = 1;
        else if (strcmp(a, "-g") == 0 || strcmp(a, "--debug") == 0) debug_info = 1;
        else if (strcmp(a, "--heap-size") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "--heap-size requires a byte count\n"); return 2; }
            char *end = NULL;
            long v = strtol(argv[++i], &end, 10);
            /* 0 = 不限制（由 OS 决定）；正数 = 硬上限，范围 [64 KiB, 1 GiB] */
            if (!end || *end || v < 0 || (v != 0 && v < 65536) || v > (1L << 30)) {
                fprintf(stderr, "--heap-size must be 0 (unlimited) or an integer in [65536, 1073741824]\n");
                return 2;
            }
            heap_size = v;
        }
        else if (strcmp(a, "--lib") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "--lib requires a path or library name\n"); return 2; }
            if (nlibs < MC_MAX_LIBS) libs[nlibs++] = argv[++i];
            else {
                /* 点名上限，避免被当成库文件损坏 */
                fprintf(stderr, "too many --lib (max %d)\n", MC_MAX_LIBS);
                return 2;
            }
        }
        else if (strcmp(a, "--libdir") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "--libdir requires a directory\n"); return 2; }
            if (nlibdirs < 16) libdirs[nlibdirs++] = argv[++i];
            else { fprintf(stderr, "too many --libdir\n"); return 2; }
        }
        else if (strcmp(a, "--syslibdir") == 0) {
            /* 规范 15.4.2 ②：系统库目录（默认 /sys/lib），在私有库目录**之后**查找 */
            if (i + 1 >= argc) { fprintf(stderr, "--syslibdir requires a directory\n"); return 2; }
            syslibdir = argv[++i];
        }
        else if (strcmp(a, "--stdlib") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "--stdlib requires a directory\n"); return 2; }
            if (nstdlib_dirs >= (int)(sizeof stdlib_dirs / sizeof stdlib_dirs[0])) {
                fprintf(stderr, "too many --stdlib (max %d)\n",
                        (int)(sizeof stdlib_dirs / sizeof stdlib_dirs[0]));
                return 2;
            }
            stdlib_dirs[nstdlib_dirs++] = argv[++i];
            if (!stdlib_dir) stdlib_dir = stdlib_dirs[0];
        }
        else if (strcmp(a, "--stdlib-exclude") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "--stdlib-exclude requires a path\n"); return 2; }
            add_stdlib_exclude(argv[++i]);
        }
        else if (strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "-o requires a path\n"); return 2; }
            outpath = argv[++i];
        }
        else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) { usage(argv[0], stdout); return 0; }
        else if (a[0] == '-' && a[1]) { fprintf(stderr, "unknown option: %s\n", a); return 2; }
        else if (ninputs < MC_MAX_INPUTS) inputs[ninputs++] = a;
        else { fprintf(stderr, "too many input files\n"); return 2; }
    }
    /* --freestanding：只接受 --obj / --emit（不发射运行时与 _start） */
    if (freestanding &&
        (!(obj_mode || emit_mode) || elf_mode || shared_mode || check_mode || parse_mode ||
         symbols_json_mode || refs_json_mode || refs_doc_only || tokens_json_mode ||
         deps_json_mode || diagnostics_json_mode)) {
        fprintf(stderr, "error: --freestanding is only valid with --obj or --emit\n");
        return 2;
    }
    /* `mortise build`：仓库布局下自动追加随附标准库（用户给了 --stdlib 或 --lib 则不介入） */
    if (g_auto_stdlib_build && nstdlib_dirs == 0 && elf_mode && nlibs == 0) {
        static char autostd[4096];
        char me[4096];
        if (self_path(me, sizeof me, argv[0]) == 0) {
            run_auto_stdlib(autostd, sizeof autostd, me);
            if (autostd[0]) { stdlib_dirs[nstdlib_dirs++] = autostd; stdlib_dir = autostd; }
        }
    }
    for (int si = 0; si < nstdlib_dirs; si++)
        if (append_stdlib_inputs(stdlib_dirs[si], inputs, &ninputs) != 0) return 2;
    /* --target windows：PE32+ 最小可执行（docs/14 P2）只开放 --elf
     * --obj/--shared 需要 COFF 写入器，--emit 文本是 GAS 语法且 Windows 侧无 as/ld，
     * 三者仍在产生任何输出前拒绝；分析与 JSON 模式照常 */
    if (target == MC_TARGET_WINDOWS && (obj_mode || shared_mode || emit_mode)) {
        fprintf(stderr, "error: --target windows: only --elf is supported "
                        "(PE32+ executable; --obj/--shared/--emit are host/tenon only)\n");
        return 2;
    }
    /* `--stdlib` 把整个标准库目录编进同一单元；可执行单元默认开启死代码消除（--gc），
     * 不开时产物膨胀 5–6 倍；库单元（没有 main）不受影响 */
    if (ninputs == 0) {
        usage(argv[0], stderr);
        return 2;
    }
    /* 子命令的二进制模式没给 -o：默认输出到**输入文件旁边**（`build app.mor` → `app.elf`），
     * 不把二进制写到 stdout；裸开关（`--elf` 等）保持 stdout 行为（向后兼容） */
    if (!outpath && g_subcmd_name && (elf_mode || obj_mode || shared_mode) && ninputs > 0) {
        static char defout[1024];
        const char *in = inputs[0];
        size_t n = strlen(in);
        if (n > 4 && strcmp(in + n - 4, ".mor") == 0) n -= 4;
        else if (n > 8 && strcmp(in + n - 8, ".mortise") == 0) n -= 8;
        if (n < sizeof defout - 8) {
            memcpy(defout, in, n);
            defout[n] = '\0';
            strcat(defout, shared_mode ? ".so" : (obj_mode ? ".o" : ".elf"));
            outpath = defout;
        }
    }

    /* 同一次调用里两个输入的文件词干相同：为冲突文件分配 8 位路径哈希后缀
     * 文件局部符号前缀变为 `<词干>_<哈希>`；不冲突时符号名不变；同一路径重复给出仍报错 */
    {
        char (*stems)[256] = (char (*)[256])malloc((size_t)ninputs * 256);
        unsigned char *dup = (unsigned char *)calloc((size_t)ninputs, 1);
        if (stems && dup) {
            for (int i = 0; i < ninputs; i++) mc_file_stem(inputs[i], stems[i], 256);
            for (int i = 0; i < ninputs; i++)
                for (int j = i + 1; j < ninputs; j++) {
                    if (strcmp(inputs[i], inputs[j]) == 0) {
                        fprintf(stderr, "error: input file '%s' is given more than once\n", inputs[i]);
                        return 2;
                    }
                    if (strcmp(stems[i], stems[j]) == 0) { dup[i] = 1; dup[j] = 1; }
                }
            for (int i = 0; i < ninputs; i++)
                if (dup[i]) {
                    unsigned h = 2166136261u;
                    for (const char *p = inputs[i]; *p; p++) {
                        h ^= (unsigned char)*p;
                        h *= 16777619u;
                    }
                    char ns[300];
                    snprintf(ns, sizeof ns, "%.239s_%08x", stems[i], h);
                    mc_sema_set_file_stem(inputs[i], ns);
                }
            free(stems);
            free(dup);
        } else {
            free(stems);
            free(dup);
        }
    }

    /* 定点检查（S9）：`-o` 给了却没选模式、或子命令不在首位 —— 此前会静默退化成 token 流并忽略 -o */
    for (int i = 2; i < argc; i++) {
        for (int k = 0; g_subcmds[k].name; k++)
            if (strcmp(argv[i], g_subcmds[k].name) == 0) {
                fprintf(stderr, "error: subcommand '%s' must be the first argument "
                                "(write `mortise %s ...`)\n", argv[i], argv[i]);
                return 2;
            }
    }
    if (outpath && !any_mode && !parse_mode) {
        fprintf(stderr, "error: -o given without a mode; use a subcommand (mortise build|check|emit|obj|shared) "
                        "or a flag (--check/--emit/--elf/--obj/--shared)\n");
        return 2;
    }

    if (diagnostics_json_mode) {
        if (outpath) {
            fprintf(stderr, "error: --diagnostics-json is only valid with 'mortise check' / --check%s\n",
                    g_subcmd_name ? "（该子命令会产出文件）" : "（不能与 -o 同用）");
            return 2;
        }
        /* 与其它 JSON/产物模式同开会向 stdout 混入两段 JSON（实测 symbols/deps 组合输出
         * 两个对象），显式拒绝 */
        if (parse_mode || symbols_json_mode || refs_json_mode || tokens_json_mode || deps_json_mode ||
            emit_mode || elf_mode || obj_mode || shared_mode) {
            fprintf(stderr, "error: --diagnostics-json cannot be combined with --parse/--symbols-json/"
                            "--refs-json/--tokens-json/--deps-json/--emit/--elf/--obj/--shared\n");
            return 2;
        }
        g_diag_json = 1;
        g_diag_warn_as_err = warnings_as_errors;
        diag_json_begin();
    }

    /* ---- 读入库的外部声明表（在 sema 之前，因为 import 解析要用它） ---- */
    /* 规范 15.4.2 的查找顺序：私有库目录（--libdir，按给出顺序）→ **系统库目录**（默认 /sys/lib）→ 硬错误 */
    int nuserdirs = nlibdirs;   /* 用户显式给出的 --libdir 个数（下面告警只针对它） */
    if (syslibdir && syslibdir[0]) {
        if (nlibdirs < 16) libdirs[nlibdirs++] = syslibdir;
        else fprintf(stderr, "warning: too many library dirs; system library dir skipped\n");
    }
    /* 先索引全部显式 --lib 的规范路径：依赖查找与参数顺序无关 */
    index_explicit_libs(libs, nlibs, libdirs, nlibdirs);
    for (int i = 0; i < nlibs; i++)
        if (load_library(libs[i], libdirs, nlibdirs) != 0) return 1;
    /* 码生选项一致性（P2）：库的元数据记录了构建时的码生选项；与本次构建不一致
     * 会产生「同名不同实现」或链接期缺符号（如 __bounds_fail），故显式拒绝 */
    for (int i = 0; i < mc_lib_count(); i++) {
        int lb = mc_lib_bounds_check(i);
        if (lb == bounds_check) continue;
        fprintf(stderr,
                "error: library '%s' was compiled %s --bounds-check, but this build %s it; "
                "rebuild the library and this build with the same codegen options\n",
                mc_lib_file_of(i), lb ? "with" : "without", bounds_check ? "enables" : "does not enable");
        return 2;
    }
    /* 提示延后到「按 import 自动发现」之后：发现阶段可能正是靠 --libdir 找到库的 */
    /* `--elf` 直接产出**静态可执行文件**（内置汇编器要求所有符号有定义），无法把库对象链进来
     * 明确报错比让内置汇编器报 "undefined symbol 'demo$lib$...'" 更可读（规范 15.4 阶段 2 用 --obj + ld） */
    if (elf_mode && reject_elf_with_lib(argv[0])) return 1;

    /* `--tokens-json`：只做词法，不解析/不加载库；lex 出错也输出已收集部分 */
    if (tokens_json_mode) return dump_tokens_json_files(inputs, ninputs);

    /* ---- 解析全部输入文件，合并成一个顶层声明链 ---- */
    struct mc_node *root = NULL;
    for (int i = 0; i < ninputs; i++) {
        struct mc_node *r = parse_file(inputs[i]);
        if (!r) { return 1; }
        tag_unit(r, i, inputs[i]);
        root = chain_append(root, r);
    }
    if (!root) { fprintf(stderr, "empty translation unit\n"); return 1; }

    /* ---- 规范 15.4.2 ①/②：按 import 自动发现库或工程源码 ---- */
    if (!parse_mode) {
        char extra[MC_MAX_EXTRA_SRC][1024];
        int nextra = 0;
        int ndropped = 0;
        discover_imports(root, (char *const *)inputs, ninputs, libdirs, nlibdirs, extra, &nextra,
                         &ndropped);
        if (ndropped > 0) {
            fprintf(stderr,
                    "error: %d imported source file(s) exceeded the auto-merge limit (%d); "
                    "pass them explicitly as inputs\n",
                    ndropped, MC_MAX_EXTRA_SRC);
            return 1;
        }
        if (deps_json_mode) {
            g_deps_nextra = nextra;
            for (int i = 0; i < nextra && i < 32; i++)
                snprintf(g_deps_extra[i], sizeof g_deps_extra[i], "%s", extra[i]);
        }
        if (nextra) {
            struct mc_node *pre = NULL;
            for (int i = 0; i < nextra; i++) {
                struct mc_node *r = parse_file(extra[i]);   /* 自动并入的源文件按正常路径报错 */
                if (!r) return 1;
                tag_unit(r, 100 + i, extra[i]);
                pre = chain_append(pre, r);
            }
            root = chain_append(pre, root);   /* 提供方在前（与库单元的位置一致） */
        }
        if (elf_mode && reject_elf_with_lib(argv[0])) return 1;
        if (nuserdirs && nlibs == 0 && nextra == 0 && !mc_lib_loaded())
            fprintf(stderr, "warning: --libdir given without --lib (no library found for any import)\n");
    }

    /* 全部库（含依赖递归加载）就位：补跨库父类 / 接口 / 签名类型解析
     * 元数据里有解析不到的类型名 → 显式拒绝（不放行成 error type 短路） */
    {
        char liberr[512];
        if (mc_lib_link_parents(liberr, sizeof liberr) != 0) {
            fprintf(stderr, "error: %s\n", liberr);
            return 1;
        }
    }

    /* freestanding：入口由 export + 链接器 -e 指定，main 不参与码生 */
    if (freestanding && has_main(root)) {
        fprintf(stderr, "error: --freestanding: unit has 'main' (no startup code or runtime is emitted)\n"
                        "       hint: export the entry function and select it with the linker's -e\n");
        return 2;
    }

    int rc = 0;
    if (deps_json_mode) {
        printf("{\"format\":\"mortise-deps/1\",\"files\":[");
        for (int i = 0; i < ninputs; i++) {
            if (i) printf(",");
            print_json_string(stdout, inputs[i]);
        }
        printf("],\"sources\":[");
        for (int i = 0; i < g_deps_nextra; i++) {
            if (i) printf(",");
            print_json_string(stdout, g_deps_extra[i]);
        }
        printf("],\"libs\":[");
        for (int i = 0; i < mc_lib_count(); i++) {
            if (i) printf(",");
            printf("{\"file\":");
            print_json_string(stdout, mc_lib_file_of(i) ? mc_lib_file_of(i) : "");
            printf(",\"path\":");
            print_json_string(stdout, mc_lib_path_of(i) ? mc_lib_path_of(i) : "");
            printf(",\"direct\":%s,\"boundsCheck\":%s",
                   mc_lib_is_direct(i) ? "true" : "false", mc_lib_bounds_check(i) ? "true" : "false");
            {
                char unit[1024] = {0}, uerr[256] = {0};
                if (mc_lib_read_unit(mc_lib_file_of(i) ? mc_lib_file_of(i) : "", unit, sizeof unit, uerr, sizeof uerr) == 1 && unit[0]) {
                    printf(",\"unit\":");
                    print_json_string(stdout, unit);
                }
            }
            printf(",\"deps\":[");
            for (int k = 0; k < mc_lib_ndeps(i); k++) {
                if (k) printf(",");
                print_json_string(stdout, mc_lib_dep_of(i, k) ? mc_lib_dep_of(i, k) : "");
            }
            printf("]}");
        }
        /* 构建选项：工具链据此复现构建（gc 默认开；stdlib 目录若由 --stdlib/自动追加给出） */
        printf("],\"gc\":%s,\"stdlib\":", gc_functions ? "true" : "false");
        print_json_string(stdout, stdlib_dir ? stdlib_dir : "");
        printf(",\"abi\":%d,\"imports\":[", MC_METADATA_ABI);
        {
            int first_imp = 1;
            for (const struct mc_node *n = root; n; n = n->next) {
                if (n->kind != MCN_IMPORT_SIMPLE && n->kind != MCN_IMPORT_NS &&
                    n->kind != MCN_IMPORT_STAR2) continue;
                const struct mc_lexpath *lp = (const struct mc_lexpath *)n;
                char ipath[512] = {0};
                join_dots(lp->segs, lp->nsegs, ipath, sizeof ipath);
                if (!first_imp) printf(",");
                first_imp = 0;
                printf("{\"file\":");
                print_json_string(stdout, n->src_file ? n->src_file : "");
                printf(",\"path\":");
                print_json_string(stdout, ipath);
                printf(",\"kind\":\"%s\",\"line\":%d,\"unit\":%d",
                       import_kind_name(n->kind), n->loc.line, n->unit_id);
                if (lp->member && lp->member[0]) {
                    printf(",\"member\":");
                    print_json_string(stdout, lp->member);
                }
                printf("}");
            }
        }
        printf("]}\n");
    } else if (parse_mode) {
        mc_ast_print(root, 0);
    } else if (symbols_json_mode) {
        char *json = mc_symbols_json(root);
        if (!json) rc = 1;
        else {
            fputs(json, stdout);
            free(json);
        }
    } else if (refs_json_mode) {
        /* 语义引用：允许带错误（仍输出已解析部分），诊断由 --check 另行提供 */
        mc_sema_set_refs(1);
        mc_sema_check(root);
        char *json = mc_refs_json(root, refs_doc_only && ninputs > 0 ? inputs[0] : NULL);
        if (!json) rc = 1;
        else {
            fputs(json, stdout);
            free(json);
        }
    } else if (check_mode) {
        mc_sema_set_warnings(warnings);
        int errs = mc_sema_check(root);
        if (warnings_as_errors && mc_sema_warning_count() > 0) {
            fprintf(stderr, "%d warning(s) treated as errors\n", mc_sema_warning_count());
            if (errs == 0) errs = 1;
        }
        if (errs > 0) { fprintf(stderr, "semantic check failed: %d error(s)\n", errs); rc = 1; }
        else if (!g_diag_json) printf("semantic check passed\n");
    } else if (emit_mode || elf_mode || obj_mode || shared_mode) {
        mc_sema_set_warnings(warnings);
        if (gc_functions) mc_sema_set_calls(1);   /* 只收集调用边（--gc 用，比 refs 轻） */
        int errs = mc_sema_check(root);
        if (warnings_as_errors && mc_sema_warning_count() > 0) {
            fprintf(stderr, "%d warning(s) treated as errors\n", mc_sema_warning_count());
            if (errs == 0) errs = 1;
        }
        if (errs > 0) { fprintf(stderr, "semantic check failed: %d error(s)\n", errs); rc = 1; }
        else {
            /* 规范 15.4.1：含 `main` → 可执行单元；无 `main` → 库单元（`.lib`）
             * 库单元不发射 `_start`/运行时实现（运行时符号留作未定义引用，由应用单元提供），
             * 并额外发射 `.mortise` 元数据段 */
            int is_lib = freestanding ? 1 : !has_main(root);
            /* `--gc`：程序单元（--elf 且有 main）删除不可达顶层函数；库单元保留全部导出 */
            if (gc_functions && (elf_mode || emit_mode) && !is_lib) {
                gc_load_texts(inputs, ninputs);
                struct mc_node *pruned_head = root;
                int dropped = prune_unused_top_functions(&pruned_head, ninputs > 0 ? inputs[0] : NULL);
                root = pruned_head;
                dropped += prune_unused_class_members(root);   /* 类内未使用的 private 方法/转换 */
                (void)dropped;
            }
            if (shared_mode && obj_mode) {
                fprintf(stderr, "error: --shared and --obj are mutually exclusive (both write a binary)\n");
                rc = 1;
            } else if (shared_mode && !is_lib) {
                fprintf(stderr, "error: shared object: unit has 'main' (executable unit); a shared object has "
                                "no entry point (规范 15.4.1)\n");
                rc = 1;
            } else if (elf_mode && is_lib) {
                fprintf(stderr, "error: --elf: unit has no 'main' (library unit, 规范 15.4.1)\n"
                                "       hint: --obj (linkable object + .mortise metadata)\n");
                rc = 1;
            } else {
                mc_codegen_set_bounds_check(bounds_check);
                mc_codegen_set_nil_check(nil_check);
                mc_codegen_set_check_leaks(check_leaks);
                mc_codegen_set_heap_size(heap_size);
                mc_codegen_set_debug(debug_info);
                mc_codegen_set_library(is_lib);
                mc_codegen_set_icf(icf);
                mc_codegen_set_opt(opt);
                mc_codegen_set_target(target);
                char *asm_text = mc_codegen(root);
                if (!asm_text) { fprintf(stderr, "codegen failed\n"); rc = 1; }
                else {
                    int rt_bad = 0;
                    if (freestanding) {
                        int nrt = 0;
                        char **rtrefs = mc_codegen_runtime_refs(asm_text, &nrt);
                        if (nrt > 0) {
                            fprintf(stderr, "error: --freestanding: unit references runtime symbols:");
                            for (int ri = 0; ri < nrt; ri++)
                                fprintf(stderr, "%s%s", ri ? ", " : " ", rtrefs[ri]);
                            fprintf(stderr, "\n");
                            rt_bad = 1;
                        }
                        for (int ri = 0; ri < nrt; ri++) free(rtrefs[ri]);
                        free(rtrefs);
                    }
                    if (rt_bad) {
                        free(asm_text);
                        rc = 2;
                    } else {
                        FILE *out = stdout;
                        if (outpath && !(out = fopen(outpath, "wb"))) {
                            fprintf(stderr, "cannot write file: %s\n", outpath); rc = 1;
                            out = NULL;   /* 打开失败：置 NULL，收尾跳过 fclose */
                        } else if (elf_mode || obj_mode || shared_mode) {
                            char *elf = NULL; size_t elflen = 0; char errbuf[512] = "";
                            int aerr;
                            if (target == MC_TARGET_WINDOWS)
                                aerr = mc_pe_assemble(asm_text, strlen(asm_text), &elf, &elflen,
                                                      errbuf, sizeof errbuf);
                            else {
                                mc_elf_set_target(target);
                                aerr = shared_mode
                                    ? mc_elf_assemble_shared(asm_text, strlen(asm_text), &elf, &elflen, errbuf, sizeof errbuf)
                                    : (obj_mode
                                        ? mc_elf_assemble_obj(asm_text, strlen(asm_text), &elf, &elflen, errbuf, sizeof errbuf)
                                        : mc_elf_assemble(asm_text, strlen(asm_text), &elf, &elflen, errbuf, sizeof errbuf));
                            }
                            if (aerr != 0) {
                                fprintf(stderr, "assemble failed: %s\n", errbuf);
                                rc = 1;
                            } else {
                                if (fwrite(elf, 1, elflen, out) != elflen) { fprintf(stderr, "write failed\n"); rc = 1; }
                                free(elf);
                            }
                        } else {
                            fputs(asm_text, out);
                        }
                        if (out && out != stdout) {
                            fclose(out);
                            if (elf_mode && outpath) chmod(outpath, 0755);
                        }
                        free(asm_text);
                    }
                }
            }
        }
    } else {
        /* 无模式：打印 token 流（词法回归） */
        for (int i = 0; i < ninputs; i++) rc |= dump_tokens_file(inputs[i]);
    }
    return rc;
}
