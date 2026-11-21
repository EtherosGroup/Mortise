/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.editorActions.enter.EnterHandlerDelegate;
import com.intellij.openapi.actionSystem.DataContext;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.editor.actionSystem.EditorActionHandler;
import com.intellij.openapi.util.Ref;
import com.intellij.openapi.util.TextRange;
import com.intellij.psi.PsiFile;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

/**
 * 回车缩进
 *
 * 词法树是扁平 token、没有格式化模型，平台默认回车只按上一行原样缩进，
 * `{` 之后回车不会多缩一层；这里按括号深度算出目标缩进后补一次缩进
 */
public final class MortiseEnterHandler implements EnterHandlerDelegate {

    private static final String INDENT = "    ";

    @Override
    public Result postProcessEnter(@NotNull PsiFile file,
                                   @NotNull Editor editor,
                                   @NotNull DataContext dataContext) {
        if (!file.getLanguage().isKindOf(MortiseLanguage.INSTANCE)) return Result.Continue;
        Document document = editor.getDocument();
        int offset = editor.getCaretModel().getOffset();
        if (offset <= 0 || offset > document.getTextLength()) return Result.Continue;

        CharSequence text = document.getCharsSequence();
        int line = document.getLineNumber(offset);
        int lineStart = document.getLineStartOffset(line);

        /* 只在整行只有空白时纠正：用户已输入内容说明自己控制缩进 */
        for (int index = lineStart; index < offset; index++) {
            if (!Character.isWhitespace(text.charAt(index))) return Result.Continue;
        }

        int previousLine = line - 1;
        if (previousLine < 0) return Result.Continue;
        int previousStart = document.getLineStartOffset(previousLine);
        int previousEnd = document.getLineEndOffset(previousLine);

        String previous = text.subSequence(previousStart, previousEnd).toString();
        String previousIndent = leadingWhitespace(previous);
        String stripped = previous.substring(previousIndent.length()).stripTrailing();

        /*
         * 行首花括号深度就是该行应有的缩进层数：`{` 已经把下一层算进去了，
         * 只有 case / default 标签的正文要比标签多一层
         */
        int depth = depthAt(document.getCharsSequence(), lineStart);
        boolean caseBody = stripped.startsWith("case ") || stripped.startsWith("default:");
        int target = depth + (caseBody ? 1 : 0);

        String desired = INDENT.repeat(Math.max(0, target));
        if (desired.equals(text.subSequence(lineStart, offset).toString())) return Result.Continue;

        TextRange range = new TextRange(lineStart, offset);
        document.replaceString(range.getStartOffset(), range.getEndOffset(), desired);
        editor.getCaretModel().moveToOffset(lineStart + desired.length());
        return Result.Stop;
    }

    @Override
    public Result preprocessEnter(@NotNull PsiFile file,
                                  @NotNull Editor editor,
                                  @NotNull Ref<Integer> caretOffset,
                                  @NotNull Ref<Integer> caretAdvance,
                                  @NotNull DataContext dataContext,
                                  @Nullable EditorActionHandler originalHandler) {
        return Result.Continue;
    }

    /** 该行起点的括号深度（花括号计数，跳过注释与字符串里的括号） */
    private static int depthAt(@NotNull CharSequence text, int offset) {
        int depth = 0;
        int index = 0;
        while (index < offset) {
            char ch = text.charAt(index);
            if (ch == '/' && index + 1 < offset && text.charAt(index + 1) == '/') {
                while (index < offset && text.charAt(index) != '\n') index++;
                continue;
            }
            if (ch == '/' && index + 1 < offset && text.charAt(index + 1) == '*') {
                index += 2;
                while (index + 1 < offset && !(text.charAt(index) == '*' && text.charAt(index + 1) == '/')) index++;
                index += 2;
                continue;
            }
            if (ch == '"' || ch == '\'') {
                char quote = ch;
                index++;
                while (index < offset) {
                    char current = text.charAt(index);
                    if (current == '\\') {
                        index += 2;
                        continue;
                    }
                    index++;
                    if (current == quote) break;
                }
                continue;
            }
            if (ch == '{') depth++;
            else if (ch == '}') depth = Math.max(0, depth - 1);
            index++;
        }
        return depth;
    }

    private static @NotNull String leadingWhitespace(@NotNull String line) {
        int index = 0;
        while (index < line.length() && (line.charAt(index) == ' ' || line.charAt(index) == '\t')) index++;
        return line.substring(0, index);
    }
}
