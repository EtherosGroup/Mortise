/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.codeInsight.completion.CompletionParameters;
import com.intellij.codeInsight.completion.CompletionResultSet;
import com.intellij.codeInsight.lookup.LookupElementBuilder;
import com.intellij.icons.AllIcons;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.fileEditor.FileDocumentManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.vfs.LocalFileSystem;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.psi.PsiFile;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.Icon;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// LSP 关闭时的成员补全（w. / this. / a.b.）
//
// 接收者类型来自扫描器给出的变量/字段 detail；成员从当前文件或工程/标准库类型的 scanner 结果里取
// 只做一层到多层的标识符链，下标表达式留给 LSP
public final class MortiseMemberCompletion {

    private static final Pattern RECEIVER = Pattern.compile(
            "((?:[A-Za-z_][A-Za-z0-9_]*\\s*\\.\\s*)*[A-Za-z_][A-Za-z0-9_]*)\\s*\\.\\s*([A-Za-z0-9_]*)$");

    private MortiseMemberCompletion() {
    }

    public static void contribute(@NotNull CompletionParameters parameters, @NotNull CompletionResultSet result) {
        PsiFile file = parameters.getOriginalFile();
        if (file.getFileType() != com.mortise.idea.lang.MortiseFileType.INSTANCE) return;
        String text = file.getText();
        int caret = Math.max(0, Math.min(parameters.getOffset(), text.length()));
        Matcher matcher = RECEIVER.matcher(text.substring(0, caret));
        if (!matcher.find()) return;
        String receiver = matcher.group(1);
        String prefix = matcher.group(2);
        Project project = file.getProject();
        List<MortiseSymbol> members = membersFor(project, file, receiver, text, caret);
        if (members == null) return;
        members.sort(Comparator.comparing(MortiseSymbol::name));
        for (MortiseSymbol member : members) {
            if (member.kind() == MortiseSymbol.Kind.CONSTRUCTOR
                    || member.kind() == MortiseSymbol.Kind.DESTRUCTOR) continue;
            if (!prefix.isEmpty() && !MortiseSymbolCompletion.matches(prefix, member.name())) continue;
            result.addElement(LookupElementBuilder.create(member.name())
                    .withIcon(iconOf(member.kind()))
                    .withTypeText(member.detail())
                    .withTailText("  " + member.container(), true));
        }
    }

    static @Nullable List<MortiseSymbol> membersFor(@NotNull Project project,
                                                    @NotNull PsiFile file,
                                                    @NotNull String receiver,
                                                    @NotNull String text,
                                                    int caret) {
        String path = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
        MortiseFileScan scan = MortiseSourceScanner.scan(text, path, MortiseSymbol.Origin.CURRENT_FILE);
        String typeName = receiverType(receiver, text, caret, scan);
        if (typeName == null) return null;
        List<MortiseSymbol> members = membersOf(project, file, scan, typeName);
        return members.isEmpty() ? null : members;
    }

    private static @Nullable String receiverType(@NotNull String receiver,
                                                @NotNull String text,
                                                int caret,
                                                @NotNull MortiseFileScan scan) {
        String[] segments = receiver.split("\\s*\\.\\s*");
        String type;
        if ("this".equals(segments[0])) {
            type = enclosingType(scan, caret);
        } else {
            MortiseSymbol symbol = findSymbol(scan, segments[0], caret);
            type = symbol == null ? null : typeOf(symbol);
        }
        if (type == null) return null;
        for (int i = 1; i < segments.length; i++) {
            MortiseSymbol member = findMemberInFile(scan, type, segments[i]);
            if (member == null) return null;
            type = typeOf(member);
            if (type == null) return null;
        }
        return type;
    }

