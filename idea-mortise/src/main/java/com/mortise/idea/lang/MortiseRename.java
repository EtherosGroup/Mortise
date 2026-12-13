/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import org.jetbrains.annotations.NotNull;

import java.util.Comparator;
import java.util.List;

// 本地重命名的文本变换
//
// 与查找引用共用 MortiseUsageSearch：局部变量按函数体范围，字段/方法/类型按整个文件
// 从后往前替换，避免偏移失效
final class MortiseRename {

    private MortiseRename() {
    }

    static boolean safe(@NotNull String text,
                        @NotNull String path,
                        @NotNull String name,
                        int targetOffset) {
        return !MortiseUsageSearch.librarySymbolAt(text, path, name, targetOffset);
    }

    static @NotNull String rename(@NotNull String text,
                                  @NotNull String path,
                                  @NotNull String name,
                                  int targetOffset,
                                  @NotNull String newName) {
        List<int[]> ranges = MortiseUsageSearch.occurrenceRanges(text, path, name, targetOffset);
        ranges.sort(Comparator.comparingInt((int[] range) -> range[0]).reversed());
        StringBuilder builder = new StringBuilder(text);
        for (int[] range : ranges) {
            if (range[0] < 0 || range[1] > builder.length()) continue;
            builder.replace(range[0], range[1], newName);
        }
        return builder.toString();
    }
}
