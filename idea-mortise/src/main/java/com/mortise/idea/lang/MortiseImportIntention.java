/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.intention.impl.BaseIntentionAction;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.project.Project;
import com.intellij.psi.PsiDocumentManager;
import com.intellij.psi.PsiFile;
import com.mortise.idea.symbols.MortiseImportInsertHandler;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import com.mortise.idea.symbols.MortiseSymbolIndex;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

// 编译器「未知类型 / 未定义函数」的一键 import
//
// LSP 运行中不触发（注解器本身让位）；LSP 关闭或不可用时从工程/标准库索引找同名可 import 符号
public final class MortiseImportIntention extends BaseIntentionAction {

    private static final Pattern MISSING = Pattern.compile(
            "(?:unknown (?:type|interface|enum|annotation|class)|undefined (?:type|function)|cannot find symbol)"
                    + " '([^']+)'");

    private final MortiseSymbol symbol;

    public MortiseImportIntention(@NotNull MortiseSymbol symbol) {
        this.symbol = symbol;
    }

    /** 诊断文本里的缺失名字；没有匹配时返回 null */
    public static @Nullable String missingName(@NotNull String message) {
        Matcher matcher = MISSING.matcher(message);
        return matcher.find() ? matcher.group(1) : null;
    }

    /** 从诊断文本找可 import 的符号：类型或函数，且不是当前单元自身 */
    public static @Nullable MortiseSymbol resolve(@NotNull PsiFile file, @NotNull String message) {
        String name = missingName(message);
        if (name == null || name.isEmpty()) return null;
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(file.getProject()).snapshot();
        MortiseSymbol found = find(snapshot.projectSymbols(), name);
        if (found == null) found = find(snapshot.stdlibSymbols(), name);
        if (found == null || !found.importable()) return null;
        String unit = MortiseSourceScanner.unitPathOf(file.getText());
        return unit != null && unit.equals(found.unitPath()) ? null : found;
    }

    private static @Nullable MortiseSymbol find(@NotNull java.util.List<MortiseSymbol> symbols,
                                                @NotNull String name) {
        for (MortiseSymbol symbol : symbols) {
            if (!symbol.name().equals(name)) continue;
            if (symbol.kind() == MortiseSymbol.Kind.FUNCTION || symbol.isType()) return symbol;
        }
        return null;
    }

    @Override
    public @NotNull String getText() {
        return "导入 " + symbol.unitPath() + "::" + symbol.name();
    }

    @Override
    public @NotNull String getFamilyName() {
        return "Mortise 导入";
    }

    @Override
    public boolean isAvailable(@NotNull Project project, Editor editor, @NotNull PsiFile file) {
        if (file.getFileType() != MortiseFileType.INSTANCE) return false;
        if (editor == null) return false;
        return MortiseImportInsertHandler.compute(editor.getDocument().getText(), symbol) != null;
    }

    @Override
    public void invoke(@NotNull Project project, Editor editor, @NotNull PsiFile file) {
        if (editor == null) return;
        MortiseImportInsertHandler.Edit edit = MortiseImportInsertHandler.compute(
                editor.getDocument().getText(), symbol);
        if (edit == null) return;
        editor.getDocument().insertString(edit.offset(), edit.text());
        PsiDocumentManager.getInstance(project).commitDocument(editor.getDocument());
    }

    @Override
    public boolean startInWriteAction() {
        return true;
    }
}
