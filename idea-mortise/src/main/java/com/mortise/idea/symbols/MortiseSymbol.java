/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import org.jetbrains.annotations.NotNull;

// 一条可补全的声明符号
//
// 只保留补全与自动 import 需要的事实：名字、种类、外层容器、所属单元（package.namespace）、
// 权限、来源（本文档 / 工程 / 标准库）与源码位置
// 不持有 PSI 或 VirtualFile：索引跨文件、跨标准库缓存，符号扫出后与 PSI 生命周期脱钩，
// 文件删改靠整份索引重建
//
// 权限语义见规范 §6.2：public 公共 / 空 同 package / private 同 namespace / self 同文件
public record MortiseSymbol(
        @NotNull String name,
        @NotNull Kind kind,
        @NotNull String container,
        @NotNull String unitPath,
        @NotNull String packageName,
        @NotNull String detail,
        @NotNull Visibility visibility,
        @NotNull Origin origin,
        @NotNull String filePath,
        int line) {

    /** 补全种类 */
    public enum Kind {
        CLASS, ABSTRACT_CLASS, INTERFACE, ENUM, ANNOTATION,
        FUNCTION, METHOD, CONSTRUCTOR, DESTRUCTOR,
        FIELD, ENUM_CONSTANT, VARIABLE, PARAMETER
    }

    /** 访问权限（规范 §6.2） */
    public enum Visibility { PUBLIC, PACKAGE, NAMESPACE, FILE }

    /** 符号来源：决定排序优先级与提示文案 */
    public enum Origin { CURRENT_FILE, PROJECT, STDLIB }

    /** 能否被 import：只有库单元（library namespace）里的声明才有单元路径 */
    public boolean importable() {
        return !unitPath.isEmpty();
    }

    /** 是否类型声明（补全图标按类型 / 函数 / 变量分组） */
    public boolean isType() {
        return kind == Kind.CLASS || kind == Kind.ABSTRACT_CLASS || kind == Kind.INTERFACE
                || kind == Kind.ENUM || kind == Kind.ANNOTATION;
    }
}
