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
import org.jetbrains.annotations.NotNull;

// 未使用的 import：LSP 关闭时在编辑器里直接标灰，并提供删除修复
public final class MortiseUnusedImportInspection extends LocalInspectionTool {

    @Override
    public @NotNull PsiElementVisitor buildVisitor(@NotNull ProblemsHolder holder, boolean isOnTheFly) {
        PsiFile file = holder.getFile();
        if (file.getFileType() != MortiseFileType.INSTANCE) return PsiElementVisitor.EMPTY_VISITOR;
        return new PsiElementVisitor() {
            @Override
            public void visitFile(@NotNull PsiFile visited) {
                if (MortiseLspSupport.hasRunningClient(file.getProject())) return;
                for (MortiseImportOptimizer.UnusedImport unused : MortiseImportOptimizer.unused(file.getText())) {
                    PsiElement element = file.findElementAt(unused.startOffset());
                    if (element == null) continue;
                    holder.registerProblem(element, "未使用的 import：" + unused.member(),
                            ProblemHighlightType.LIKE_UNUSED_SYMBOL, new RemoveImportFix(unused.lineIndex()));
                }
            }
        };
    }

    private static final class RemoveImportFix implements LocalQuickFix {
        private final int lineIndex;

        private RemoveImportFix(int lineIndex) {
            this.lineIndex = lineIndex;
        }

        @Override
        public @NotNull String getFamilyName() {
            return "删除未使用的 import";
        }

        @Override
        public void applyFix(@NotNull Project project, @NotNull ProblemDescriptor descriptor) {
            PsiElement element = descriptor.getPsiElement();
            if (element == null) return;
            PsiFile file = element.getContainingFile();
            if (file == null) return;
            Document document = PsiDocumentManager.getInstance(project).getDocument(file);
            if (document == null) return;
            int start = document.getLineStartOffset(Math.min(lineIndex, document.getLineCount() - 1));
            int end = document.getLineEndOffset(Math.min(lineIndex, document.getLineCount() - 1));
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
