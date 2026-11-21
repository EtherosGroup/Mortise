/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.openapi.actionSystem.ActionManager;
import com.intellij.openapi.actionSystem.AnAction;
import com.intellij.openapi.actionSystem.CommonDataKeys;
import com.intellij.openapi.actionSystem.DataContext;
import com.intellij.openapi.actionSystem.DefaultActionGroup;
import com.intellij.openapi.actionSystem.impl.SimpleDataContext;
import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.fileEditor.FileEditorManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.ui.popup.JBPopupFactory;
import com.intellij.openapi.ui.popup.ListPopup;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.openapi.wm.StatusBar;
import com.intellij.openapi.wm.StatusBarWidget;
import com.intellij.openapi.wm.WindowManager;
import com.intellij.ui.EditorNotifications;
import com.intellij.util.Consumer;
import com.mortise.idea.action.CheckFileAction;
import com.mortise.idea.action.CheckWorkspaceAction;
import com.mortise.idea.action.CopyMcpConfigAction;
import com.mortise.idea.action.OpenSettingsAction;
import com.mortise.idea.action.RestartLspAction;
import com.mortise.idea.action.ShowToolchainAction;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.Location;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.awt.Component;
import java.awt.event.MouseEvent;

/*
 * 状态栏：Mortise / Mortise ⚠ 两态
 * 点击弹出快捷菜单；工具链缺失或最近一次检查有错误时显示 ⚠
 * 设置变更与检查结果变更都刷新文案
 */
public final class MortiseStatusBarWidget implements StatusBarWidget, StatusBarWidget.TextPresentation {

    private final Project project;
    private final MortiseSettings.Listener settingsListener;
    private final MortiseStatusService.Listener statusListener = this::scheduleRefresh;
    private final Consumer<MouseEvent> clickConsumer = this::showMenu;
    private volatile StatusBar statusBar;

    public MortiseStatusBarWidget(@NotNull Project project) {
        this.project = project;
        this.settingsListener = () -> {
            ToolchainStatus.invalidate();
            ToolchainStatus.refreshAsync(project, this::scheduleRefresh);
            scheduleRefresh();
        };
        MortiseSettings.getInstance().addListener(settingsListener);
        MortiseStatusService.getInstance(project).addListener(statusListener);
        ToolchainStatus.refreshAsync(project, this::scheduleRefresh);
    }

    @Override
    public @NotNull String ID() {
        return MortiseStatusBarWidgetFactory.ID;
    }

    @Override
    public @NotNull WidgetPresentation getPresentation() {
        return this;
    }

    @Override
    public void install(@NotNull StatusBar statusBar) {
        this.statusBar = statusBar;
    }

    @Override
    public @NotNull String getText() {
        // 只读缓存：UI 线程不扫文件系统，缓存缺失时由后台探测回填
        ToolchainStatus.Snapshot snapshot = ToolchainStatus.peek(project);
        if (snapshot == null) {
            ToolchainStatus.refreshAsync(project, this::scheduleRefresh);
            return "Mortise";
        }
        if (!snapshot.complete()) return "Mortise ⚠";
        /* 语言服务器意外退出时切到警示态：否则用户只看到诊断静默消失 */
        if (MortiseLspSupport.hasCrashedClient(project)) return "Mortise ⚠ LSP";
        MortiseCheckResult result = MortiseStatusService.getInstance(project).last();
        if (result == null) return "Mortise";
        return "Mortise " + result.badge();
    }

    @Override
    public float getAlignment() {
        return Component.CENTER_ALIGNMENT;
    }

