/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.codeInsight.completion.CompletionParameters;
import com.intellij.codeInsight.completion.CompletionResultSet;
import com.intellij.codeInsight.completion.PrefixMatcher;
import com.intellij.codeInsight.completion.PrioritizedLookupElement;
import com.intellij.codeInsight.lookup.LookupElement;
import com.intellij.codeInsight.lookup.LookupElementBuilder;
import com.intellij.icons.AllIcons;
import com.intellij.openapi.project.Project;
import com.intellij.psi.PsiFile;
import com.mortise.idea.lang.MortiseFileType;
import com.mortise.idea.lang.MortiseKeywords;
import org.jetbrains.annotations.NotNull;

import javax.swing.Icon;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

// 符号补全：把当前文件作用域、工程库单元与标准库的声明送进补全列表
//
// 排序按离光标远近：局部变量/形参、外层类成员、本文档顶层声明、工程、标准库，同源内类型优先于函数
// 前缀匹配大小写不敏感并支持驼峰（ma 找到 Map、IM 找到 IntHashMap）
// 跨单元符号带 MortiseImportInsertHandler：选中后自动补 `import pkg.ns::Name;`
//
// 候选计算（candidates）与平台补全管道（contribute）分开：
// 前者是纯函数，候选内容与顺序可在单元测试里稳定断言
// 后者只做候选到 LookupElement 的映射
public final class MortiseSymbolCompletion {

    // 一次补全的符号条数上限，Ctrl+Space 空前缀时封顶
    private static final int MAX_ITEMS = 600;

    private MortiseSymbolCompletion() {
    }

    /** 一条补全候选：符号 + 排序权重 + 是否附自动 import */
    public record Candidate(@NotNull MortiseSymbol symbol, double priority, boolean autoImport) {
    }

    // 计算光标处的符号候选（纯函数：输入文本与光标偏移，输出有序候选）
    //
    // @param prefix 光标前的标识符前缀（空串表示 Ctrl+Space 全量）
    public static @NotNull List<Candidate> candidates(@NotNull Project project,
                                                      @NotNull CharSequence text,
                                                      @NotNull String filePath,
                                                      int caret,
                                                      @NotNull String prefix) {
        MortiseFileScan current = MortiseSourceScanner.scan(text, filePath, MortiseSymbol.Origin.CURRENT_FILE);
        List<Candidate> candidates = new ArrayList<>();
        Set<String> added = new LinkedHashSet<>();

        // 1 光标所在作用域链（函数体 + 逐层嵌套块）：局部变量与形参，内层优先
        for (MortiseFileScan.Scope localScope : enclosingScopes(current.localScopes(), caret)) {
            for (MortiseSymbol symbol : localScope.symbols()) {
                add(candidates, added, symbol, "", 940, prefix);
            }
        }
        // 2 光标所在类型体：字段与方法
        MortiseFileScan.Scope typeScope = innermost(current.typeScopes(), caret);
        if (typeScope != null) {
            for (MortiseSymbol symbol : current.members()) {
                if (!typeScope.name().equals(symbol.container())) continue;
                add(candidates, added, symbol, "", 870, prefix);
            }
        }
        // 3 本文档顶层声明
        for (MortiseSymbol symbol : current.declarations()) {
            add(candidates, added, symbol, "", 810, prefix);
        }
        // 4 工程库单元与标准库
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        addAll(candidates, added, snapshot.projectSymbols(), current, "项目", 650, prefix);
        addAll(candidates, added, snapshot.stdlibSymbols(), current, "标准库", 570, prefix);
        candidates.sort(Comparator.comparingDouble(Candidate::priority).reversed());
        return candidates;
    }

    /* 仅局部变量与形参：LSP 的 symbols-json 不含这两类，LSP 运行中由本地兜底 */
    public static @NotNull List<Candidate> localCandidates(@NotNull Project project,
                                                           @NotNull CharSequence text,
                                                           @NotNull String filePath,
                                                           int caret,
                                                           @NotNull String prefix) {
        List<Candidate> local = new ArrayList<>();
        for (Candidate candidate : candidates(project, text, filePath, caret, prefix)) {
            MortiseSymbol.Kind kind = candidate.symbol().kind();
            if (candidate.symbol().origin() != MortiseSymbol.Origin.CURRENT_FILE) continue;
            if (kind != MortiseSymbol.Kind.VARIABLE && kind != MortiseSymbol.Kind.PARAMETER) continue;
            local.add(candidate);
        }
        return local;
    }

