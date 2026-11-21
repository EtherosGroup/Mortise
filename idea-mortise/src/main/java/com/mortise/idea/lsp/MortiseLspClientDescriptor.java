/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lsp;

import com.intellij.execution.ExecutionException;
import com.intellij.execution.configurations.GeneralCommandLine;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.platform.lsp.api.ProjectWideLspClientDescriptor;
import com.intellij.platform.lsp.api.customization.LspCustomization;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.Location;
import com.mortise.idea.toolchain.MortiseFiles;
import com.mortise.idea.toolchain.Toolchain;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/*
 * LSP 客户端描述：把随插件分发的 Node 语言服务器接进 IDE
 *
 * 初始化参数与 vscode-mortise 的 initializationOptions 同形（compilerPath / stdlibDir /
 * args / inlayHints / formatting），服务端行为因此与 VS Code 一致
 */
final class MortiseLspClientDescriptor extends ProjectWideLspClientDescriptor {

    private static final String LANGUAGE_ID = "mortise";

    MortiseLspClientDescriptor(@NotNull Project project) {
        super(project, "Mortise");
    }

    @Override
    public boolean isSupportedFile(@NotNull VirtualFile file) {
        return MortiseFiles.isMortiseFile(file);
    }

    @Override
    public @NotNull GeneralCommandLine createCommandLine() throws ExecutionException {
        Location node = Toolchain.locateNode();
        if (node == null) {
            throw new ExecutionException("未找到 Node：设置 → 工具 → Mortise → Node 路径");
        }
        ToolchainStatus.Runtime runtime = ToolchainStatus.runtime();
        Path serverEntry = runtime.lspServerEntry();
        if (serverEntry == null) {
            throw new ExecutionException("Node 运行时不可用：" + runtime.problem());
        }
        GeneralCommandLine commandLine = new GeneralCommandLine(node.path().toString(), serverEntry.toString());
        commandLine.setCharset(StandardCharsets.UTF_8);
        List<Path> roots = Toolchain.workspaceRoots(getProject());
        if (!roots.isEmpty()) {
            commandLine.withWorkingDirectory(roots.get(0));
        }
        return commandLine;
    }

    @Override
    public @NotNull String getLanguageId(@NotNull VirtualFile file) {
        return LANGUAGE_ID;
    }

    @Override
    public @Nullable Object createInitializationOptions() {
        return settingsMap();
    }

    // workspace/configuration 的 section 为 mortise 时返回该段设置本身
    @Override
    public @Nullable Object getWorkspaceConfiguration(org.eclipse.lsp4j.ConfigurationItem item) {
        if (item == null || item.getSection() == null) return settingsMap();
        String section = item.getSection();
        return section.equals("mortise") || section.startsWith("mortise.") ? settingsMap() : null;
    }

    @Override
    public @NotNull LspCustomization getLspCustomization() {
        return new LspCustomization();
    }

    // 与 vscode-mortise 的 mortise.* 设置同形：初始化解包，不做 mortise 包装
    private @NotNull Map<String, Object> settingsMap() {
        MortiseSettings settings = MortiseSettings.getInstance();
        Map<String, Object> config = new LinkedHashMap<>();
        Location compiler = Toolchain.locateCompiler(getProject());
        if (compiler != null) config.put("compilerPath", compiler.path().toString());
        Location stdlib = Toolchain.locateStdlib(getProject());
        if (stdlib != null) config.put("stdlibDir", stdlib.path().toString());
        config.put("args", new ArrayList<>(settings.extraArgs()));
        Map<String, Object> inlayHints = new LinkedHashMap<>();
        inlayHints.put("keywordNames", settings.isKeywordInlayHints());
        inlayHints.put("parameterNames", settings.isParameterInlayHints());
        config.put("inlayHints", inlayHints);
        Map<String, Object> formatting = new LinkedHashMap<>();
        formatting.put("lineWidth", settings.formatLineWidth());
        formatting.put("alignCaseValues", settings.isAlignCaseValues());
        config.put("formatting", formatting);
        return config;
    }
}
