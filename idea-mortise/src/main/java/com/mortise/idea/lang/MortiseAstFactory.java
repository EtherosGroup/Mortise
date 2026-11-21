/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.ASTFactory;
import com.intellij.psi.impl.source.tree.LeafElement;
import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

/**
 * 叶子 PSI 工厂：让词法 token 的 PSI 为 {@link MortiseTokenElement}
 *
 * 平台默认叶子是 LeafPsiElement，经 {@link com.intellij.lang.LanguageASTFactory} 注册后生效
 * 空白沿用平台默认实现，避免影响空白节点的既有处理
 */
public final class MortiseAstFactory extends ASTFactory {

    @Override
    public @Nullable LeafElement createLeaf(@NotNull IElementType type, @NotNull CharSequence text) {
        if (type == MortiseTokenTypes.WHITE_SPACE) {
            return super.createLeaf(type, text);
        }
        return new MortiseTokenElement(type, text);
    }
}
