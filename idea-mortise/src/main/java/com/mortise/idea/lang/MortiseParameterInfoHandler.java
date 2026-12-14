/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.parameterInfo.CreateParameterInfoContext;
import com.intellij.lang.parameterInfo.ParameterInfoHandler;
import com.intellij.lang.parameterInfo.ParameterInfoUIContext;
import com.intellij.lang.parameterInfo.UpdateParameterInfoContext;
import com.intellij.openapi.project.Project;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.symbols.MortiseFileScan;
import com.mortise.idea.symbols.MortiseImportInsertHandler;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import com.mortise.idea.symbols.MortiseSymbolIndex;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

// 参数提示（Ctrl+P）
//
// LSP 运行中签名帮助由语言服务器提供，这里返回 null 让位
// LSP 关闭或不可用时从当前文件 / 工程 / 标准库的声明里取签名，显示参数名与当前参数
public final class MortiseParameterInfoHandler implements ParameterInfoHandler<PsiElement, MortiseParameterInfoHandler.Signature> {

    private List<Signature> candidates = List.of();
    private int currentIndex;

    @Override
    public boolean isDumbAware() {
        return true;
    }

    public record Signature(@NotNull String text, @NotNull List<String> parameters) {
        public Signature {
            parameters = List.copyOf(parameters);
        }
    }

    record Call(@NotNull String name, @NotNull String namespace, int openParen, int currentIndex) {
    }

    @Override
    public @Nullable PsiElement findElementForParameterInfo(@NotNull CreateParameterInfoContext context) {
        PsiFile file = context.getFile();
        if (!enabled(file)) return null;
        Call call = callAt(file.getText(), context.getOffset());
        if (call == null) return null;
        /* 内建命名空间（sys / memory）的签名不在符号索引里，单独取 */
        MortiseBuiltins.Builtin builtin = MortiseBuiltins.find(call.namespace(), call.name());
        candidates = builtin == null
                ? signatures(file, call.name())
                : List.of(new Signature(builtin.signature(), parameters(builtin.signature())));
        if (candidates.isEmpty()) return null;
        context.setItemsToShow(candidates.toArray());
        return file;
    }

    @Override
    public void showParameterInfo(@NotNull PsiElement element, @NotNull CreateParameterInfoContext context) {
        context.showHint(element, context.getOffset(), this);
    }

    @Override
    public @Nullable PsiElement findElementForUpdatingParameterInfo(@NotNull UpdateParameterInfoContext context) {
        PsiFile file = context.getFile();
        if (!enabled(file)) return null;
        Call call = callAt(file.getText(), context.getOffset());
        return call == null ? null : file;
    }

    @Override
    public void updateParameterInfo(@NotNull PsiElement owner, @NotNull UpdateParameterInfoContext context) {
        if (context.getParameterOwner() != owner) {
            context.removeHint();
            return;
        }
        PsiFile file = context.getFile();
        Call call = callAt(file.getText(), context.getOffset());
        if (call == null) {
            context.removeHint();
            return;
        }
        currentIndex = call.currentIndex();
        context.setCurrentParameter(currentIndex);
        Object[] objects = context.getObjectsToView();
        if (objects != null && objects.length > 0 && objects[0] instanceof Signature signature) {
            context.setHighlightedParameter(signature);
        }
    }

    @Override
    public void updateUI(@Nullable Signature signature, @NotNull ParameterInfoUIContext context) {
        if (signature == null) {
            context.setUIComponentEnabled(false);
            return;
        }
        int start = -1;
        int end = -1;
        if (currentIndex >= 0 && currentIndex < signature.parameters().size()) {
            String parameter = signature.parameters().get(currentIndex);
            int index = signature.text().indexOf(parameter);
            if (index >= 0) {
                start = index;
                end = index + parameter.length();
            }
        }
        context.setupUIComponentPresentation(signature.text(), start, end, false, false, false,
                context.getDefaultParameterColor());
    }

    private static boolean enabled(@NotNull PsiFile file) {
        return file.getFileType() == MortiseFileType.INSTANCE
                && !MortiseLspSupport.hasRunningClient(file.getProject());
    }

