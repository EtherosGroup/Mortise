/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.format;

import com.intellij.formatting.service.AsyncDocumentFormattingService;
import com.intellij.formatting.service.AsyncFormattingRequest;
import com.intellij.formatting.service.FormattingService;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.util.TextRange;
import com.intellij.psi.PsiFile;
import com.mortise.idea.lang.MortiseFileType;
import com.mortise.idea.lang.MortiseTokenTypes;
import com.mortise.idea.lang.MortiseLexer;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.EnumSet;
import java.util.List;
import java.util.Set;

// 原生「重新格式化代码」/ 保存时格式化
//
// LSP 可用时由语言服务器的格式化服务处理；LSP 关闭或不可用时走随附格式化器
// 选区按行格式化，行首花括号深度决定临时补几层 {，再按行写回
public final class MortiseFormattingService extends AsyncDocumentFormattingService {

    @Override
    public @NotNull Set<Feature> getFeatures() {
        return Collections.unmodifiableSet(EnumSet.of(Feature.AD_HOC_FORMATTING, Feature.FORMAT_FRAGMENTS));
    }

    @Override
    public boolean canFormat(@NotNull PsiFile file) {
        return file.getFileType() == MortiseFileType.INSTANCE && !MortiseLspProvider.isAvailable();
    }

    @Override
    protected @NotNull String getNotificationGroupId() {
        return "Mortise";
    }

    @Override
    protected @NotNull String getName() {
        return "Mortise";
    }

    @Override
    protected @NotNull FormattingTask createFormattingTask(@NotNull AsyncFormattingRequest request) {
        return new Task(request);
    }

    private final class Task implements FormattingTask {
        private final AsyncFormattingRequest request;
        private volatile boolean cancelled;

        private Task(@NotNull AsyncFormattingRequest request) {
            this.request = request;
        }

        @Override
        public void run() {
            try {
                String text = request.getDocumentText();
                MortiseSettings settings = MortiseSettings.getInstance();
                MortiseFormatter.Options options = new MortiseFormatter.Options(
                        settings.formatLineWidth(), settings.isAlignCaseValues());
                List<TextRange> ranges = request.getFormattingRanges();
                String formatted = ranges == null || ranges.isEmpty()
                        ? formatFull(text, options)
                        : formatRanges(text, ranges, options);
                if (cancelled) return;
                request.onTextReady(formatted);
            } catch (Exception e) {
                String message = e.getMessage() == null ? e.toString() : e.getMessage();
                request.onError("Mortise 格式化", message);
            }
        }

        @Override
        public boolean cancel() {
            cancelled = true;
            return true;
        }

        @Override
        public boolean isRunUnderProgress() {
            return true;
        }
    }

    static @NotNull String formatFull(@NotNull String text, @NotNull MortiseFormatter.Options options) throws Exception {
        String newline = text.contains("\r\n") ? "\r\n" : "\n";
        return normalizeNewlines(MortiseFormatter.format(text, options), newline);
    }

    /** 选区按整行格式化：行首花括号深度决定临时补的前缀，多段从后往前替换 */
    static @NotNull String formatRanges(@NotNull String text,
                                        @NotNull List<TextRange> ranges,
                                        @NotNull MortiseFormatter.Options options) throws Exception {
        String newline = text.contains("\r\n") ? "\r\n" : "\n";
        List<TextRange> sorted = new ArrayList<>(ranges);
        sorted.sort((left, right) -> Integer.compare(right.getStartOffset(), left.getStartOffset()));
        String out = text;
        for (TextRange range : sorted) {
            int start = Math.max(0, Math.min(range.getStartOffset(), out.length()));
            int end = Math.max(start, Math.min(range.getEndOffset(), out.length()));
            int lineStart = out.lastIndexOf('\n', Math.max(0, start - 1)) + 1;
            int newlineAt = out.indexOf('\n', end);
            int lineEnd = newlineAt < 0 ? out.length() : newlineAt + 1;
            if (lineStart >= lineEnd) continue;
            String selection = out.substring(lineStart, lineEnd);
            if (selection.trim().isEmpty()) continue;
            int depth = braceDepth(out, lineStart);
            String prefix = depth > 0 ? "{".repeat(depth) + "\n" : "";
            String formatted = MortiseFormatter.format(prefix + selection, options);
            if (depth > 0) {
                String[] lines = formatted.split("\n", -1);
                formatted = String.join("\n", Arrays.asList(lines).subList(Math.min(depth, lines.length), lines.length));
            }
            formatted = normalizeNewlines(formatted, newline);
            out = out.substring(0, lineStart) + formatted + out.substring(lineEnd);
        }
        return out;
    }

    private static int braceDepth(@NotNull String text, int offset) {
        MortiseLexer lexer = new MortiseLexer();
        lexer.start(text, 0, Math.min(offset, text.length()), 0);
        int depth = 0;
        while (lexer.getTokenType() != null) {
            if (lexer.getTokenType() == MortiseTokenTypes.LBRACE) depth++;
            else if (lexer.getTokenType() == MortiseTokenTypes.RBRACE) depth = Math.max(0, depth - 1);
            lexer.advance();
        }
        return depth;
    }

    private static @NotNull String normalizeNewlines(@NotNull String text, @NotNull String newline) {
        if ("\n".equals(newline)) return text;
        return text.replace("\r\n", "\n").replace("\n", "\r\n");
    }
}
