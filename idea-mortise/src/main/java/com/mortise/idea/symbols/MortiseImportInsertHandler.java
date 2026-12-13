/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.codeInsight.completion.InsertHandler;
import com.intellij.codeInsight.completion.InsertionContext;
import com.intellij.codeInsight.lookup.LookupElement;
import com.intellij.openapi.editor.Document;
import com.intellij.psi.PsiDocumentManager;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.regex.Pattern;

// 选中跨单元符号后自动补 import
//
// 输入 Ma 选中标准库的 Map 时只插入名字会编译不过，还需要 `import mortise.util.map::Map;`
// 同单元（package.namespace 相同）不插，已有精确 import 或通配 import 不插
//
// 插入位置：最后一条 import 之后，无 import 时 package 行之后，两者都无则放文件开头
// 换行风格跟随文档（CRLF / LF）
//
// 文本变换（compute）是纯函数，可在不构建编辑器的情况下断言
// handleInsert 只负责把结果写回文档
public final class MortiseImportInsertHandler implements InsertHandler<LookupElement> {

    /** 一次 import 插入：在 offset 处插入 text */
    public record Edit(int offset, @NotNull String text) {
    }

    private final MortiseSymbol symbol;

    public MortiseImportInsertHandler(@NotNull MortiseSymbol symbol) {
        this.symbol = symbol;
    }

    @Override
    public void handleInsert(@NotNull InsertionContext context, @NotNull LookupElement item) {
        Document document = context.getDocument();
        Edit edit = compute(document.getText(), symbol);
        if (edit == null) return;
        document.insertString(edit.offset(), edit.text());
        PsiDocumentManager.getInstance(context.getProject()).commitDocument(document);
    }

    /** 计算需要的 import 编辑，不需要（同单元 / 已 import / 非库单元）时返回 null */
    public static @Nullable Edit compute(@NotNull String documentText, @NotNull MortiseSymbol symbol) {
        String unit = symbol.unitPath();
        if (unit.isEmpty()) return null;
        // 注释与字符串里的 import 不是真语句：按掩码文本判断；掩码等长，偏移仍可直接用
        String masked = maskCommentsAndStrings(documentText);
        if (unit.equals(MortiseSourceScanner.unitPathOf(masked))) return null;
        String escapedUnit = Pattern.quote(unit);
        if (Pattern.compile("(?m)^[ \\t]*import[ \\t]+" + escapedUnit + "[ \\t]*::[ \\t]*(\\*|"
                        + Pattern.quote(symbol.name()) + ")[ \\t]*;")
                .matcher(masked).find()) {
            return null;
        }
        int offset = importOffset(masked);
        String newline = documentText.contains("\r\n") ? "\r\n" : "\n";
        String statement = "import " + unit + "::" + symbol.name() + ";" + newline;
        String insertion;
        if (offset == 0) {
            insertion = statement + newline;
        } else if (offset == documentText.length() && !documentText.endsWith("\n")) {
            insertion = newline + statement;
        } else {
            insertion = statement;
        }
        return new Edit(offset, insertion);
    }

    // 注释、字符串、字符替换成空格（保留换行与长度）
    //
    // 块注释按非嵌套处理（编译器同样不支持嵌套块注释）
    public static @NotNull String maskCommentsAndStrings(@NotNull String text) {
        char[] out = text.toCharArray();
        boolean lineComment = false;
        boolean blockComment = false;
        boolean string = false;
        boolean character = false;
        boolean escape = false;
        for (int i = 0; i < out.length; i++) {
            char c = out[i];
            if (lineComment) {
                if (c == '\n') lineComment = false;
                else out[i] = ' ';
                continue;
            }
            if (blockComment) {
                if (c == '*' && i + 1 < out.length && out[i + 1] == '/') {
                    out[i] = ' ';
                    out[i + 1] = ' ';
                    i++;
                    blockComment = false;
                } else if (c != '\n') {
                    out[i] = ' ';
                }
                continue;
            }
            if (string || character) {
                if (escape) {
                    escape = false;
                } else if (c == '\\') {
                    escape = true;
                } else if (string && c == '"') {
                    string = false;
                } else if (character && c == '\'') {
                    character = false;
                }
                if (c != '\n') out[i] = ' ';
                continue;
            }
            if (c == '/' && i + 1 < out.length && out[i + 1] == '/') {
                out[i] = ' ';
                out[i + 1] = ' ';
                i++;
                lineComment = true;
            } else if (c == '/' && i + 1 < out.length && out[i + 1] == '*') {
                out[i] = ' ';
                out[i + 1] = ' ';
                i++;
                blockComment = true;
            } else if (c == '"') {
                out[i] = ' ';
                string = true;
            } else if (c == '\'') {
                out[i] = ' ';
                character = true;
            }
        }
        return new String(out);
    }

    // import 语句该写的偏移
    static int importOffset(@NotNull String text) {
        int lastImportEnd = -1;
        int packageEnd = -1;
        int lineStart = 0;
        int length = text.length();
        while (lineStart <= length) {
            int lineBreak = text.indexOf('\n', lineStart);
            int contentEnd = lineBreak < 0 ? length : lineBreak;
            String line = text.substring(lineStart, contentEnd).trim();
            int after = lineBreak < 0 ? length : lineBreak + 1;
            if (line.startsWith("package ") && line.endsWith(";")) packageEnd = after;
            if (line.startsWith("import ") && line.endsWith(";")) lastImportEnd = after;
            if (lineBreak < 0) break;
            lineStart = after;
        }
        if (lastImportEnd >= 0) return lastImportEnd;
        if (packageEnd >= 0) return packageEnd;
        return 0;
    }
}