    /* 光标所在调用：最近一个未闭合的 (，以及它前面的函数名 */
    static @Nullable Call callAt(@NotNull CharSequence text, int offset) {
        String masked = MortiseImportInsertHandler.maskCommentsAndStrings(text.toString());
        int index = Math.min(offset, masked.length()) - 1;
        int depth = 0;
        int open = -1;
        for (; index >= 0; index--) {
            char ch = masked.charAt(index);
            if (ch == ')') {
                depth++;
            } else if (ch == '(') {
                if (depth == 0) {
                    open = index;
                    break;
                }
                depth--;
            } else if (ch == ';' || ch == '{' || ch == '}') {
                return null;
            }
        }
        if (open < 0) return null;
        int nameEnd = open;
        while (nameEnd > 0 && Character.isWhitespace(masked.charAt(nameEnd - 1))) nameEnd--;
        int nameStart = nameEnd;
        while (nameStart > 0) {
            char ch = masked.charAt(nameStart - 1);
            if (Character.isLetterOrDigit(ch) || ch == '_' || ch == '$' || ch == ':') nameStart--;
            else break;
        }
        if (nameStart >= nameEnd) return null;
        String qualified = masked.substring(nameStart, nameEnd);
        String namespace = "";
        String name = qualified;
        int colon = qualified.lastIndexOf("::");
        if (colon >= 0) {
            namespace = qualified.substring(0, colon);
            name = qualified.substring(colon + 2);
        }
        if (name.isEmpty()) return null;
        if (Set.of("if", "while", "for", "foreach", "switch", "catch", "return", "new", "sizeof").contains(name)) {
            return null;
        }
        return new Call(name, namespace, open, currentParameterIndex(text, open, offset));
    }

    /* 当前实参序号：从 ( 之后到光标，顶层逗号计数 */
    static int currentParameterIndex(@NotNull CharSequence text, int openParen, int offset) {
        String masked = MortiseImportInsertHandler.maskCommentsAndStrings(text.toString());
        int depth = 0;
        int index = 0;
        int limit = Math.min(offset, masked.length());
        for (int i = openParen + 1; i < limit; i++) {
            char ch = masked.charAt(i);
            if (ch == '(' || ch == '[' || ch == '{') depth++;
            else if (ch == ')' || ch == ']' || ch == '}') depth = Math.max(0, depth - 1);
            else if (ch == ',' && depth == 0) index++;
        }
        return index;
    }

    /* 从 detail（如 s32 twice(s32 x, s32 y)）取实参列表 */
    static @NotNull List<String> parameters(@NotNull String detail) {
        int open = detail.indexOf('(');
        int close = detail.lastIndexOf(')');
        if (open < 0 || close <= open) return List.of();
        String body = detail.substring(open + 1, close).trim();
        if (body.isEmpty()) return List.of();
        List<String> parameters = new ArrayList<>();
        int depth = 0;
        int start = 0;
        for (int i = 0; i < body.length(); i++) {
            char ch = body.charAt(i);
            if (ch == '(' || ch == '[' || ch == '{' || ch == '<') depth++;
            else if (ch == ')' || ch == ']' || ch == '}' || ch == '>') depth = Math.max(0, depth - 1);
            else if (ch == ',' && depth == 0) {
                parameters.add(body.substring(start, i).trim());
                start = i + 1;
            }
        }
        String tail = body.substring(start).trim();
        if (!tail.isEmpty()) parameters.add(tail);
        return parameters;
    }

    private static @NotNull List<Signature> signatures(@NotNull PsiFile file, @NotNull String name) {
        Set<String> seen = new LinkedHashSet<>();
        List<Signature> out = new ArrayList<>();
        MortiseFileScan scan = MortiseSourceScanner.scan(file.getText(),
                file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath(),
                MortiseSymbol.Origin.CURRENT_FILE);
        add(out, seen, scan.declarations(), name);
        add(out, seen, scan.members(), name);
        Project project = file.getProject();
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        add(out, seen, snapshot.projectSymbols(), name);
        add(out, seen, snapshot.stdlibSymbols(), name);
        return out;
    }

    private static void add(@NotNull List<Signature> out,
                            @NotNull Set<String> seen,
                            @NotNull List<MortiseSymbol> symbols,
                            @NotNull String name) {
        for (MortiseSymbol symbol : symbols) {
            if (!symbol.name().equals(name)) continue;
            if (symbol.kind() != MortiseSymbol.Kind.FUNCTION
                    && symbol.kind() != MortiseSymbol.Kind.METHOD
                    && symbol.kind() != MortiseSymbol.Kind.CONSTRUCTOR) continue;
            String detail = symbol.detail();
            if (!detail.contains("(")) continue;
            if (!seen.add(detail)) continue;
            out.add(new Signature(detail, parameters(detail)));
        }
    }
}
