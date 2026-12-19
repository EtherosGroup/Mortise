/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.documentation.DocumentationProvider;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.util.text.StringUtil;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.psi.tree.IElementType;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.symbols.MortiseFileScan;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import com.mortise.idea.symbols.MortiseSymbolIndex;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// 快速文档（Ctrl+Q / Ctrl+鼠标悬停）
//
// LSP 开启时文档由语言服务器提供，这里返回 null，避免两份内容叠加
// LSP 关闭时给关键字、基础类型、上下文关键字与当前文件的声明级符号
public final class MortiseDocumentationProvider implements DocumentationProvider {

    private static final Pattern IMPORT_LINE = Pattern.compile(
            "^\\s*import\\s+([A-Za-z0-9_.]+)(?:\\s*::\\s*([A-Za-z0-9_*]+))?.*$");

    @Override
    public @Nullable String getQuickNavigateInfo(@Nullable PsiElement element, @Nullable PsiElement originalElement) {
        return null;
    }

    @Override
    public @Nullable List<String> getUrlFor(@Nullable PsiElement element, @Nullable PsiElement originalElement) {
        return null;
    }

    @Override
    public @Nullable String generateDoc(@Nullable PsiElement element, @Nullable PsiElement originalElement) {
        if (element == null) return null;
        Project project = element.getProject();
        /* LSP 真在运行时让位；启动中或崩溃后仍给本地文档 */
        if (MortiseLspProvider.isAvailable() && MortiseLspSupport.hasRunningClient(project)) return null;
        if (element instanceof PsiFile) return null;
        if (element.getTextLength() == 0 || element.getTextLength() > 80) return null;
        IElementType type = element.getNode() == null ? null : element.getNode().getElementType();
        String word = element.getText();
        if (word.isEmpty()) return null;
        String importDoc = importDoc(element);
        if (importDoc != null) return importDoc;
        MortiseKeywords.Entry keyword = MortiseKeywords.of(word);
        /* from / transform 这类上下文词作标识符时不给关键字文档 */
        if (keyword != null && !(keyword.group() == MortiseKeywords.Group.CONTEXTUAL
                && type == MortiseTokenTypes.IDENTIFIER)) {
            return keywordDoc(keyword);
        }
        /* 编译器内建命名空间（sys / memory）的成员与概览：符号索引里没有这些声明 */
        String builtin = builtinDoc(element, word);
        if (builtin != null) return builtin;
        if (type != MortiseTokenTypes.IDENTIFIER
                && type != MortiseTokenTypes.TYPE_DECLARATION
                && type != MortiseTokenTypes.TYPE_REFERENCE
                && type != MortiseTokenTypes.TYPE_ARGUMENT) {
            return null;
        }
        return symbolDoc(element, word);
    }

    @Override
    public @Nullable PsiElement getDocumentationElementForLookupItem(@Nullable com.intellij.psi.PsiManager psiManager,
                                                                     @Nullable Object object,
                                                                     @Nullable PsiElement element) {
        return null;
    }

    @Override
    public @Nullable PsiElement getDocumentationElementForLink(@Nullable com.intellij.psi.PsiManager psiManager,
                                                               @NotNull String link,
                                                               @Nullable PsiElement context) {
        return null;
    }

