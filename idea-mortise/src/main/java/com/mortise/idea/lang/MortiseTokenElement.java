/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.psi.impl.source.tree.LeafPsiElement;
import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;

/** 词法 token 的 PSI 叶子节点 */
public class MortiseTokenElement extends LeafPsiElement {

    public MortiseTokenElement(@NotNull IElementType type, @NotNull CharSequence text) {
        super(type, text);
    }

    @Override
    public String toString() {
        return getElementType() + "('" + getText() + "')";
    }
}
