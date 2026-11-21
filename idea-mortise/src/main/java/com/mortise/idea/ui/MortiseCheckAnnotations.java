/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.editor.event.DocumentEvent;
import com.intellij.openapi.editor.event.DocumentListener;
import com.intellij.openapi.editor.markup.EffectType;
import com.intellij.openapi.editor.markup.HighlighterLayer;
import com.intellij.openapi.editor.markup.HighlighterTargetArea;
import com.intellij.openapi.editor.markup.RangeHighlighter;
import com.intellij.openapi.editor.markup.TextAttributes;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.util.TextRange;
import com.intellij.ui.JBColor;
import com.mortise.idea.toolchain.Diagnostics;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.List;

/*
 * 检查结果标注：用 RangeHighlighter 在编辑器里画波浪线 + 侧栏标记
 * 不进高亮系统（不改 lang/ 包的 annotator），结果只反映最近一次手动检查
 * 文档内容一变就清空，避免标注位置过期
 */
public final class MortiseCheckAnnotations {

    private static final List<RangeHighlighter> ACTIVE = new ArrayList<>();
    private static @Nullable Document watched;
    private static final DocumentListener DOCUMENT_LISTENER = new DocumentListener() {
        @Override
        public void documentChanged(@NotNull DocumentEvent event) {
            clear();
        }
    };

    private MortiseCheckAnnotations() {
    }

    public static void apply(@NotNull Project project, @NotNull Editor editor, @NotNull List<Diagnostics.Item> items) {
        clear();
        if (editor.isDisposed()) return;
        Document document = editor.getDocument();
        watch(project, document);
        for (Diagnostics.Item item : items) {
            if (item.fileLevel()) continue;
            TextRange range = rangeOf(document, item.line(), item.column(), item.message());
            if (range == null) continue;
            boolean error = item.severity() == Diagnostics.Severity.ERROR;
            TextAttributes attributes = new TextAttributes(
                    null,
                    null,
                    error ? JBColor.RED : JBColor.ORANGE,
                    EffectType.WAVE_UNDERSCORE,
                    0);
            RangeHighlighter highlighter = editor.getMarkupModel().addRangeHighlighter(
                    range.getStartOffset(),
                    range.getEndOffset(),
                    error ? HighlighterLayer.ERROR : HighlighterLayer.WARNING,
                    attributes,
                    HighlighterTargetArea.EXACT_RANGE);
            if (highlighter != null) {
                highlighter.setErrorStripeMarkColor(error ? JBColor.RED : JBColor.ORANGE);
                highlighter.setErrorStripeTooltip(item.message());
                ACTIVE.add(highlighter);
            }
        }
    }

    public static void clear() {
        unwatch();
        for (RangeHighlighter highlighter : ACTIVE) {
            try {
                highlighter.dispose();
            } catch (RuntimeException ignored) {
                // 编辑器已关闭
            }
        }
        ACTIVE.clear();
    }

    // 文档一改就清空：标注位置随编辑失效
    private static void watch(@NotNull Project project, @NotNull Document document) {
        if (watched == document) return;
        unwatch();
        watched = document;
        document.addDocumentListener(DOCUMENT_LISTENER, project);
    }

    private static void unwatch() {
        if (watched == null) return;
        try {
            watched.removeDocumentListener(DOCUMENT_LISTENER);
        } catch (RuntimeException ignored) {
            // 文档已释放
        }
        watched = null;
    }

    // 位置缺失或越界时退化为整行；行号 1 起、列号 0 起（mortisec --diagnostics-json）
    private static TextRange rangeOf(@NotNull Document document, int line, int column, @NotNull String message) {
        int lineIndex = line - 1;
        if (lineIndex < 0 || lineIndex >= document.getLineCount()) return null;
        int lineStart = document.getLineStartOffset(lineIndex);
        int lineEnd = document.getLineEndOffset(lineIndex);
        if (lineEnd <= lineStart) return new TextRange(lineStart, lineStart);
        int length = Math.max(1, symbolLength(message));
        int start = Math.min(lineStart + Math.max(0, column), lineEnd - 1);
        int end = Math.min(start + length, lineEnd);
        return new TextRange(start, Math.max(start, end));
    }

    // 消息里第一个引号内的符号长度；拿不到就用 1
    private static int symbolLength(@NotNull String message) {
        for (String quote : new String[]{"'", "\"", "`"}) {
            int first = message.indexOf(quote);
            if (first < 0) continue;
            int second = message.indexOf(quote, first + 1);
            if (second > first + 1) return Math.max(1, second - first - 1);
        }
        return 1;
    }
}
