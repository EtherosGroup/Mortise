/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.action;

import com.intellij.openapi.actionSystem.ActionUpdateThread;
import com.intellij.openapi.actionSystem.AnActionEvent;
import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.ide.CopyPasteManager;
import com.intellij.openapi.progress.ProgressIndicator;
import com.intellij.openapi.progress.ProgressManager;
import com.intellij.openapi.progress.Task;
import com.intellij.openapi.project.DumbAwareAction;
import com.intellij.openapi.project.Project;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.mcp.McpBuiltinServer;
import com.mortise.idea.settings.MortiseConfigurable;
import com.mortise.idea.toolchain.Location;
import com.mortise.idea.toolchain.McpConfigJson;
import com.mortise.idea.toolchain.Toolchain;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;

import java.awt.datatransfer.StringSelection;
import java.nio.file.Path;
import java.util.List;
import java.util.Map;

// 复制 MCP 客户端配置：mcpServers.mortise，与 vscode-mortise 的 mortise.copyMcpConfig 同形
public final class CopyMcpConfigAction extends DumbAwareAction {

    public CopyMcpConfigAction() {
        super("复制 MCP 客户端配置", "把 MCP 客户端配置 JSON 复制到剪贴板", null);
    }

    @Override
    public void actionPerformed(@NotNull AnActionEvent event) {
        Project project = event.getProject();
        if (project == null) return;
        ProgressManager.getInstance().run(new Task.Backgroundable(project, "生成 MCP 客户端配置", false) {
            private String json;
            private String problem;
            private String summary;

            @Override
            public void run(@NotNull ProgressIndicator indicator) {
                Location node = Toolchain.locateNode();
                if (node == null) {
                    problem = "未找到 Node：设置 → 工具 → Mortise → Node 路径";
                    return;
                }
                ToolchainStatus.Runtime runtime = ToolchainStatus.runtime();
                Path serverEntry = runtime.mcpServerEntry();
                if (serverEntry == null) {
                    problem = "Node 运行时不可用：" + runtime.problem();
                    return;
                }
                List<Path> roots = Toolchain.workspaceRoots(project);
                String root = roots.isEmpty() ? "" : roots.get(0).toString();
                Location compiler = Toolchain.locateCompiler(project);
                String compilerPath = compiler == null ? "" : compiler.path().toString();
                json = McpConfigJson.build(node.path().toString(), serverEntry.toString(), root, compilerPath);
                summary = "工作区 · " + (root.isEmpty() ? "未检测" : root)
                        + " · 编译器 · " + (compilerPath.isEmpty() ? "未找到" : compilerPath)
                        + builtinSummary();
            }

            @Override
            public void onFinished() {
                Application application = ApplicationManager.getApplication();
                application.invokeLater(() -> {
                    if (problem != null) {
                        MortiseNotifications.error(project, "Mortise MCP 配置", problem,
                                notification -> notification.addAction(MortiseNotifications.action("打开设置",
                                        () -> MortiseConfigurable.openSettings(project))));
                        return;
                    }
                    CopyPasteManager.copyTextToClipboard(json);
                    MortiseNotifications.info(project, "Mortise MCP 配置",
                            "已复制到剪贴板 · mcpServers.mortise\n" + summary);
                });
            }
        });
    }

    /* IDE 内置 MCP 服务器的启用状态与端口：随配置一起展示，省用户去设置里翻 */
    private static String builtinSummary() {
        Map<String, Object> state = McpBuiltinServer.describe();
        if (state == null || state.isEmpty()) return "";
        Object available = state.get("available");
        if (!Boolean.TRUE.equals(available)) return "";
        Object enabled = state.get("enabled");
        Object port = state.get("port");
        if (port == null) port = state.get("configuredPort");
        StringBuilder text = new StringBuilder("\nIDE 内置 MCP · ");
        text.append(Boolean.TRUE.equals(enabled) ? "已开启" : "未开启");
        if (port != null) text.append(" · 端口 ").append(port);
        return text.toString();
    }

    @Override
    public @NotNull ActionUpdateThread getActionUpdateThread() {
        return ActionUpdateThread.BGT;
    }

    @Override
    public void update(@NotNull AnActionEvent event) {
        event.getPresentation().setEnabled(event.getProject() != null);
    }
}