    @Override
    public @Nullable String getTooltipText() {
        ToolchainStatus.Snapshot snapshot = ToolchainStatus.peek(project);
        if (snapshot == null) {
            ToolchainStatus.refreshAsync(project, this::scheduleRefresh);
            return "<html>Mortise 语言支持<br>工具链探测中</html>";
        }
        StringBuilder html = new StringBuilder("<html>Mortise 语言支持");
        html.append("<br>编译器：").append(compilerText(snapshot));
        html.append("<br>标准库：").append(locationText(snapshot.stdlib()));
        html.append("<br>Node：").append(locationText(snapshot.node()));
        html.append("<br>LSP：").append(snapshot.lspEnabled()
                ? MortiseLspSupport.stateSummary(project)
                : "未启用");
        MortiseCheckResult result = MortiseStatusService.getInstance(project).last();
        if (result != null) {
            html.append("<br>最近检查：").append(escape(result.summary()));
        }
        html.append("<br>点击打开菜单</html>");
        return html.toString();
    }

    @Override
    public @NotNull Consumer<MouseEvent> getClickConsumer() {
        return clickConsumer;
    }

    @Override
    public void dispose() {
        MortiseSettings.getInstance().removeListener(settingsListener);
        if (!project.isDisposed()) {
            MortiseStatusService.getInstance(project).removeListener(statusListener);
        }
    }

    public void refresh() {
        scheduleRefresh();
    }

    private void scheduleRefresh() {
        Application application = ApplicationManager.getApplication();
        application.invokeLater(() -> {
            if (project.isDisposed()) return;
            StatusBar bar = statusBar;
            if (bar == null) bar = WindowManager.getInstance().getStatusBar(project);
            if (bar != null) bar.updateWidget(ID());
            EditorNotifications.getInstance(project).updateAllNotifications();
        });
    }

    private void showMenu(@NotNull MouseEvent event) {
        Component component = event.getComponent();
        if (component == null) return;
        Editor editor = FileEditorManager.getInstance(project).getSelectedTextEditor();
        SimpleDataContext.Builder builder = SimpleDataContext.builder().add(CommonDataKeys.PROJECT, project);
        if (editor != null) {
            builder.add(CommonDataKeys.EDITOR, editor);
            VirtualFile file = editor.getVirtualFile();
            if (file != null) builder.add(CommonDataKeys.VIRTUAL_FILE, file);
        }
        DataContext context = builder.build();
        ListPopup popup = JBPopupFactory.getInstance().createActionGroupPopup(
                "Mortise", menuGroup(), context,
                JBPopupFactory.ActionSelectionAid.SPEEDSEARCH, true);
        popup.showUnderneathOf(component);
    }

    private @NotNull DefaultActionGroup menuGroup() {
        DefaultActionGroup group = new DefaultActionGroup();
        group.add(new OpenSettingsAction());
        group.addSeparator();
        addRegisteredAction(group, "Mortise.CheckFile", CheckFileAction::new);
        addRegisteredAction(group, "Mortise.CheckWorkspace", CheckWorkspaceAction::new);
        addRegisteredAction(group, "Mortise.RestartLsp", RestartLspAction::new);
        addRegisteredAction(group, "Mortise.CopyMcpConfig", CopyMcpConfigAction::new);
        addRegisteredAction(group, "Mortise.ShowToolchain", ShowToolchainAction::new);
        return group;
    }

    private void addRegisteredAction(@NotNull DefaultActionGroup group, @NotNull String id,
                                     @NotNull java.util.function.Supplier<AnAction> fallback) {
        AnAction action = ActionManager.getInstance().getAction(id);
        group.add(action != null ? action : fallback.get());
    }

    private static @NotNull String compilerText(@NotNull ToolchainStatus.Snapshot snapshot) {
        Location compiler = snapshot.compiler();
        if (compiler == null) return "未找到";
        return escape(compiler.path().toString()) + "（" + escape(compiler.source()) + "）";
    }

    private static @NotNull String locationText(@Nullable Location location) {
        if (location == null) return "未找到";
        return escape(location.path().toString()) + "（" + escape(location.source()) + "）";
    }

    private static @NotNull String escape(@NotNull String text) {
        return com.intellij.openapi.util.text.StringUtil.escapeXml(text);
    }
}
