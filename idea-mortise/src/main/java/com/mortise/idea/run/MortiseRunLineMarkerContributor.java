/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.Executor;
import com.intellij.execution.ExecutorRegistry;
import com.intellij.execution.actions.ExecutorAction;
import com.intellij.execution.executors.DefaultRunExecutor;
import com.intellij.execution.lineMarker.RunLineMarkerContributor;
import com.intellij.icons.AllIcons;
import com.intellij.psi.PsiElement;
import com.mortise.idea.lang.MortiseLanguage;
import com.intellij.psi.tree.IElementType;
import com.mortise.idea.lang.MortiseTokenTypes;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

/**
 * 入口函数旁的行号运行标记
 *
 * 词法树是扁平 token，这里按「标识符 main 后面紧跟 () 且再往后有 {」识别入口函数，
 * 命中后交给平台的 ExecutorAction 处理（与 Run Configuration 同一套）
 */
public final class MortiseRunLineMarkerContributor extends RunLineMarkerContributor {

    @Override
    public @Nullable Info getInfo(@NotNull PsiElement element) {
        if (element.getLanguage() != MortiseLanguage.INSTANCE) return null;
        if (!isMainToken(element)) return null;
        if (!looksLikeFunction(element)) return null;
        /* Info 的 tooltip 入参是 com.intellij.util.Function，不是 java.util.function */
        return new Info(AllIcons.RunConfigurations.TestState.Run,
                new com.intellij.util.Function<PsiElement, String>() {
                    @Override
                    public String fun(PsiElement ignored) {
                        return "运行 Mortise 程序";
                    }
                },
                new MortiseRunAction());
    }

    private static boolean isMainToken(@NotNull PsiElement element) {
        if (element.getNode() == null) return false;
        if (element.getNode().getElementType() != MortiseTokenTypes.IDENTIFIER) return false;
        return "main".equals(element.getText());
    }

    /** main 之后应是 ()，且函数体 { 出现在同行或后续 token 里 */
    private static boolean looksLikeFunction(@NotNull PsiElement element) {
        PsiElement next = skipWhitespace(element.getNextSibling());
        if (next == null || next.getNode() == null) return false;
        if (next.getNode().getElementType() != MortiseTokenTypes.LPAREN) return false;
        PsiElement close = skipWhitespace(next.getNextSibling());
        if (close == null || close.getNode() == null) return false;
        if (close.getNode().getElementType() != MortiseTokenTypes.RPAREN) return false;
        PsiElement body = skipWhitespace(close.getNextSibling());
        if (body == null || body.getNode() == null) return false;
        return body.getNode().getElementType() == MortiseTokenTypes.LBRACE;
    }

    /**
     * 跳过空白与注释
     *
     * 空白 token 在 PSI 里被平台替换成 TokenType.WHITE_SPACE，不能按本文件的常量比较，
     * 按文本是否全空白判断更稳
     */
    private static @Nullable PsiElement skipWhitespace(@Nullable PsiElement element) {
        PsiElement current = element;
        while (current != null) {
            if (current.getNode() == null) return current;
            IElementType type = current.getNode().getElementType();
            if (type == MortiseTokenTypes.LINE_COMMENT
                    || type == MortiseTokenTypes.BLOCK_COMMENT
                    || type == MortiseTokenTypes.DOC_COMMENT
                    || current.getText().isBlank()) {
                current = current.getNextSibling();
                continue;
            }
            return current;
        }
        return null;
    }

    /** 平台 ExecutorAction 的构造函数是 protected，用子类拿 Run 执行器 */
    private static final class MortiseRunAction extends ExecutorAction {
        private MortiseRunAction() {
            super(runExecutor());
        }

        private static @NotNull Executor runExecutor() {
            Executor executor = ExecutorRegistry.getInstance()
                    .getExecutorById(DefaultRunExecutor.EXECUTOR_ID);
            if (executor == null) {
                throw new IllegalStateException("找不到 Run 执行器");
            }
            return executor;
        }
    }
}
