/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.annotation.AnnotationHolder;
import com.intellij.lang.annotation.ExternalAnnotator;
import com.intellij.lang.annotation.HighlightSeverity;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.project.DumbAware;
import com.intellij.openapi.util.TextRange;
import com.intellij.psi.PsiFile;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.symbols.MortiseSymbol;
import com.mortise.idea.toolchain.CompilerRunner;
import com.mortise.idea.toolchain.Diagnostics;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

// 编译器诊断的外部注解器
//
// 收集期在后台把编辑器文本写到源文件同目录的快照并跑 mortisec --check
// 结果按 1 起行号 + 0 起列号映射回文档（compiler/src/main.c 的列号从 0 起）
// 开关取设置页的编译器诊断与警告两项，关闭时两阶段空跑
public final class MortiseCompilerAnnotator extends ExternalAnnotator<MortiseCompilerAnnotator.Request, MortiseCompilerAnnotator.Result>
        implements DumbAware {

    /** 收集期快照：文件路径 + 文本 */
    public record Request(@NotNull String path, @NotNull String text, boolean warnings) {
    }

    /** 注解期结果：文本 + 诊断 */
    public record Result(@NotNull String text, @NotNull List<Diagnostics.Diagnostic> diagnostics) {
    }

    @Override
    public @Nullable Request collectInformation(@NotNull PsiFile file) {
        MortiseSettings settings = MortiseSettings.getInstance();
        if (!settings.isCompilerDiagnostics()) {
            return null;
        }
        // LSP 可用时诊断由语言服务器发布：注解器再跑一遍会为每个文件多起一个 mortisec 进程，
        // 两份诊断在编辑器里叠加（同一行两条相同波浪线）
        // 判据取「LSP 可用」而非「LSP 开关」：Node 或运行时缺失时 LSP 起不来，
        // 此时注解器继续工作
        if (com.mortise.idea.lsp.MortiseLspProvider.isAvailable()) {
            return null;
        }
        String path = sourcePath(file);
        if (path == null) {
            return null;
        }
        return new Request(path, file.getText(), settings.isWarnings());
    }

    @Override
    public @Nullable Result doAnnotate(@Nullable Request request) {
        if (request == null) {
            return null;
        }
        try {
            CompilerRunner.Result result = CompilerRunner.checkText(
                    null, Path.of(request.path()), request.text(), request.warnings());
            Diagnostics.Report report = Diagnostics.parse(result.stdout());
            if (report == null) {
                return null;
            }
            return new Result(request.text(), report.diagnostics());
        } catch (CompilerRunner.MissingCompilerException e) {
            // 未配置编译器，静默返回
            return null;
        } catch (Exception e) {
            return null;
        }
    }

    @Override
    public void apply(@NotNull PsiFile file, @Nullable Result result, @NotNull AnnotationHolder holder) {
        if (result == null || result.diagnostics().isEmpty()) {
            return;
        }
        Document document = file.getViewProvider().getDocument();
        if (document == null) {
            return;
        }
        List<Diagnostics.Diagnostic> sorted = new ArrayList<>(result.diagnostics());
        sorted.sort((a, b) -> a.line() != b.line() ? Integer.compare(a.line(), b.line())
                : Integer.compare(a.column(), b.column()));
        for (Diagnostics.Diagnostic diagnostic : sorted) {
            TextRange range = rangeOf(document, diagnostic);
            if (range == null) {
                continue;
            }
            HighlightSeverity severity = diagnostic.severity() == Diagnostics.Severity.WARNING
                    ? HighlightSeverity.WARNING
                    : HighlightSeverity.ERROR;
            var builder = holder.newAnnotation(severity, diagnostic.message()).range(range);
            MortiseSymbol symbol = MortiseImportIntention.resolve(file, diagnostic.message());
            if (symbol != null) builder = builder.withFix(new MortiseImportIntention(symbol));
            builder.create();
        }
    }

    // 诊断位置到文档范围：行号 1 起、列号 0 起，越界回退到整行
    private static @Nullable TextRange rangeOf(Document document, Diagnostics.Diagnostic diagnostic) {
        int lineCount = document.getLineCount();
        if (lineCount == 0) {
            return null;
        }
        int line = Math.min(Math.max(diagnostic.line(), 1), lineCount) - 1;
        int lineStart = document.getLineStartOffset(line);
        int lineEnd = document.getLineEndOffset(line);
        int column = Math.max(diagnostic.column(), 0);
        int start = Math.min(lineStart + column, lineEnd);
        if (start >= lineEnd) {
            start = lineStart;
        }
        int end = Math.min(start + 1, Math.max(lineEnd, start + 1));
        return new TextRange(start, Math.min(end, document.getTextLength()));
    }

    // 源文件绝对路径，无本地文件时返回 null
    private static @Nullable String sourcePath(PsiFile file) {
        var virtualFile = file.getVirtualFile();
        if (virtualFile == null || !virtualFile.isInLocalFileSystem()) {
            return null;
        }
        return virtualFile.getPath();
    }

    // 空结果：收集期未开启时跳过注解
    static Result emptyResult() {
        return new Result("", Collections.emptyList());
    }
}
