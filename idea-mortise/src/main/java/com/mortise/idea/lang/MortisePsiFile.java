/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.extapi.psi.PsiFileBase;
import com.intellij.openapi.fileTypes.FileType;
import com.intellij.psi.FileViewProvider;
import org.jetbrains.annotations.NotNull;

/** Mortise 源文件 PSI 根节点 */
public final class MortisePsiFile extends PsiFileBase {

    public MortisePsiFile(@NotNull FileViewProvider viewProvider) {
        super(viewProvider, MortiseLanguage.INSTANCE);
    }

    @Override
    public @NotNull FileType getFileType() {
        return MortiseFileType.INSTANCE;
    }

    @Override
    public String toString() {
        return "Mortise 文件";
    }
}
