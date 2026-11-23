/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.openapi.project.Project;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.Location;
import com.mortise.idea.toolchain.Toolchain;
import org.jetbrains.annotations.NotNull;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * 语言服务器初始化与运行期配置的同一份形状
 *
 * 服务端 handleInitialize 直接读 initializationOptions.compilerPath / stdlibDir / args /
 * inlayHints / formatting，applyConfiguration 也接受同样的扁平字段
 */
public final class MortiseLspSettings {

    private MortiseLspSettings() {
    }

    /** 当前设置快照：初始化与运行期下发共用 */
    public static @NotNull Map<String, Object> fromSettings(@NotNull Project project) {
        MortiseSettings settings = MortiseSettings.getInstance();
        Map<String, Object> config = new LinkedHashMap<>();
        Location compiler = Toolchain.locateCompiler(project);
        if (compiler != null) config.put("compilerPath", compiler.path().toString());
        Location stdlib = Toolchain.locateStdlib(project);
        if (stdlib != null) config.put("stdlibDir", stdlib.path().toString());
        config.put("args", new ArrayList<>(settings.extraArgs()));
        Map<String, Object> inlayHints = new LinkedHashMap<>();
        inlayHints.put("keywordNames", settings.isKeywordInlayHints());
        inlayHints.put("parameterNames", settings.isParameterInlayHints());
        inlayHints.put("referenceCounts", settings.isReferenceCountInlayHints());
        config.put("inlayHints", inlayHints);
        Map<String, Object> formatting = new LinkedHashMap<>();
        formatting.put("lineWidth", settings.formatLineWidth());
        formatting.put("alignCaseValues", settings.isAlignCaseValues());
        config.put("formatting", formatting);
        return config;
    }
}
