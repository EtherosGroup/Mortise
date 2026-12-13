/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.codeInsight.completion.CompletionParameters;
import com.intellij.codeInsight.completion.InsertHandler;
import com.intellij.codeInsight.completion.InsertionContext;
import com.intellij.codeInsight.lookup.LookupElement;
import com.intellij.codeInsight.lookup.LookupElementDecorator;
import com.intellij.openapi.project.Project;
import com.intellij.platform.lsp.api.customization.LspCompletionSupport;
import com.mortise.idea.symbols.MortiseImportInsertHandler;
import com.mortise.idea.symbols.MortiseSymbol;
import com.mortise.idea.symbols.MortiseSymbolIndex;
import org.eclipse.lsp4j.CompletionItem;
import org.eclipse.lsp4j.CompletionItemKind;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// LSP 补全项接入自动 import
//
// 本地补全在 LSP 运行中只给局部变量与形参，声明级符号由服务器给
// 从服务器选中跨单元类型/函数时，插入名字后再补 import（同单元/已导入时不插）
public final class MortiseLspCompletionSupport extends LspCompletionSupport {

    @Override
    public @NotNull LookupElement createLookupElement(@NotNull CompletionParameters parameters,
                                                      @NotNull CompletionItem item) {
        LookupElement delegate = super.createLookupElement(parameters, item);
        MortiseSymbol symbol = importableSymbol(parameters.getPosition().getProject(), item);
        if (symbol == null) return delegate;
        InsertHandler<LookupElementDecorator<LookupElement>> handler =
                new InsertHandler<>() {
                    @Override
                    public void handleInsert(@NotNull InsertionContext context,
                                             @NotNull LookupElementDecorator<LookupElement> element) {
                        /* 平台已插入 lookup 字符串；先执行服务器项的插入处理器（textEdit/snippet），再补 import */
                        element.getDelegate().handleInsert(context);
                        new MortiseImportInsertHandler(symbol).handleInsert(context, element.getDelegate());
                    }
                };
        return LookupElementDecorator.withInsertHandler(delegate, handler);
    }

    /* 只对顶层类型/函数的 LSP 项补 import；成员、关键字、变量都不碰 */
    static @Nullable MortiseSymbol importableSymbol(@NotNull Project project, @NotNull CompletionItem item) {
        CompletionItemKind kind = item.getKind();
        if (kind != CompletionItemKind.Class && kind != CompletionItemKind.Interface
                && kind != CompletionItemKind.Enum && kind != CompletionItemKind.Function) {
            return null;
        }
        String label = item.getLabel();
        if (label == null || label.isEmpty()) return null;
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        for (MortiseSymbol symbol : snapshot.projectSymbols()) {
            if (matches(symbol, label)) return symbol;
        }
        for (MortiseSymbol symbol : snapshot.stdlibSymbols()) {
            if (matches(symbol, label)) return symbol;
        }
        return null;
    }

    private static boolean matches(@NotNull MortiseSymbol symbol, @NotNull String label) {
        return symbol.name().equals(label) && symbol.importable()
                && (symbol.isType() || symbol.kind() == MortiseSymbol.Kind.FUNCTION);
    }
}
