/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import org.jetbrains.annotations.NotNull;

/**
 * 工具名
 *
 * 与 vscode-mortise/src/mcp/tools.mjs 的 TOOL_DEFS 逐字一致；tools/check-mcp.mjs 双向比对两侧名字
 */
public final class MortiseMcpToolNames {

    public static final String VERSION = "mortise_version";
    public static final String CHECK = "mortise_check";
    public static final String BUILD = "mortise_build";
    public static final String RUN = "mortise_run";
    public static final String FORMAT = "mortise_format";
    public static final String SYMBOLS = "mortise_symbols";
    public static final String DEPS = "mortise_deps";
    public static final String REFS = "mortise_refs";
    public static final String HOVER = "mortise_hover";
    public static final String DEFINITION = "mortise_definition";
    public static final String WORKSPACE_CHECK = "mortise_workspace_check";
    public static final String WORKSPACE_SYMBOLS = "mortise_workspace_symbols";
    public static final String TOKENS = "mortise_tokens";

    /** 全部工具名，顺序与 Node 侧 TOOL_DEFS 一致 */
    public static final String[] ALL = {
            VERSION, CHECK, BUILD, RUN, FORMAT, SYMBOLS, DEPS, REFS,
            HOVER, DEFINITION, WORKSPACE_CHECK, WORKSPACE_SYMBOLS, TOKENS,
    };

    private MortiseMcpToolNames() {
    }

    /** 工具类别（IDEA 内置 MCP 服务器按类别分组显示） */
    public static @NotNull String category() {
        return "mortise";
    }

    /** 工具全限定名 */
    public static @NotNull String qualified(@NotNull String name) {
        return "com.mortise.idea.mcp." + name;
    }
}
