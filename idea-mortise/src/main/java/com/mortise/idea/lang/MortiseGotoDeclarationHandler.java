/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.navigation.actions.GotoDeclarationHandler;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.fileEditor.FileDocumentManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.vfs.LocalFileSystem;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.psi.PsiManager;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.symbols.MortiseFileScan;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import com.mortise.idea.symbols.MortiseSymbolIndex;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// 跳转声明（Ctrl+B / Ctrl+Click）的本地兜底
//
// LSP 运行时由定义跳转接管；LSP 关闭或不可用时在当前文件、工程库单元与标准库里找同名声明
// 只返回源码里能定位到的 PSI 元素，找不到时返回 null，让平台继续尝试其它 handler
public final class MortiseGotoDeclarationHandler implements GotoDeclarationHandler {

    private static final Pattern IMPORT_LINE = Pattern.compile(
            "^\\s*import\\s+([A-Za-z0-9_.]+)(?:\\s*::\\s*([A-Za-z0-9_*]+))?.*$");

    @Override
    public PsiElement @Nullable [] getGotoDeclarationTargets(@Nullable PsiElement sourceElement,
                                                             int offset,
                                                             @Nullable Editor editor) {
        if (sourceElement == null) return null;
        PsiFile file = sourceElement.getContainingFile();
        if (file == null || file.getFileType() != MortiseFileType.INSTANCE) return null;
        if (MortiseLspSupport.hasRunningClient(file.getProject())) return null;
        PsiElement imported = importTarget(file, offset);
        if (imported != null) return new PsiElement[]{imported};
        String word = wordAt(file.getText(), offset);
        if (word.isEmpty() || MortiseKeywords.isWord(word)) return null;

        List<PsiElement> targets = new ArrayList<>();
        MortiseFileScan scan = MortiseSourceScanner.scan(file.getText(),
                file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath(),
                MortiseSymbol.Origin.CURRENT_FILE);
        MortiseSymbol local = nearest(scan, word, lineOf(file.getText(), offset));
        if (local != null) {
            PsiElement target = elementAt(file, local.line(), word);
            if (target != null && !targets.contains(target)) targets.add(target);
        }
        if (file.getProject() != null) {
            MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(file.getProject()).snapshot();
            addIndexed(targets, file.getProject(), snapshot.projectSymbols(), word);
            addIndexed(targets, file.getProject(), snapshot.stdlibSymbols(), word);
        }
        return targets.isEmpty() ? null : targets.toArray(PsiElement.EMPTY_ARRAY);
    }

    /* import 行：路径跳单元文件，:: 后的成员跳到声明行 */
    private static @Nullable PsiElement importTarget(@NotNull PsiFile file, int offset) {
        String text = file.getText();
        int lineStart = text.lastIndexOf('\n', Math.max(0, offset - 1)) + 1;
        int lineEnd = text.indexOf('\n', Math.max(0, offset));
        if (lineEnd < 0) lineEnd = text.length();
        Matcher matcher = IMPORT_LINE.matcher(text.substring(lineStart, lineEnd));
        if (!matcher.find()) return null;
        String unitPath = matcher.group(1);
        String member = matcher.group(2);
        Project project = file.getProject();
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        MortiseSymbol selected = null;
        for (MortiseSymbol symbol : snapshot.projectSymbols()) {
            selected = selectImport(symbol, unitPath, member, selected);
        }
        for (MortiseSymbol symbol : snapshot.stdlibSymbols()) {
            selected = selectImport(symbol, unitPath, member, selected);
        }
        if (selected == null || selected.filePath().isEmpty()) return null;
        Path path;
        try {
            path = Path.of(selected.filePath());
        } catch (RuntimeException invalid) {
            return null;
        }
        VirtualFile virtualFile = LocalFileSystem.getInstance().findFileByIoFile(path.toFile());
        if (virtualFile == null || !virtualFile.isValid()) return null;
        PsiFile targetFile = PsiManager.getInstance(project).findFile(virtualFile);
        if (targetFile == null) return null;
        if (member != null && !"*".equals(member)) {
            PsiElement target = elementAt(targetFile, selected.line(), member);
            if (target != null) return target;
        }
        return targetFile.findElementAt(0);
    }

