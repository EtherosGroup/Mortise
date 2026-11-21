/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.fileTypes.FileType;
import com.intellij.psi.codeStyle.CommonCodeStyleSettings;
import com.intellij.psi.codeStyle.FileTypeIndentOptionsProvider;
import org.jetbrains.annotations.NotNull;

/**
 * 缩进默认值
 *
 * 默认 4 空格、不用制表符，与格式化器与样例代码一致；
 * 用户仍可在 设置 → 编辑器 → 代码样式 → Mortise 里改
 */
public final class MortiseIndentOptionsProvider implements FileTypeIndentOptionsProvider {

    private static final int DEFAULT_INDENT = 4;

    @Override
    public CommonCodeStyleSettings.@NotNull IndentOptions createIndentOptions() {
        CommonCodeStyleSettings.IndentOptions options = new CommonCodeStyleSettings.IndentOptions();
        options.INDENT_SIZE = DEFAULT_INDENT;
        options.CONTINUATION_INDENT_SIZE = DEFAULT_INDENT;
        options.TAB_SIZE = DEFAULT_INDENT;
        options.USE_TAB_CHARACTER = false;
        options.SMART_TABS = false;
        return options;
    }

    @Override
    public @NotNull FileType getFileType() {
        return MortiseFileType.INSTANCE;
    }

    @Override
    public @NotNull String getPreviewText() {
        return String.join("\n",
                "public class Widget {",
                "    self s32 id;",
                "",
                "    public s32 getId() {",
                "        return this.id;",
                "    }",
                "}",
                "");
    }

    @Override
    public void prepareForReformat(com.intellij.psi.PsiFile psiFile) {
        // 无需预处理：格式化由语言服务器负责
    }
}
