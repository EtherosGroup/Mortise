/* main.c — Mortise 编译器入口
 * 阶段一：驱动词法分析与语法分析，支持两种输出：
 *   <file.mortise>         打印 token 流（用于词法回归测试）
 *   --parse <file.mortise> 打印 AST（用于语法回归测试）
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "token.h"
#include "lexer.h"
#include "parser.h"
#include "sema.h"
#include "codegen.h"
#include "elf.h"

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

int main(int argc, char **argv)
{
    int parse_mode = 0, check_mode = 0, emit_mode = 0, elf_mode = 0;
    const char *file = argv[1];
    if (argc >= 2 && (strcmp(argv[1], "--parse") == 0)) {
        parse_mode = 1;
        file = argc >= 3 ? argv[2] : NULL;
    } else if (argc >= 2 && (strcmp(argv[1], "--check") == 0)) {
        check_mode = 1;
        file = argc >= 3 ? argv[2] : NULL;
    } else if (argc >= 2 && (strcmp(argv[1], "--emit") == 0)) {
        emit_mode = 1;
        file = argc >= 3 ? argv[2] : NULL;
    } else if (argc >= 2 && (strcmp(argv[1], "--elf") == 0)) {
        elf_mode = 1;
        file = argc >= 3 ? argv[2] : NULL;
    }
    if (!file || argc < 2) {
        fprintf(stderr, "usage: %s [--parse|--check|--emit|--elf] <file.mortise>\n", argv[0]);
        return 2;
    }
    char *src = read_file(file);
    if (!src) {
        fprintf(stderr, "cannot read file: %s\n", file);
        return 1;
    }

    mc_lexer *lx = mc_lexer_create(src);
    /* 收集全部 token（对 text 深拷贝，留待解析/打印） */
    int cap = 256, ntok = 0;
    mc_token *arr = (mc_token *)malloc(sizeof(mc_token) * (size_t)cap);
    if (!arr) { mc_lexer_destroy(lx); free(src); return 1; }
    for (;;) {
        if (ntok >= cap) { cap *= 2; arr = (mc_token *)realloc(arr, sizeof(mc_token) * (size_t)cap); }
        mc_token t = mc_lex_next_token(lx);
        if (t.text) t.text = strdup(t.text); /* 深拷贝，避免被 free */
        arr[ntok++] = t;
        if (t.kind == MTC_EOF) break;
    }
    if (mc_lex_has_error(lx)) {
        fprintf(stderr, "lex error: %s\n", mc_lex_error(lx));
        for (int i = 0; i < ntok; i++) free(arr[i].text);
        free(arr);
        mc_lexer_destroy(lx);
        free(src);
        return 1;
    }
    mc_lexer_destroy(lx);

    int rc = 0;
    if (parse_mode) {
        struct mc_node *root = mc_parse(arr, ntok);
        if (mc_parser_has_error() || !root) {
            fprintf(stderr, "parse error: %s\n", mc_parser_error());
            rc = 1;
        } else {
            mc_ast_print(root, 0);
        }
    } else if (check_mode) {
        struct mc_node *root = mc_parse(arr, ntok);
        if (mc_parser_has_error() || !root) {
            fprintf(stderr, "parse error: %s\n", mc_parser_error());
            rc = 1;
        } else {
            int errs = mc_sema_check(root);
            if (errs > 0) {
                fprintf(stderr, "semantic check failed: %d error(s)\n", errs);
                rc = 1;
            } else {
                printf("semantic check passed\n");
            }
        }
    } else if (emit_mode || elf_mode) {
        struct mc_node *root = mc_parse(arr, ntok);
        if (mc_parser_has_error() || !root) {
            fprintf(stderr, "parse error: %s\n", mc_parser_error());
            rc = 1;
        } else {
            int errs = mc_sema_check(root);
            if (errs > 0) {
                fprintf(stderr, "semantic check failed: %d error(s)\n", errs);
                rc = 1;
            } else if (elf_mode) {
                char *asm_text = mc_codegen(root);
                if (!asm_text) { fprintf(stderr, "codegen failed\n"); rc = 1; }
                else {
                    char *elf; size_t elflen; char errbuf[512] = "";
                    if (mc_elf_assemble(asm_text, strlen(asm_text), &elf, &elflen, errbuf, sizeof errbuf) != 0) {
                        fprintf(stderr, "elf assemble failed: %s\n", errbuf);
                        rc = 1;
                    } else {
                        if (fwrite(elf, 1, elflen, stdout) != elflen) { fprintf(stderr, "write failed\n"); rc = 1; }
                        free(elf);
                    }
                }
                free(asm_text);
            } else {
                char *asm_text = mc_codegen(root);
                if (!asm_text) { fprintf(stderr, "codegen failed\n"); rc = 1; }
                else { fputs(asm_text, stdout); free(asm_text); }
            }
        }
    } else {
        int cnt = 0;
        for (int i = 0; i < ntok; i++) {
            if (arr[i].kind == MTC_EOF) break;
            print_token(&arr[i]);
            cnt++;
        }
        printf("tokens: %d\n", cnt);
    }

    for (int i = 0; i < ntok; i++) free(arr[i].text);
    free(arr);
    free(src);
    return rc;
}