    /* import 行：路径给单元概览，:: 后的成员沿用符号文档 */
    private static @Nullable String importDoc(@NotNull PsiElement element) {
        PsiFile file = element.getContainingFile();
        if (file == null) return null;
        String text = file.getText();
        int offset = element.getTextOffset();
        int lineStart = text.lastIndexOf('\n', Math.max(0, offset - 1)) + 1;
        int lineEnd = text.indexOf('\n', offset);
        if (lineEnd < 0) lineEnd = text.length();
        Matcher matcher = IMPORT_LINE.matcher(text.substring(lineStart, lineEnd));
        if (!matcher.find()) return null;
        String unitPath = matcher.group(1);
        String member = matcher.group(2);
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(file.getProject()).snapshot();
        MortiseSymbol found = null;
        List<String> names = new ArrayList<>();
        for (MortiseSymbol symbol : snapshot.projectSymbols()) {
            if (!unitPath.equals(symbol.unitPath())) continue;
            if (member != null && !"*".equals(member) && symbol.name().equals(member)) found = symbol;
            names.add(symbol.name());
        }
        for (MortiseSymbol symbol : snapshot.stdlibSymbols()) {
            if (!unitPath.equals(symbol.unitPath())) continue;
            if (member != null && !"*".equals(member) && symbol.name().equals(member)) found = symbol;
            names.add(symbol.name());
        }
        if (found != null && member != null && !"*".equals(member)) {
            StringBuilder doc = new StringBuilder();
            doc.append("<b>").append(StringUtil.escapeXml(found.name())).append("</b>");
            doc.append(" — ").append(StringUtil.escapeXml(kindName(found.kind())));
            doc.append("<p><code>").append(StringUtil.escapeXml(found.detail())).append("</code></p>");
            doc.append("<p>单元 ").append(StringUtil.escapeXml(unitPath)).append(" · 第 ")
                    .append(found.line()).append(" 行</p>");
            return doc.toString();
        }
        if (names.isEmpty()) return null;
        names = names.stream().distinct().sorted().limit(16).toList();
        StringBuilder doc = new StringBuilder();
        doc.append("<b>").append(StringUtil.escapeXml(unitPath)).append("</b> — 命名空间");
        doc.append("<p>").append(StringUtil.escapeXml(String.join(", ", names))).append("</p>");
        return doc.toString();
    }

    /* 内建：限定成员给签名，命名空间本体（后跟 ::）给概览 */
    private static @Nullable String builtinDoc(@NotNull PsiElement element, @NotNull String word) {
        PsiFile file = element.getContainingFile();
        if (file == null) return null;
        String text = file.getText();
        int start = element.getTextOffset();
        int end = start + element.getTextLength();
        MortiseBuiltins.Builtin member = MortiseBuiltins.memberAt(text, start, end);
        if (member != null) return builtinMemberDoc(member);
        if (!MortiseBuiltins.isNamespace(word) || !MortiseBuiltins.followedByMemberAccess(text, end)) {
            return null;
        }
        return builtinNamespaceDoc(word);
    }

    private static @NotNull String builtinMemberDoc(@NotNull MortiseBuiltins.Builtin builtin) {
        StringBuilder doc = new StringBuilder();
        doc.append("<b>").append(StringUtil.escapeXml(builtin.qualifiedName())).append("</b>");
        doc.append(" — 内建函数");
        doc.append("<p><code>").append(StringUtil.escapeXml(builtin.signature())).append("</code></p>");
        doc.append("<p>").append(StringUtil.escapeXml(builtin.summary())).append("</p>");
        doc.append("<p>编译器内建，无需 import</p>");
        return doc.toString();
    }

    private static @NotNull String builtinNamespaceDoc(@NotNull String namespace) {
        List<String> names = new ArrayList<>();
        for (MortiseBuiltins.Builtin builtin : MortiseBuiltins.members(namespace)) names.add(builtin.name());
        StringBuilder doc = new StringBuilder();
        doc.append("<b>").append(StringUtil.escapeXml(namespace)).append("</b> — 编译器内建命名空间");
        doc.append("<p>").append(StringUtil.escapeXml(String.join(", ", names))).append("</p>");
        doc.append("<p>无需 import，以 ").append(StringUtil.escapeXml(namespace)).append("::名字 调用</p>");
        return doc.toString();
    }

    private static @NotNull String keywordDoc(@NotNull MortiseKeywords.Entry entry) {
        StringBuilder doc = new StringBuilder();
        doc.append("<b>").append(StringUtil.escapeXml(entry.word())).append("</b>");
        doc.append(" — ").append(StringUtil.escapeXml(entry.name()));
        doc.append("<p>").append(StringUtil.escapeXml(entry.doc())).append("</p>");
        return doc.toString();
    }

