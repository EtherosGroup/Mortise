/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.editor.Document;
import com.intellij.openapi.fileEditor.FileDocumentManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.psi.PsiFile;
import com.intellij.psi.PsiManager;
import com.intellij.psi.search.FileTypeIndex;
import com.intellij.psi.search.GlobalSearchScope;
import com.mortise.idea.symbols.MortiseFileScan;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.Collection;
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

    record Occurrence(@NotNull PsiFile file, int offset) {
    }

    /* 当前文件；顶层库单元符号再搜工程里所有 Mortise 文件的同名 token */
    static @NotNull List<Occurrence> occurrences(@NotNull Project project,
                                                 @NotNull PsiFile current,
                                                 @NotNull String text,
                                                 @NotNull String path,
                                                 @NotNull String name,
                                                 int targetOffset) {
        MortiseFileScan scan = MortiseSourceScanner.scan(text, path, MortiseSymbol.Origin.CURRENT_FILE);
        MortiseSymbol target = symbolAt(scan, name, lineOf(text, targetOffset));
        boolean projectWide = target != null && !target.unitPath().isEmpty()
                && (target.isType() || target.kind() == MortiseSymbol.Kind.FUNCTION
                || target.kind() == MortiseSymbol.Kind.ENUM_CONSTANT);
        List<Occurrence> out = new ArrayList<>();
        for (int[] range : occurrenceRanges(text, path, name, targetOffset)) {
            out.add(new Occurrence(current, range[0]));
        }
        if (!projectWide) return out;
        Collection<VirtualFile> files = FileTypeIndex.getFiles(
                com.mortise.idea.lang.MortiseFileType.INSTANCE, GlobalSearchScope.projectScope(project));
        for (VirtualFile file : files) {
            if (!file.isValid() || file.equals(current.getVirtualFile())) continue;
            Document document = FileDocumentManager.getInstance().getDocument(file);
            if (document == null) continue;
            PsiFile psi = PsiManager.getInstance(project).findFile(file);
            if (psi == null) continue;
            MortiseLexer lexer = new MortiseLexer();
            lexer.start(document.getText());
            while (lexer.getTokenType() != null) {
                if (isNameToken(lexer.getTokenType()) && name.contentEquals(lexer.getTokenText())) {
                    out.add(new Occurrence(psi, lexer.getTokenStart()));
                    if (out.size() >= 500) return out;
                }
                lexer.advance();
            }
        }
        return out;
    }

    private static @Nullable MortiseSymbol symbolAt(@NotNull MortiseFileScan scan, @NotNull String name, int line) {
        MortiseSymbol best = null;
        for (MortiseSymbol symbol : allSymbols(scan)) {
            if (!symbol.name().equals(name)) continue;
            if (symbol.line() == line) return symbol;
            if (symbol.line() <= line && (best == null || symbol.line() > best.line())) best = symbol;
        }
        return best;
    }

    private static @NotNull List<MortiseSymbol> allSymbols(@NotNull MortiseFileScan scan) {
        List<MortiseSymbol> all = new ArrayList<>(scan.declarations());
        all.addAll(scan.members());
        for (MortiseFileScan.Scope scope : scan.localScopes()) all.addAll(scope.symbols());
        return all;
    }

    /* 库单元顶层符号不能在本文件安全重命名：其它文件可能通过 import 引用它 */
    static boolean librarySymbolAt(@NotNull String text,
                                   @NotNull String path,
                                   @NotNull String name,
                                   int offset) {
        MortiseFileScan scan = MortiseSourceScanner.scan(text, path, MortiseSymbol.Origin.CURRENT_FILE);
        MortiseSymbol target = symbolAt(scan, name, lineOf(text, offset));
        return target != null && !target.unitPath().isEmpty();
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
