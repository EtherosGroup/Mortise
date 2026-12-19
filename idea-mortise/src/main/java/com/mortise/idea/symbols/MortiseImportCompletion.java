/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.codeInsight.completion.CompletionParameters;
import com.intellij.codeInsight.completion.CompletionResultSet;
import com.intellij.codeInsight.lookup.LookupElementBuilder;
import com.intellij.icons.AllIcons;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.project.Project;
import com.intellij.psi.PsiDocumentManager;
import com.intellij.psi.PsiFile;
import com.mortise.idea.lang.MortiseFileType;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// LSP 关闭时的 import 补全
//
// 输入 import mortise.util. 补命名空间路径；输入 import mortise.util.map::Ma 补该单元的顶层声明
// 路径来自工程库单元与标准库的 unitPath，与 LSP 服务器的补全同源
public final class MortiseImportCompletion {

    private static final Pattern MEMBER = Pattern.compile(
            "^\\s*import\\s+([A-Za-z0-9_.]+)\\s*::\\s*([A-Za-z0-9_*]*)$");
    private static final Pattern PATH = Pattern.compile(
            "^\\s*import\\s+([A-Za-z0-9_.]*)$");

    private MortiseImportCompletion() {
    }

    record Context(@Nullable String unitPath, @NotNull String prefix) {
    }

    static @Nullable Context context(@NotNull String text, int caret) {
        int lineStart = text.lastIndexOf('\n', Math.max(0, caret - 1)) + 1;
        String before = text.substring(lineStart, Math.max(lineStart, caret));
        Matcher member = MEMBER.matcher(before);
        if (member.find()) return new Context(member.group(1), member.group(2));
        Matcher path = PATH.matcher(before);
        if (path.find()) return new Context(null, path.group(1));
        return null;
    }

    public static void contribute(@NotNull CompletionParameters parameters, @NotNull CompletionResultSet result) {
        PsiFile file = parameters.getOriginalFile();
        if (file.getFileType() != MortiseFileType.INSTANCE) return;
        Context context = context(file.getText(), parameters.getOffset());
        if (context == null) return;
        Project project = file.getProject();
        if (context.unitPath() == null) {
            for (String unit : namespaces(project)) {
                if (!unit.startsWith(context.prefix())) continue;
                result.addElement(LookupElementBuilder.create(unit)
                        .withIcon(AllIcons.Nodes.Module)
                        .withTypeText("命名空间")
                        .withTailText("  import", true)
                        .withInsertHandler((ctx, item) -> {
                            int tail = ctx.getTailOffset();
                            Document document = ctx.getDocument();
                            if (tail >= 0 && tail <= document.getTextLength()
                                    && !document.getText().startsWith("::", tail)) {
                                document.insertString(tail, "::");
                                ctx.getEditor().getCaretModel().moveToOffset(tail + 2);
                                PsiDocumentManager.getInstance(ctx.getProject())
                                        .commitDocument(document);
                            }
                        }));
            }
            return;
        }
        List<MortiseSymbol> symbols = members(project, context.unitPath(), context.prefix());
        if (context.prefix().isEmpty() || "*".startsWith(context.prefix())) {
            result.addElement(LookupElementBuilder.create("*").withTypeText("通配导入"));
        }
        for (MortiseSymbol symbol : symbols) {
            result.addElement(LookupElementBuilder.create(symbol.name())
                    .withIcon(symbol.isType() ? AllIcons.Nodes.Class : AllIcons.Nodes.Function)
                    .withTypeText(symbol.detail())
                    .withTailText("  " + symbol.unitPath(), true));
        }
    }

    static @NotNull String namespaceInsertion(@NotNull String unit) {
        return unit + "::";
    }

    static @NotNull List<String> namespaces(@NotNull Project project) {
        Set<String> units = new LinkedHashSet<>();
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        for (MortiseSymbol symbol : snapshot.projectSymbols()) units.add(symbol.unitPath());
        for (MortiseSymbol symbol : snapshot.stdlibSymbols()) units.add(symbol.unitPath());
        units.remove("");
        List<String> sorted = new ArrayList<>(units);
        sorted.sort(String::compareTo);
        return sorted;
    }

    static @NotNull List<MortiseSymbol> members(@NotNull Project project,
                                                @NotNull String unitPath,
                                                @NotNull String prefix) {
        List<MortiseSymbol> members = new ArrayList<>();
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        addMembers(members, snapshot.projectSymbols(), unitPath, prefix);
        addMembers(members, snapshot.stdlibSymbols(), unitPath, prefix);
        return members;
    }

    private static void addMembers(@NotNull List<MortiseSymbol> out,
                                   @NotNull List<MortiseSymbol> symbols,
                                   @NotNull String unitPath,
                                   @NotNull String prefix) {
        for (MortiseSymbol symbol : symbols) {
            if (!unitPath.equals(symbol.unitPath())) continue;
            if (!prefix.isEmpty() && !MortiseSymbolCompletion.matches(prefix, symbol.name())) continue;
            out.add(symbol);
        }
    }
}