    /** LSP 运行时的本地补全：只加局部变量与形参 */
    public static @NotNull Set<String> contributeScopeOnly(@NotNull CompletionParameters parameters,
                                                           @NotNull CompletionResultSet result) {
        PsiFile file = parameters.getOriginalFile();
        if (file.getFileType() != MortiseFileType.INSTANCE) return Set.of();
        String text = file.getText();
        int caret = Math.max(0, Math.min(parameters.getOffset(), text.length()));
        if (isQualifiedPosition(text, caret)) return Set.of();
        String filePath = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
        String prefix = result.getPrefixMatcher().getPrefix();
        List<Candidate> candidates = localCandidates(file.getProject(), text, filePath, caret, prefix);
        if (candidates.isEmpty()) return Set.of();
        CompletionResultSet target = prefix.isEmpty()
                ? result
                : result.withPrefixMatcher(new MortiseHumpMatcher(prefix));
        Set<String> added = new LinkedHashSet<>();
        for (Candidate candidate : candidates) {
            added.add(candidate.symbol().name());
            target.addElement(toLookupElement(candidate));
        }
        return added;
    }

    // 把候选映射成 LookupElement 并加入平台补全结果
    //
    // @return 本次实际加入的符号名（调用方据此给「文档内标识符」兜底去重）
    public static @NotNull Set<String> contribute(@NotNull CompletionParameters parameters,
                                                  @NotNull CompletionResultSet result) {
        PsiFile file = parameters.getOriginalFile();
        if (file.getFileType() != MortiseFileType.INSTANCE) return Set.of();
        String text = file.getText();
        int caret = Math.max(0, Math.min(parameters.getOffset(), text.length()));
        String filePath = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
        // 成员访问与限定访问位置只给成员或该命名空间的符号
        if (isQualifiedPosition(text, caret)) return Set.of();
        String prefix = result.getPrefixMatcher().getPrefix();
        List<Candidate> candidates = candidates(file.getProject(), text, filePath, caret, prefix);
        if (candidates.isEmpty()) return Set.of();
        CompletionResultSet target = prefix.isEmpty()
                ? result
                : result.withPrefixMatcher(new MortiseHumpMatcher(prefix));
        Set<String> added = new LinkedHashSet<>();
        for (Candidate candidate : candidates) {
            added.add(candidate.symbol().name());
            target.addElement(toLookupElement(candidate));
        }
        return added;
    }

    /** 候选到 LookupElement：种类图标 + 容器/来源 + 自动 import */
    public static @NotNull LookupElement toLookupElement(@NotNull Candidate candidate) {
        MortiseSymbol symbol = candidate.symbol();
        String source = switch (symbol.origin()) {
            case CURRENT_FILE -> "";
            case PROJECT -> "项目";
            case STDLIB -> "标准库";
        };
        LookupElementBuilder builder = LookupElementBuilder.create(symbol, symbol.name())
                .withIcon(iconOf(symbol.kind()))
                .withTypeText(typeText(symbol))
                .withTailText(tailText(symbol, source), true);
        if (candidate.autoImport()) {
            builder = builder.withInsertHandler(new MortiseImportInsertHandler(symbol));
        }
        return PrioritizedLookupElement.withPriority(builder, candidate.priority());
    }

    // ---------- 候选收集 ----------

    private static void addAll(@NotNull List<Candidate> candidates,
                               @NotNull Set<String> added,
                               @NotNull List<MortiseSymbol> symbols,
                               @NotNull MortiseFileScan current,
                               @NotNull String source,
                               double priority,
                               @NotNull String prefix) {
        for (MortiseSymbol symbol : symbols) {
            if (candidates.size() >= MAX_ITEMS) return;
            if (!visible(symbol, current)) continue;
            double extra = symbol.isType() ? 20 : symbol.kind() == MortiseSymbol.Kind.FUNCTION ? 10 : 0;
            add(candidates, added, symbol, source, priority + extra, prefix);
        }
    }

