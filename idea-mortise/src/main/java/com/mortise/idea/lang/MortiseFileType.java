/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.fileTypes.LanguageFileType;
import com.mortise.idea.MortiseIcons;
import org.jetbrains.annotations.NotNull;

import javax.swing.Icon;

/** 文件类型 Mortise（.mortise / .mor） */
public final class MortiseFileType extends LanguageFileType {
    public static final MortiseFileType INSTANCE = new MortiseFileType();

    private MortiseFileType() {
        super(MortiseLanguage.INSTANCE);
    }

    @Override
    public @NotNull String getName() {
        return "Mortise";
    }

    @Override
    public @NotNull String getDescription() {
        return "Mortise 源文件";
    }

    @Override
    public @NotNull String getDefaultExtension() {
        return "mortise";
    }

    @Override
    public @NotNull Icon getIcon() {
        return MortiseIcons.FILE;
    }
}
