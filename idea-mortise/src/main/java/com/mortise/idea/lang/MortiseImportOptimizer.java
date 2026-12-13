/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.ImportOptimizer;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.project.Project;
import com.intellij.psi.PsiDocumentManager;
import com.intellij.psi.PsiFile;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.symbols.MortiseImportInsertHandler;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// 原生「优化导入」（Ctrl+Alt+O）
//
// LSP 开启时由语言服务器的 organizeImports 处理，本地不重复提供
// LSP 关闭或不可用时：文件头 import 段删除未使用的成员导入、去重、排序；通配导入与路径导入保守保留
public final class MortiseImportOptimizer implements ImportOptimizer {

    private static final Pattern IMPORT = Pattern.compile(
            "^import\\s+([A-Za-z0-9_.]+)(?:\\s*::\\s*([A-Za-z0-9_*]+))?\\s*;$");

    @Override
    public boolean supports(@NotNull PsiFile file) {
        return file.getFileType() == MortiseFileType.INSTANCE && !MortiseLspProvider.isAvailable();
    }

    @Override
    public @NotNull Runnable processFile(@NotNull PsiFile file) {
        Project project = file.getProject();
        Document document = PsiDocumentManager.getInstance(project).getDocument(file);
        if (document == null) return () -> {
        };
        return () -> {
            /* 在写命令里按当前文本重算，避免从打开到执行之间文档又变 */
            String before = document.getText();
            String after = compute(before);
            if (after == null || after.equals(before)) return;
            document.setText(after);
            PsiDocumentManager.getInstance(project).commitDocument(document);
        };
    }

    record UnusedImport(int lineIndex, int startOffset, int endOffset, @NotNull String member) {
    }

    /** 供 inspection 使用：文件头里未使用的成员导入，偏移基于传入文本 */
    public static @NotNull List<UnusedImport> unused(@NotNull String text) {
        String normalized = text.replace("\r\n", "\n");
        String masked = MortiseImportInsertHandler.maskCommentsAndStrings(normalized);
        String[] lines = normalized.split("\n", -1);
        String[] maskedLines = masked.split("\n", -1);
        List<Integer> importIndexes = new ArrayList<>();
        for (int i = 0; i < maskedLines.length; i++) {
            String trimmed = maskedLines[i].trim();
            if (trimmed.isEmpty()) continue;
            if (trimmed.startsWith("package ")) continue;
            if (trimmed.startsWith("import ") && trimmed.endsWith(";")) {
                importIndexes.add(i);
                continue;
            }
            break;
        }
        if (importIndexes.isEmpty()) return List.of();
        int bodyStart = importIndexes.get(importIndexes.size() - 1) + 1;
        StringBuilder body = new StringBuilder();
        for (int i = bodyStart; i < maskedLines.length; i++) body.append(maskedLines[i]).append('\n');
        List<UnusedImport> result = new ArrayList<>();
        int offset = 0;
        for (int i = 0; i < lines.length; i++) {
            if (importIndexes.contains(i)) {
                Matcher matcher = IMPORT.matcher(lines[i].trim());
                if (matcher.find()) {
                    String member = matcher.group(2);
                    if (member != null && !"*".equals(member) && !containsWord(body, member)) {
                        result.add(new UnusedImport(i, offset, offset + lines[i].length(), member));
                    }
                }
            }
            offset += lines[i].length() + 1;
        }
        return result;
    }

    /** 文本变换：返回 null 表示不需要修改 */
    public static @Nullable String compute(@NotNull String text) {
        String newline = text.contains("\r\n") ? "\r\n" : "\n";
        String normalized = text.replace("\r\n", "\n");
        String masked = MortiseImportInsertHandler.maskCommentsAndStrings(normalized);
        String[] lines = normalized.split("\n", -1);
        String[] maskedLines = masked.split("\n", -1);
        List<Integer> importIndexes = new ArrayList<>();
        for (int i = 0; i < maskedLines.length; i++) {
            String trimmed = maskedLines[i].trim();
            if (trimmed.isEmpty()) continue;
            if (trimmed.startsWith("package ")) continue;
            if (trimmed.startsWith("import ") && trimmed.endsWith(";")) {
                importIndexes.add(i);
                continue;
            }
            break;
        }
        if (importIndexes.isEmpty()) return null;

        int bodyStart = importIndexes.get(importIndexes.size() - 1) + 1;
        StringBuilder body = new StringBuilder();
        for (int i = bodyStart; i < maskedLines.length; i++) body.append(maskedLines[i]).append('\n');

        List<String> imports = new ArrayList<>();
        for (int index : importIndexes) imports.add(lines[index].trim());
        List<String> kept = new ArrayList<>();
        for (String line : imports) {
            Matcher matcher = IMPORT.matcher(line);
            if (!matcher.find()) {
                kept.add(line);
                continue;
            }
            String member = matcher.group(2);
            if (member == null || "*".equals(member)) {
                /* 路径导入与通配导入：没有可靠的使用分析，保守保留 */
                kept.add(line);
                continue;
            }
            if (containsWord(body, member)) kept.add(line);
        }

        if (kept.equals(imports) && sorted(new ArrayList<>(new LinkedHashSet<>(kept))).equals(imports)) return null;
        Set<String> unique = new LinkedHashSet<>(kept);
        List<String> sorted = sorted(new ArrayList<>(unique));
        List<String> out = new ArrayList<>(List.of(lines));
        int first = importIndexes.get(0);
        out.set(first, String.join("\n", sorted));
        for (int i = 1; i < importIndexes.size(); i++) out.set(importIndexes.get(i), "");
        String joined = String.join("\n", out).replace("\n", newline);
        return joined.equals(text) ? null : joined;
    }

    private static boolean containsWord(@NotNull CharSequence text, @NotNull String word) {
        if (word.isEmpty()) return false;
        int from = 0;
        while (true) {
            int index = indexOf(text, word, from);
            if (index < 0) return false;
            boolean before = index == 0 || !isWordChar(text.charAt(index - 1));
            int afterIndex = index + word.length();
            boolean after = afterIndex >= text.length() || !isWordChar(text.charAt(afterIndex));
            if (before && after) return true;
            from = index + 1;
        }
    }

    private static int indexOf(@NotNull CharSequence text, @NotNull String needle, int from) {
        int limit = text.length() - needle.length();
        outer:
        for (int i = Math.max(0, from); i <= limit; i++) {
            for (int j = 0; j < needle.length(); j++) {
                if (text.charAt(i + j) != needle.charAt(j)) continue outer;
            }
            return i;
        }
        return -1;
    }

    private static boolean isWordChar(char ch) {
        return Character.isLetterOrDigit(ch) || ch == '_' || ch == '$';
    }

    private static @NotNull List<String> sorted(@NotNull List<String> imports) {
        List<String> out = new ArrayList<>(imports);
        out.sort(Comparator.naturalOrder());
        return out;
    }
}