    private static @Nullable MortiseSymbol findSymbol(@NotNull MortiseFileScan scan,
                                                     @NotNull String name,
                                                     int caret) {
        for (MortiseFileScan.Scope scope : scan.localScopes()) {
            if (!scope.contains(caret)) continue;
            for (MortiseSymbol symbol : scope.symbols()) {
                if (symbol.name().equals(name)) return symbol;
            }
        }
        for (MortiseFileScan.Scope scope : scan.typeScopes()) {
            if (!scope.contains(caret)) continue;
            for (MortiseSymbol symbol : scan.members()) {
                if (symbol.name().equals(name) && scope.name().equals(symbol.container())) return symbol;
            }
        }
        for (MortiseSymbol symbol : scan.declarations()) {
            if (symbol.name().equals(name) && symbol.isType()) return symbol;
        }
        return null;
    }

    private static @Nullable MortiseSymbol findMemberInFile(@NotNull MortiseFileScan scan,
                                                           @NotNull String type,
                                                           @NotNull String name) {
        String base = baseType(type);
        for (MortiseSymbol member : scan.members()) {
            if (base.equals(member.container()) && member.name().equals(name)) return member;
        }
        return null;
    }

    private static @NotNull List<MortiseSymbol> membersOf(@NotNull Project project,
                                                          @NotNull PsiFile file,
                                                          @NotNull MortiseFileScan scan,
                                                          @NotNull String type) {
        String base = baseType(type);
        List<MortiseSymbol> local = new ArrayList<>();
        for (MortiseSymbol member : scan.members()) if (base.equals(member.container())) local.add(member);
        if (!local.isEmpty()) return local;
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        MortiseSymbol found = findType(snapshot.projectSymbols(), base);
        if (found == null) found = findType(snapshot.stdlibSymbols(), base);
        if (found == null || found.filePath().isEmpty()) return List.of();
        VirtualFile target;
        try {
            target = LocalFileSystem.getInstance().findFileByIoFile(Path.of(found.filePath()).toFile());
        } catch (RuntimeException invalid) {
            return List.of();
        }
        if (target == null || !target.isValid()) return List.of();
        Document document = FileDocumentManager.getInstance().getDocument(target);
        if (document == null) return List.of();
        MortiseFileScan targetScan = MortiseSourceScanner.scan(document.getText(), target.getPath(),
                MortiseSymbol.Origin.PROJECT);
        List<MortiseSymbol> members = new ArrayList<>();
        for (MortiseSymbol member : targetScan.members()) if (base.equals(member.container())) members.add(member);
        return members;
    }

    private static @Nullable MortiseSymbol findType(@NotNull List<MortiseSymbol> symbols, @NotNull String name) {
        for (MortiseSymbol symbol : symbols) if (symbol.name().equals(name) && symbol.isType()) return symbol;
        return null;
    }

    private static @Nullable String enclosingType(@NotNull MortiseFileScan scan, int caret) {
        for (MortiseFileScan.Scope scope : scan.typeScopes()) {
            if (scope.contains(caret)) return scope.name();
        }
        return null;
    }

    private static @Nullable String typeOf(@NotNull MortiseSymbol symbol) {
        if (symbol.kind() != MortiseSymbol.Kind.VARIABLE
                && symbol.kind() != MortiseSymbol.Kind.PARAMETER
                && symbol.kind() != MortiseSymbol.Kind.FIELD) {
            return null;
        }
        String detail = symbol.detail();
        if (detail.isEmpty() || detail.contains("(")) return null;
        return detail;
    }

    private static @NotNull String baseType(@NotNull String type) {
        String value = type.trim();
        int generic = value.indexOf('<');
        if (generic >= 0) value = value.substring(0, generic);
        while (value.endsWith("[]") || value.endsWith("*") || value.endsWith("&")) {
            value = value.substring(0, value.length() - (value.endsWith("[]") ? 2 : 1)).trim();
        }
        return value;
    }

    private static @NotNull Icon iconOf(@NotNull MortiseSymbol.Kind kind) {
        return switch (kind) {
            case METHOD, CONSTRUCTOR, DESTRUCTOR -> AllIcons.Nodes.Method;
            case ENUM_CONSTANT -> AllIcons.Nodes.Enum;
            default -> AllIcons.Nodes.Field;
        };
    }
}
