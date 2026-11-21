/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import org.jetbrains.annotations.NotNull;

/** 可预期的工具失败：入参非法、路径越界、工具链缺失；协议层转成 isError 结果 */
final class McpToolError extends RuntimeException {

    McpToolError(@NotNull String message) {
        super(message);
    }
}
