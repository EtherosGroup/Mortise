/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.annotation.AnnotationHolder;
import com.intellij.lang.annotation.Annotator;
import com.intellij.lang.annotation.HighlightSeverity;
import com.intellij.openapi.project.DumbAware;
import com.intellij.openapi.util.TextRange;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import org.jetbrains.annotations.NotNull;

// 上下文关键字高亮
//
// 词法器把 from / transform / move / iteration / finally / in 一律当标识符（与编译器一致）
// 本 annotator 在声明与语法位置叠加关键字颜色：
//   from / transform / iteration 类与接口成员声明
//   move / in foreach 头部
//   finally catch/try 块之后
public final class MortiseContextualKeywordAnnotator implements Annotator, DumbAware {

    @Override
    public void annotate(@NotNull PsiElement element, @NotNull AnnotationHolder holder) {
        if (!(element instanceof PsiFile file)) {
            return;
        }
        if (file.getLanguage() != MortiseLanguage.INSTANCE) {
            return;
        }
        CharSequence text = file.getViewProvider().getContents();
        if (text.length() == 0 || !containsContextualWord(text)) {
            return;
        }
        for (MortiseContextualWords.KeywordRange range : MortiseContextualWords.keywordRanges(text)) {
            holder.newSilentAnnotation(HighlightSeverity.INFORMATION)
                    .range(new TextRange(range.start(), range.end()))
                    .textAttributes(MortiseSyntaxHighlighter.KEYWORD_CONTEXTUAL)
                    .create();
        }
    }

    // 快速预筛：文本无上下文关键字时跳过 token 扫描
    private static boolean containsContextualWord(@NotNull CharSequence text) {
        String s = text.toString();
        return s.contains("from") || s.contains("transform") || s.contains("move")
                || s.contains("iteration") || s.contains("finally") || s.contains("in");
    }
}
