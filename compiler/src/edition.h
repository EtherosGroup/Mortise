/* SPDX-License-Identifier: Apache-2.0 */
/* edition.h — 语言 edition 与特性门控（规范 §18.2）
 * edition 是递增整数；当前只有 1，旧年份 2026 是 1 的兼容别名 */
#ifndef MORTISE_EDITION_H
#define MORTISE_EDITION_H

/* 编译器支持的最新 edition（当前 1） */
#define MC_EDITION_LATEST 1
/* 缺省 edition = 支持的最新 edition */
#define MC_DEFAULT_EDITION MC_EDITION_LATEST

/* 语言特性 → 起始 edition
 * 当前所有特性 since=1；新增特性只进新 edition，判定统一走 mc_edition_has */
struct mc_edition_feature {
    const char *name;
    int since;
};

extern const struct mc_edition_feature mc_edition_features[];
extern const int mc_edition_feature_count;

/* 当前 --edition 选择的语言 edition */
extern int mc_current_edition;

/* 当前 edition 是否包含从 since 起可用的特性（规范 §18.2） */
int mc_edition_has(int since);

/* 解析 --edition 值：十进制整数或旧别名 2026→1；受支持返回 1 并写出规范整数 */
int mc_edition_resolve(const char *text, int *out);

#endif /* MORTISE_EDITION_H */