    private static @Nullable String symbolDoc(@NotNull PsiElement element, @NotNull String word) {
        PsiFile file = element.getContainingFile();
        if (file == null) return null;
        String text = file.getText();
        if (text == null || text.isEmpty()) return null;
        MortiseFileScan scan = MortiseSourceScanner.scan(text, file.getVirtualFile() == null
                ? "" : file.getVirtualFile().getPath(), MortiseSymbol.Origin.CURRENT_FILE);
        int offset = element.getTextOffset();
        int line = lineOf(text, offset);
        MortiseSymbol found = nearest(scan, word, line);
        if (found == null) found = indexed(file.getProject(), word);
        if (found == null) return null;
        StringBuilder doc = new StringBuilder();
        doc.append("<b>").append(StringUtil.escapeXml(found.name())).append("</b>");
        doc.append(" — ").append(StringUtil.escapeXml(kindName(found.kind())));
        if (!found.detail().isEmpty()) {
            doc.append("<p><code>").append(StringUtil.escapeXml(found.detail())).append("</code></p>");
        }
        List<String> facts = new ArrayList<>();
        if (!found.container().isEmpty()) facts.add("容器 " + found.container());
        if (!found.unitPath().isEmpty()) facts.add("单元 " + found.unitPath());
        facts.add("第 " + found.line() + " 行");
        doc.append("<p>").append(StringUtil.escapeXml(String.join(" · ", facts))).append("</p>");
        return doc.toString();
    }

    /* 当前文件没有声明时查工程与标准库的顶层符号索引（LSP 关闭时也要能看库符号） */
    private static @Nullable MortiseSymbol indexed(@NotNull Project project, @NotNull String word) {
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        for (MortiseSymbol symbol : snapshot.projectSymbols()) {
            if (symbol.name().equals(word)) return symbol;
        }
        for (MortiseSymbol symbol : snapshot.stdlibSymbols()) {
            if (symbol.name().equals(word)) return symbol;
        }
        return null;
    }

    /* 同一行优先，其次取声明行不晚于光标的最近一条 */
    private static @Nullable MortiseSymbol nearest(@NotNull MortiseFileScan scan, @NotNull String name, int line) {
        MortiseSymbol best = null;
        for (MortiseSymbol symbol : allSymbols(scan)) {
            if (!symbol.name().equals(name)) continue;
            if (symbol.line() == line) return symbol;
            if (symbol.line() <= line && (best == null || symbol.line() > best.line())) best = symbol;
        }
        return best;
    }

    private static @NotNull List<MortiseSymbol> allSymbols(@NotNull MortiseFileScan scan) {
        List<MortiseSymbol> all = new ArrayList<>(scan.declarations());
        all.addAll(scan.members());
        for (MortiseFileScan.Scope scope : scan.localScopes()) all.addAll(scope.symbols());
        return all;
    }

    /* 与 MortiseSourceScanner 一致：行号从 1 起 */
    private static int lineOf(@NotNull CharSequence text, int offset) {
        int line = 1;
        int limit = Math.min(offset, text.length());
        for (int i = 0; i < limit; i++) {
            if (text.charAt(i) == '\n') line++;
        }
        return line;
    }

    private static @NotNull String kindName(@NotNull MortiseSymbol.Kind kind) {
        return switch (kind) {
            case CLASS -> "类";
            case ABSTRACT_CLASS -> "抽象类";
            case INTERFACE -> "接口";
            case ENUM -> "枚举";
            case ANNOTATION -> "注解";
            case FUNCTION -> "函数";
            case METHOD -> "方法";
            case CONSTRUCTOR -> "构造器";
            case DESTRUCTOR -> "析构器";
            case FIELD -> "字段";
            case ENUM_CONSTANT -> "枚举常量";
            case VARIABLE -> "变量";
            case PARAMETER -> "形参";
        };
    }
}
