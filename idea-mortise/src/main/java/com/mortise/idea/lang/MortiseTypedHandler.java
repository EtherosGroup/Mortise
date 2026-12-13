/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.editorActions.TypedHandlerDelegate;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.fileTypes.FileType;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.util.Key;
import com.intellij.psi.PsiFile;
import com.mortise.idea.symbols.MortiseImportInsertHandler;
import org.jetbrains.annotations.NotNull;

// 字符串 / 注释里的括号不自动闭合
//
// 平台的通用括号补全在 charTyped 之后才插入闭合符，这里用 beforeCharTyped 记录原本是否已有闭合符
// charTyped 发现处于字符串/注释且原本没有闭合符时，延后一次删除平台插入的字符
public final class MortiseTypedHandler extends TypedHandlerDelegate {

    private static final Key<Boolean> HAD_CLOSING = Key.create("mortise.typed.hadClosing");

    @Override
    public @NotNull Result beforeCharTyped(char c, @NotNull Project project, @NotNull Editor editor,
                                           @NotNull PsiFile file, @NotNull FileType fileType) {
        if (file.getFileType() != MortiseFileType.INSTANCE) return Result.CONTINUE;
        if (closingOf(c) == 0) return Result.CONTINUE;
        String text = editor.getDocument().getText();
        int offset = editor.getCaretModel().getOffset();
        editor.putUserData(HAD_CLOSING, offset < text.length() && text.charAt(offset) == closingOf(c));
        return Result.CONTINUE;
    }

    @Override
    public @NotNull Result charTyped(char c, @NotNull Project project, @NotNull Editor editor, @NotNull PsiFile file) {
        if (file.getFileType() != MortiseFileType.INSTANCE) return Result.CONTINUE;
        char closing = closingOf(c);
        if (closing == 0) return Result.CONTINUE;
        Boolean hadClosing = editor.getUserData(HAD_CLOSING);
        editor.putUserData(HAD_CLOSING, null);
        Document document = editor.getDocument();
        int offset = editor.getCaretModel().getOffset();
        String text = document.getText();
        if (offset <= 0 || offset > text.length() || text.charAt(offset - 1) != c) return Result.CONTINUE;
        if (!isLiteral(text, offset)) return Result.CONTINUE;
        if (Boolean.TRUE.equals(hadClosing)) return Result.CONTINUE;
        ApplicationManager.getApplication().invokeLater(() -> {
            if (editor.isDisposed()) return;
            Document current = editor.getDocument();
            int caret = editor.getCaretModel().getOffset();
            String value = current.getText();
            if (caret < value.length() && value.charAt(caret) == closing) {
                current.deleteString(caret, caret + 1);
            }
        });
        return Result.CONTINUE;
    }

    private static char closingOf(char c) {
        return switch (c) {
            case '{' -> '}';
            case '(' -> ')';
            case '[' -> ']';
            default -> 0;
        };
    }

    /* 与 import 插入同一份掩码：字符串、字符、行/块注释都变成空格 */
    private static boolean isLiteral(@NotNull String text, int offset) {
        String masked = MortiseImportInsertHandler.maskCommentsAndStrings(text);
        return offset >= 0 && offset < masked.length() && masked.charAt(offset) == ' ';
    }
}
