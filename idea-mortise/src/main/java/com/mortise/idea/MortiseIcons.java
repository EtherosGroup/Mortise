/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.openapi.util.IconLoader;

import javax.swing.Icon;

/** 图标：SVG 与 VS Code 扩展同源 */
public final class MortiseIcons {
    public static final Icon FILE = IconLoader.getIcon("/icons/mortise.svg", MortiseIcons.class);

    private MortiseIcons() {
    }
}
