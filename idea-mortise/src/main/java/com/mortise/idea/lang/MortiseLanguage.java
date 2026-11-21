/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.Language;

/** Mortise 语言单例；构造即向平台注册 id */
public final class MortiseLanguage extends Language {
    public static final MortiseLanguage INSTANCE = new MortiseLanguage();

    private MortiseLanguage() {
        super("mortise");
    }
}