    private static @Nullable MortiseSymbol selectImport(@NotNull MortiseSymbol symbol,
                                                        @NotNull String unitPath,
                                                        @Nullable String member,
                                                        @Nullable MortiseSymbol current) {
        if (!unitPath.equals(symbol.unitPath())) return current;
        if (member != null && !"*".equals(member)) {
            return symbol.name().equals(member) ? symbol : current;
        }
        return current == null ? symbol : current;
    }

    private static void addIndexed(@NotNull List<PsiElement> targets,
                                   @NotNull Project project,
                                   @NotNull List<MortiseSymbol> symbols,
                                   @NotNull String word) {
        for (MortiseSymbol symbol : symbols) {
            if (!symbol.name().equals(word)) continue;
            if (symbol.filePath().isEmpty()) continue;
            Path path;
            try {
                path = Path.of(symbol.filePath());
            } catch (RuntimeException invalid) {
                continue;
            }
            VirtualFile virtualFile = LocalFileSystem.getInstance().findFileByIoFile(path.toFile());
            if (virtualFile == null || !virtualFile.isValid()) continue;
            PsiFile targetFile = PsiManager.getInstance(project).findFile(virtualFile);
            if (targetFile == null) continue;
            PsiElement target = elementAt(targetFile, symbol.line(), word);
            if (target != null && !targets.contains(target)) targets.add(target);
            if (targets.size() >= 4) return;
        }
    }

    private static @Nullable MortiseSymbol nearest(@NotNull MortiseFileScan scan,
                                                   @NotNull String word,
                                                   int line) {
        MortiseSymbol best = null;
        for (MortiseSymbol symbol : allSymbols(scan)) {
            if (!symbol.name().equals(word)) continue;
            if (symbol.line() == line) return symbol;
            if (symbol.line() <= line && (best == null || symbol.line() > best.line())) best = symbol;
        }
        if (best != null) return best;
        for (MortiseSymbol symbol : allSymbols(scan)) {
            if (symbol.name().equals(word)) return symbol;
        }
        return null;
    }

    private static @NotNull List<MortiseSymbol> allSymbols(@NotNull MortiseFileScan scan) {
        List<MortiseSymbol> all = new ArrayList<>(scan.declarations());
        all.addAll(scan.members());
        for (MortiseFileScan.Scope scope : scan.localScopes()) all.addAll(scope.symbols());
        return all;
    }

    private static @Nullable PsiElement elementAt(@NotNull PsiFile file, int line, @NotNull String word) {
        Document document = FileDocumentManager.getInstance().getDocument(file.getVirtualFile());
        if (document == null) return null;
        int lineIndex = Math.max(0, Math.min(line - 1, document.getLineCount() - 1));
        String text = document.getText();
        int start = document.getLineStartOffset(lineIndex);
        int end = document.getLineEndOffset(lineIndex);
        String lineText = text.substring(start, end);
        int index = indexOfWord(lineText, word);
        if (index < 0) return null;
        PsiElement element = file.findElementAt(start + index);
        return element != null && element.getText().equals(word) ? element : null;
    }

    private static int indexOfWord(@NotNull String line, @NotNull String word) {
        int from = 0;
        while (true) {
            int index = line.indexOf(word, from);
            if (index < 0) return -1;
            boolean before = index == 0 || !isWordChar(line.charAt(index - 1));
            int afterIndex = index + word.length();
            boolean after = afterIndex >= line.length() || !isWordChar(line.charAt(afterIndex));
            if (before && after) return index;
            from = index + 1;
        }
    }

    private static @NotNull String wordAt(@NotNull CharSequence text, int offset) {
        if (text.isEmpty()) return "";
        int start = Math.max(0, Math.min(offset, text.length()));
        if (start == text.length() || !isWordChar(text.charAt(start))) start--;
        if (start < 0 || !isWordChar(text.charAt(start))) return "";
        int begin = start;
        while (begin > 0 && isWordChar(text.charAt(begin - 1))) begin--;
        int end = start + 1;
        while (end < text.length() && isWordChar(text.charAt(end))) end++;
        return text.subSequence(begin, end).toString();
    }

    private static boolean isWordChar(char ch) {
        return Character.isLetterOrDigit(ch) || ch == '_' || ch == '$';
    }

    /* 1 起行号，与 MortiseSourceScanner 一致 */
    private static int lineOf(@NotNull CharSequence text, int offset) {
        int line = 1;
        int limit = Math.min(offset, text.length());
        for (int i = 0; i < limit; i++) {
            if (text.charAt(i) == '\n') line++;
        }
        return line;
    }
}
