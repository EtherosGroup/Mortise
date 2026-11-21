/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.openapi.util.IconLoader;

import javax.swing.Icon;

/**
 * 图标
 *
 * 文件类型图标必须是 16×16：文件树按图标固有尺寸绘制，128×128 的图会撑满两行
 * 明暗两套按平台约定命名（_dark 后缀由 IconLoader 在深色主题下自动选中）
 */
public final class MortiseIcons {
    /** 文件类型图标（16×16） */
    public static final Icon FILE = IconLoader.getIcon("/icons/mortise.svg", MortiseIcons.class);

    private MortiseIcons() {
    }
}
