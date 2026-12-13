/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.actionSystem.CommonDataKeys;
import com.intellij.openapi.actionSystem.DataContext;
import com.intellij.openapi.command.WriteCommandAction;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.fileEditor.FileDocumentManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.ui.InputValidator;
import com.intellij.openapi.ui.Messages;
import com.intellij.psi.PsiDocumentManager;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.psi.tree.IElementType;
import com.intellij.refactoring.rename.RenameHandler;
import com.mortise.idea.lsp.MortiseLspSupport;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// 本地重命名（Shift+F6）兜底
//
// LSP 运行中让位给语言服务器；LSP 不在时按当前文件同名标识符替换
// 局部变量/形参只改本函数体，字段/方法/类型改整个文件
public final class MortiseRenameHandler implements RenameHandler {

    @Override
    public boolean isAvailableOnDataContext(@NotNull DataContext dataContext) {
        Project project = dataContext.getData(CommonDataKeys.PROJECT);
        Editor editor = dataContext.getData(CommonDataKeys.EDITOR);
        PsiFile file = dataContext.getData(CommonDataKeys.PSI_FILE);
        if (project == null || editor == null || file == null) return false;
        if (file.getFileType() != MortiseFileType.INSTANCE) return false;
        if (MortiseLspSupport.hasRunningClient(project)) return false;
        int offset = editor.getCaretModel().getOffset();
        String name = nameAt(file, offset);
        String path = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
        return name != null && MortiseUsageSearch.declaredInFile(file.getText(), path, name)
                && MortiseRename.safe(file.getText(), path, name, offset);
    }

    @Override
    public void invoke(@NotNull Project project, Editor editor, @NotNull PsiFile file,
                       @NotNull DataContext dataContext) {
        if (editor == null || !available(project, file)) return;
        int offset = editor.getCaretModel().getOffset();
        String name = nameAt(file, offset);
        if (name == null) return;
        String path = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
        if (!MortiseUsageSearch.declaredInFile(file.getText(), path, name)
                || !MortiseRename.safe(file.getText(), path, name, offset)) return;
        String newName = askName(project, name);
        if (newName == null) return;
        apply(project, file, name, offset, newName);
    }

    @Override
    public void invoke(@NotNull Project project, PsiElement @NotNull [] elements,
                       @NotNull DataContext dataContext) {
        if (elements.length == 0) return;
        PsiElement element = elements[0];
        PsiFile file = element.getContainingFile();
        if (file == null || !available(project, file)) return;
        String name = element.getText();
        if (name.isEmpty() || MortiseKeywords.isWord(name)) return;
        String path = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
        if (!MortiseUsageSearch.declaredInFile(file.getText(), path, name)
                || !MortiseRename.safe(file.getText(), path, name, element.getTextOffset())) return;
        String newName = askName(project, name);
        if (newName == null) return;
        apply(project, file, name, element.getTextOffset(), newName);
    }

    private static boolean available(@NotNull Project project, @NotNull PsiFile file) {
        return file.getFileType() == MortiseFileType.INSTANCE && !MortiseLspSupport.hasRunningClient(project);
    }

    private static @Nullable String nameAt(@NotNull PsiFile file, int offset) {
        PsiElement element = file.findElementAt(offset);
        if (element == null && offset > 0) element = file.findElementAt(offset - 1);
        if (element == null) return null;
        IElementType type = element.getNode() == null ? null : element.getNode().getElementType();
        if (type != MortiseTokenTypes.IDENTIFIER
                && type != MortiseTokenTypes.TYPE_DECLARATION
                && type != MortiseTokenTypes.TYPE_REFERENCE
                && type != MortiseTokenTypes.TYPE_ARGUMENT) {
            return null;
        }
        String text = element.getText();
        return text.isEmpty() || MortiseKeywords.isWord(text) ? null : text;
    }

    private static @Nullable String askName(@NotNull Project project, @NotNull String oldName) {
        return Messages.showInputDialog(project, "新名称", "重命名 " + oldName, Messages.getQuestionIcon(),
                oldName, new InputValidator() {
                    @Override
                    public boolean checkInput(String input) {
                        return valid(input);
                    }

                    @Override
                    public boolean canClose(String input) {
                        return valid(input) && !input.equals(oldName);
                    }
                });
    }

    private static boolean valid(@Nullable String input) {
        if (input == null || input.isEmpty() || MortiseKeywords.isWord(input)) return false;
        if (!Character.isLetter(input.charAt(0)) && input.charAt(0) != '_') return false;
        for (int i = 1; i < input.length(); i++) {
            char ch = input.charAt(i);
            if (!Character.isLetterOrDigit(ch) && ch != '_') return false;
        }
        return true;
    }

    private static void apply(@NotNull Project project, @NotNull PsiFile file,
                              @NotNull String name, int offset, @NotNull String newName) {
        Document document = FileDocumentManager.getInstance().getDocument(file.getVirtualFile());
        if (document == null) return;
        String path = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
        String renamed = MortiseRename.rename(document.getText(), path, name, offset, newName);
        if (renamed.equals(document.getText())) return;
        WriteCommandAction.runWriteCommandAction(project, "重命名 " + name, null, () -> {
            document.setText(renamed);
            PsiDocumentManager.getInstance(project).commitDocument(document);
        });
    }
}