    private static void add(@NotNull List<Candidate> candidates,
                            @NotNull Set<String> added,
                            @NotNull MortiseSymbol symbol,
                            @NotNull String source,
                            double priority,
                            @NotNull String prefix) {
        String name = symbol.name();
        if (name.isEmpty() || candidates.size() >= MAX_ITEMS) return;
        if (MortiseKeywords.isWord(name)) return;
        // 枚举常量只能按 Type.Const 限定访问
        // 构造器与类型同名，插入的类型名由类型候选提供
        if (symbol.kind() == MortiseSymbol.Kind.ENUM_CONSTANT
                || symbol.kind() == MortiseSymbol.Kind.CONSTRUCTOR
                || symbol.kind() == MortiseSymbol.Kind.DESTRUCTOR) return;
        // 驼峰匹配：前缀本身不是字面前缀也算候选（IM 命中 IntHashMap）
        if (!prefix.isEmpty() && !matches(prefix, name)) return;
        if (!added.add(name)) return;
        double score = priority + bonus(name, prefix);
        boolean autoImport = !source.isEmpty()
                && symbol.importable()
                && (symbol.isType() || symbol.kind() == MortiseSymbol.Kind.FUNCTION);
        candidates.add(new Candidate(symbol, score, autoImport));
    }

    // 包含光标的全部作用域，按起点从内到外
    private static @NotNull List<MortiseFileScan.Scope> enclosingScopes(@NotNull List<MortiseFileScan.Scope> scopes,
                                                                        int caret) {
        List<MortiseFileScan.Scope> found = new ArrayList<>();
        for (MortiseFileScan.Scope scope : scopes) {
            if (scope.contains(caret)) found.add(scope);
        }
        found.sort(Comparator.comparingInt(MortiseFileScan.Scope::startOffset).reversed());
        return found;
    }

    // 光标所在的最内层作用域（起点最大者）
    private static MortiseFileScan.Scope innermost(@NotNull List<MortiseFileScan.Scope> scopes, int caret) {
        MortiseFileScan.Scope found = null;
        for (MortiseFileScan.Scope scope : scopes) {
            if (!scope.contains(caret)) continue;
            if (found == null || scope.startOffset() >= found.startOffset()) found = scope;
        }
        return found;
    }

    // 权限过滤：public 全部可见，空（同 package），private（同 namespace），self 仅同文件
    private static boolean visible(@NotNull MortiseSymbol symbol, @NotNull MortiseFileScan current) {
        return switch (symbol.visibility()) {
            case PUBLIC -> true;
            case PACKAGE -> symbol.packageName().equals(current.packageName());
            case NAMESPACE -> symbol.unitPath().equals(current.unitPath());
            case FILE -> false;
        };
    }

    // 字面前缀完全命中（大小写不敏感）的排前
    private static double bonus(@NotNull String name, @NotNull String prefix) {
        if (prefix.isEmpty() || name.length() < prefix.length()) return 0;
        return name.regionMatches(true, 0, prefix, 0, prefix.length()) ? 40 : 0;
    }

    // ---------- 展示文案 ----------

    private static @NotNull String typeText(@NotNull MortiseSymbol symbol) {
        String kind = kindLabel(symbol.kind());
        return symbol.container().isEmpty() ? kind : kind + " · " + symbol.container();
    }

    private static @NotNull String tailText(@NotNull MortiseSymbol symbol, @NotNull String source) {
        StringBuilder tail = new StringBuilder(" ");
        tail.append(symbol.detail());
        if (!source.isEmpty()) {
            tail.append("  ").append(source);
            if (!symbol.unitPath().isEmpty()) tail.append(' ').append(symbol.unitPath());
        }
        return tail.toString();
    }

    private static @NotNull String kindLabel(@NotNull MortiseSymbol.Kind kind) {
        return switch (kind) {
            case CLASS -> "类";
            case ABSTRACT_CLASS -> "抽象类";
            case INTERFACE -> "接口";
            case ENUM -> "枚举";
            case ANNOTATION -> "注解";
            case FUNCTION -> "函数";
            case METHOD, CONSTRUCTOR, DESTRUCTOR -> "方法";
            case FIELD -> "字段";
            case ENUM_CONSTANT -> "枚举常量";
            case VARIABLE -> "变量";
            case PARAMETER -> "形参";
        };
    }

    private static @NotNull Icon iconOf(@NotNull MortiseSymbol.Kind kind) {
        return switch (kind) {
            case CLASS -> AllIcons.Nodes.Class;
            case ABSTRACT_CLASS -> AllIcons.Nodes.AbstractClass;
            case INTERFACE -> AllIcons.Nodes.Interface;
            case ENUM, ENUM_CONSTANT -> AllIcons.Nodes.Enum;
            case ANNOTATION -> AllIcons.Nodes.Annotationtype;
            case FUNCTION -> AllIcons.Nodes.Function;
            case METHOD, CONSTRUCTOR, DESTRUCTOR -> AllIcons.Nodes.Method;
            case FIELD -> AllIcons.Nodes.Field;
            case VARIABLE -> AllIcons.Nodes.Variable;
            case PARAMETER -> AllIcons.Nodes.Parameter;
        };
    }

