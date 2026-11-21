/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.BracePair;
import com.intellij.lang.PairedBraceMatcher;
import com.intellij.psi.PsiFile;
import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

/**
 * 括号匹配：{ } () [ ] 与泛型尖括号
 *
 * 注释、字符串、字符是单 token，其中的花括号不产生括号 token，天然不参与匹配
 */
public final class MortiseBraceMatcher implements PairedBraceMatcher {

    private static final BracePair[] PAIRS = {
            new BracePair(MortiseTokenTypes.LBRACE, MortiseTokenTypes.RBRACE, true),
            new BracePair(MortiseTokenTypes.LPAREN, MortiseTokenTypes.RPAREN, false),
            new BracePair(MortiseTokenTypes.LBRACKET, MortiseTokenTypes.RBRACKET, false),
            new BracePair(MortiseTokenTypes.GENERIC_LT, MortiseTokenTypes.GENERIC_GT, false),
    };

    @Override
    public BracePair @NotNull [] getPairs() {
        return PAIRS;
    }

    @Override
    public boolean isPairedBracesAllowedBeforeType(@NotNull IElementType lbraceType,
                                                   @Nullable IElementType contextType) {
        return true;
    }

    @Override
    public int getCodeConstructStart(@NotNull PsiFile file, int openingBraceOffset) {
        return openingBraceOffset;
    }
}
