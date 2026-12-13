/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.mortise.idea.symbols.MortiseFileScan;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.List;

// 当前文件里的同名标识符区间
//
// 局部变量 / 形参按所在函数体范围过滤；字段 / 方法 / 类型按整个文件
// 注释与字符串由词法 token 天然排除
final class MortiseUsageSearch {

    private MortiseUsageSearch() {
    }

    static @NotNull List<int[]> occurrenceRanges(@NotNull String text,
                                                 @NotNull String path,
                                                 @NotNull String name,
                                                 int targetOffset) {
        MortiseFileScan scan = MortiseSourceScanner.scan(text, path, MortiseSymbol.Origin.CURRENT_FILE);
        int targetLine = lineOf(text, targetOffset);
        MortiseFileScan.Scope scope = scopeOf(scan, targetOffset, targetLine, name);
        int from = 0;
        int to = text.length();
        if (scope != null) {
            from = scope.startOffset();
            to = scope.endOffset();
        }
        List<int[]> ranges = new ArrayList<>();
        MortiseLexer lexer = new MortiseLexer();
        lexer.start(text);
        while (lexer.getTokenType() != null) {
            if (isNameToken(lexer.getTokenType()) && name.contentEquals(lexer.getTokenText())) {
                int start = lexer.getTokenStart();
                if (start >= from && start <= to) ranges.add(new int[]{start, lexer.getTokenEnd()});
            }
            lexer.advance();
        }
        return ranges;
    }

    static boolean declaredInFile(@NotNull String text, @NotNull String path, @NotNull String name) {
        MortiseFileScan scan = MortiseSourceScanner.scan(text, path, MortiseSymbol.Origin.CURRENT_FILE);
        for (MortiseSymbol symbol : scan.declarations()) if (symbol.name().equals(name)) return true;
        for (MortiseSymbol symbol : scan.members()) if (symbol.name().equals(name)) return true;
        for (MortiseFileScan.Scope scope : scan.localScopes()) {
            for (MortiseSymbol symbol : scope.symbols()) if (symbol.name().equals(name)) return true;
        }
        return false;
    }

    private static @Nullable MortiseFileScan.Scope scopeOf(@NotNull MortiseFileScan scan,
                                                           int offset,
                                                           int line,
                                                           @NotNull String name) {
        for (MortiseFileScan.Scope scope : scan.localScopes()) {
            if (!scope.contains(offset)) continue;
            for (MortiseSymbol candidate : scope.symbols()) {
                if (candidate.name().equals(name) && candidate.line() <= line) return scope;
            }
        }
        return null;
    }

    private static boolean isNameToken(@NotNull com.intellij.psi.tree.IElementType type) {
        return type == MortiseTokenTypes.IDENTIFIER
                || type == MortiseTokenTypes.TYPE_DECLARATION
                || type == MortiseTokenTypes.TYPE_REFERENCE
                || type == MortiseTokenTypes.TYPE_ARGUMENT;
    }

    static int lineOf(@NotNull CharSequence text, int offset) {
        int line = 1;
        for (int i = 0; i < Math.min(offset, text.length()); i++) if (text.charAt(i) == '\n') line++;
        return line;
    }
}
