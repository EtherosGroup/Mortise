/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.codeInsight.template.TemplateActionContext;
import com.intellij.codeInsight.template.TemplateContextType;
import org.jetbrains.annotations.NotNull;

// Mortise 代码片段上下文
//
// 只在 Mortise 文件内生效
public final class MortiseTemplateContextType extends TemplateContextType {

    public static final String CONTEXT_ID = "MORTISE";

    public MortiseTemplateContextType() {
        super(CONTEXT_ID, "Mortise");
    }

    @Override
    public boolean isInContext(@NotNull TemplateActionContext context) {
        return context.getFile().getLanguage().isKindOf(MortiseLanguage.INSTANCE);
    }
}
