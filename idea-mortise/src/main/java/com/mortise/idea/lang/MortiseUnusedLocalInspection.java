/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInspection.LocalInspectionTool;
import com.intellij.codeInspection.LocalQuickFix;
import com.intellij.codeInspection.ProblemDescriptor;
import com.intellij.codeInspection.ProblemHighlightType;
import com.intellij.codeInspection.ProblemsHolder;
import com.intellij.openapi.command.WriteCommandAction;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.project.Project;
import com.intellij.psi.PsiDocumentManager;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiElementVisitor;
import com.intellij.psi.PsiFile;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.symbols.MortiseFileScan;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import org.jetbrains.annotations.NotNull;

import java.util.LinkedHashSet;
import java.util.Set;

// 未使用的局部变量：LSP 关闭时标灰只在声明行出现一次的 variable
//
// 形参不标（签名由接口决定）；同名遮蔽/嵌套作用域用 token 计数，只做保守提示
public final class MortiseUnusedLocalInspection extends LocalInspectionTool {

    @Override
    public @NotNull PsiElementVisitor buildVisitor(@NotNull ProblemsHolder holder, boolean isOnTheFly) {
        PsiFile file = holder.getFile();
        if (file.getFileType() != MortiseFileType.INSTANCE) return PsiElementVisitor.EMPTY_VISITOR;
        return new PsiElementVisitor() {
            @Override
            public void visitFile(@NotNull PsiFile visited) {
                if (MortiseLspSupport.hasRunningClient(file.getProject())) return;
                String text = file.getText();
                String path = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
                MortiseFileScan scan = MortiseSourceScanner.scan(text, path, MortiseSymbol.Origin.CURRENT_FILE);
                Set<String> seen = new LinkedHashSet<>();
                for (MortiseFileScan.Scope scope : scan.localScopes()) {
                    for (MortiseSymbol symbol : scope.symbols()) {
                        if (symbol.kind() != MortiseSymbol.Kind.VARIABLE) continue;
                        String key = symbol.line() + "|" + symbol.name();
                        if (!seen.add(key)) continue;
                        if (countName(text, scope.startOffset(), scope.endOffset(), symbol.name()) > 1) continue;
                        PsiElement element = elementAt(file, text, symbol.line(), symbol.name());
                        if (element == null) continue;
                        holder.registerProblem(element, "未使用的局部变量：" + symbol.name(),
                                ProblemHighlightType.LIKE_UNUSED_SYMBOL, new RemoveLineFix(symbol.line()));
                    }
                }
            }
        };
    }

    private static int countName(@NotNull String text, int start, int end, @NotNull String name) {
        int count = 0;
        MortiseLexer lexer = new MortiseLexer();
        lexer.start(text);
        while (lexer.getTokenType() != null) {
            int tokenStart = lexer.getTokenStart();
            if (tokenStart >= end) break;
            if (tokenStart >= start && lexer.getTokenEnd() <= end
                    && isName(lexer.getTokenType()) && name.contentEquals(lexer.getTokenText())) {
                count++;
            }
            lexer.advance();
        }
        return count;
    }

    private static boolean isName(@NotNull com.intellij.psi.tree.IElementType type) {
        return type == MortiseTokenTypes.IDENTIFIER
                || type == MortiseTokenTypes.TYPE_DECLARATION
                || type == MortiseTokenTypes.TYPE_REFERENCE
                || type == MortiseTokenTypes.TYPE_ARGUMENT;
    }

    private static PsiElement elementAt(@NotNull PsiFile file, @NotNull String text, int line, @NotNull String name) {
        int lineStart = 0;
        for (int i = 1; i < line; i++) {
            int next = text.indexOf('\n', lineStart);
            if (next < 0) return null;
            lineStart = next + 1;
        }
        int lineEnd = text.indexOf('\n', lineStart);
        if (lineEnd < 0) lineEnd = text.length();
        int index = text.substring(lineStart, lineEnd).indexOf(name);
        if (index < 0) return null;
        return file.findElementAt(lineStart + index);
    }

    private static final class RemoveLineFix implements LocalQuickFix {
        private final int line;

        private RemoveLineFix(int line) {
            this.line = line;
        }

        @Override
        public @NotNull String getFamilyName() {
            return "删除未使用的局部变量";
        }

        @Override
        public void applyFix(@NotNull Project project, @NotNull ProblemDescriptor descriptor) {
            PsiElement element = descriptor.getPsiElement();
            if (element == null) return;
            PsiFile file = element.getContainingFile();
            if (file == null) return;
            Document document = PsiDocumentManager.getInstance(project).getDocument(file);
            if (document == null) return;
            int lineIndex = (int) Math.max(0, Math.min((long) line - 1, document.getLineCount() - 1L));
            int start = document.getLineStartOffset(lineIndex);
            int end = document.getLineEndOffset(lineIndex);
            if (end < document.getTextLength()) end++;
            int from = start;
            int to = end;
            WriteCommandAction.runWriteCommandAction(project, () -> {
                if (from < to && to <= document.getTextLength()) document.deleteString(from, to);
                PsiDocumentManager.getInstance(project).commitDocument(document);
            });
        }
    }
}