    // 光标前是否为成员访问或限定访问（. 或 ::）
    //
    // 光标可能停在分隔符之后，也可能已经输入了成员名的一段（obj.fie / sys::wr）：
    // 后者先跳过已输入的标识符再看分隔符，否则成员补全只在「刚敲完点号」时触发
    public static boolean isQualifiedPosition(@NotNull CharSequence text, int caret) {
        int index = Math.min(caret, text.length()) - 1;
        while (index >= 0 && Character.isWhitespace(text.charAt(index))) index--;
        if (index < 0) return false;
        if (isMemberSeparator(text, index)) return true;
        if (!isWordChar(text.charAt(index))) return false;
        while (index >= 0 && isWordChar(text.charAt(index))) index--;
        return index >= 0 && isMemberSeparator(text, index);
    }

    // index 处的字符是否是成员分隔符的末字符（. 或 :: 的第二个冒号）
    private static boolean isMemberSeparator(@NotNull CharSequence text, int index) {
        if (text.charAt(index) == '.') return true;
        return index >= 1 && text.charAt(index) == ':' && text.charAt(index - 1) == ':';
    }

    private static boolean isWordChar(char c) {
        return c == '_' || Character.isLetterOrDigit(c);
    }

    // 大小写不敏感 + 驼峰前缀匹配
    //
    // 平台默认的 PlainPrefixMatcher 只认字面前缀：ma 找不到 Map，IM 找不到 IntHashMap
    // 这里给出大小写不敏感的前缀命中，外加从每个驼峰起点开始的子序列匹配
    // 使用自实现，不依赖 impl 包里的 CamelHumpMatcher
    private static final class MortiseHumpMatcher extends PrefixMatcher {

        MortiseHumpMatcher(@NotNull String prefix) {
            super(prefix);
        }

        @Override
        public boolean prefixMatches(@NotNull String name) {
            return matches(getPrefix(), name);
        }

        @Override
        public @NotNull PrefixMatcher cloneWithPrefix(@NotNull String prefix) {
            return new MortiseHumpMatcher(prefix);
        }
    }

    /** 前缀匹配：字面前缀（大小写不敏感）或驼峰匹配（Ma 命中 Map / IntHashMap） */
    public static boolean matches(@NotNull String pattern, @NotNull String name) {
        if (pattern.isEmpty()) return true;
        if (name.regionMatches(true, 0, pattern, 0, pattern.length())) return true;
        char first = Character.toLowerCase(pattern.charAt(0));
        for (int start = 0; start < name.length(); start++) {
            if (start > 0 && !Character.isUpperCase(name.charAt(start))) continue;
            if (Character.toLowerCase(name.charAt(start)) != first) continue;
            if (humpMatch(pattern, name, start)) return true;
        }
        return false;
    }

    // 首字符命中驼峰起点；后续大写字符跳到下一个同字母驼峰，小写字符必须紧跟当前位置
    //
    // 这条规则排除 Ma 命中 MutexGuard / mkdirAll 这类跨词子序列
    // 保留 IM / HMap 命中 IntHashMap 这类驼峰缩写
    private static boolean humpMatch(@NotNull String pattern, @NotNull String name, int start) {
        int cursor = start + 1;
        for (int i = 1; i < pattern.length(); i++) {
            char wanted = pattern.charAt(i);
            if (Character.isUpperCase(wanted)) {
                int next = nextHump(name, cursor, wanted);
                if (next < 0) return false;
                cursor = next + 1;
            } else {
                if (cursor >= name.length()
                        || Character.toLowerCase(name.charAt(cursor)) != Character.toLowerCase(wanted)) {
                    return false;
                }
                cursor++;
            }
        }
        return true;
    }

    // 从 from 起找第一个字母匹配的驼峰起点
    private static int nextHump(@NotNull String name, int from, char wanted) {
        char lowered = Character.toLowerCase(wanted);
        for (int i = from; i < name.length(); i++) {
            if (i > 0 && !Character.isUpperCase(name.charAt(i))) continue;
            if (Character.toLowerCase(name.charAt(i)) == lowered) return i;
        }
        return -1;
    }
}