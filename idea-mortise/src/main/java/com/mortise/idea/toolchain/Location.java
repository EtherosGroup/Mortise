/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import org.jetbrains.annotations.NotNull;

import java.nio.file.Path;

// 定位结果：路径 + 来源标签
public record Location(@NotNull Path path, @NotNull String source) {
}
