/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import org.jetbrains.annotations.NotNull;

import java.util.List;

// 单个 Mortise 源文件的扫描结果
//
// declarations：顶层声明（类型 / 顶层函数 / 枚举常量），跨文件补全只提供这些
// members：类型体里的字段、方法、构造器
// typeScopes / localScopes：按源码偏移区间记录的类型体与函数体，补全据此只给光标
// 所在作用域的成员与局部变量
public record MortiseFileScan(
        @NotNull String packageName,
        @NotNull String namespaceName,
        boolean library,
        @NotNull List<MortiseSymbol> declarations,
        @NotNull List<MortiseSymbol> members,
        @NotNull List<Scope> typeScopes,
        @NotNull List<Scope> localScopes) {

    public MortiseFileScan {
        declarations = List.copyOf(declarations);
        members = List.copyOf(members);
        typeScopes = List.copyOf(typeScopes);
        localScopes = List.copyOf(localScopes);
    }

    /** package.namespace；非库单元（没有 library namespace）时为空串 */
    public @NotNull String unitPath() {
        if (!library || namespaceName.isEmpty()) return "";
        return packageName.isEmpty() ? namespaceName : packageName + "." + namespaceName;
    }

    /** 一段源码作用域：区间内可见的符号（local/type 体） */
    public record Scope(@NotNull String name, int startOffset, int endOffset, @NotNull List<MortiseSymbol> symbols) {
        public Scope {
            symbols = List.copyOf(symbols);
        }

        public boolean contains(int offset) {
            return offset >= startOffset && offset <= endOffset;
        }
    }
}
