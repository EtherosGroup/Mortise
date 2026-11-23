/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.settings;

import com.intellij.ide.plugins.IdeaPluginDescriptor;
import com.intellij.ide.plugins.PluginManager;
import com.intellij.notification.Notification;
import com.intellij.openapi.application.Application;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.fileChooser.FileChooserDescriptor;
import com.intellij.openapi.fileChooser.FileChooserDescriptorFactory;
import com.intellij.openapi.options.ConfigurationException;
import com.intellij.openapi.options.SearchableConfigurable;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.project.ProjectManager;
import com.intellij.openapi.ui.Messages;
import com.intellij.openapi.ui.TextFieldWithBrowseButton;
import com.intellij.openapi.extensions.PluginId;
import com.intellij.ui.CollectionListModel;
import com.intellij.ui.JBIntSpinner;
import com.intellij.ui.ToolbarDecorator;
import com.intellij.ui.components.JBCheckBox;
import com.intellij.ui.components.JBLabel;
import com.intellij.ui.components.JBList;
import com.intellij.util.ui.FormBuilder;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.lsp.MortiseLspSettingsSync;
import com.mortise.idea.MortisePlugin;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.toolchain.Toolchain;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.JComponent;
import javax.swing.JPanel;
import javax.swing.JTextField;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/*
 * 设置页：工具链路径、编译器诊断开关、LSP 与格式化参数
 * 字段名与 MortiseSettings.State 同名，改动会丢用户已有配置
 */
public final class MortiseConfigurable implements SearchableConfigurable {

    private static final int LINE_WIDTH_MAX = 400;
    private static final String[] LSP_KEYS = {
            "compilerPath", "stdlibPath", "nodePath", "extraArgs", "lspEnabled",
            "keywordInlayHints", "parameterInlayHints", "formatLineWidth", "alignCaseValues"
    };

    private TextFieldWithBrowseButton compilerField;
    private TextFieldWithBrowseButton stdlibField;
    private TextFieldWithBrowseButton nodeField;
    private CollectionListModel<String> extraArgsModel;
    private JBList<String> extraArgsList;
    private JBCheckBox lspEnabledBox;
    private JBCheckBox compilerDiagnosticsBox;
    private JBCheckBox warningsBox;
    private JBCheckBox keywordInlayBox;
    private JBCheckBox parameterInlayBox;
    private JBCheckBox referenceCountBox;
    private JBCheckBox alignCaseBox;
    private JBIntSpinner lineWidthSpinner;
    private JPanel panel;

    public static void openSettings(@Nullable Project project) {
        Application application = ApplicationManager.getApplication();
        application.invokeLater(() -> com.intellij.openapi.options.ShowSettingsUtil.getInstance()
                .showSettingsDialog(project, MortiseConfigurable.class));
    }

    @Override
    public @NotNull String getId() {
        return "com.mortise.idea.settings";
    }

    @Override
    public @NotNull String getDisplayName() {
        return "Mortise";
    }

    @Override
    public @Nullable JComponent createComponent() {
        if (panel == null) panel = buildPanel();
        return panel;
    }

    @Override
    public boolean isModified() {
        if (panel == null) return false;
        MortiseSettings settings = MortiseSettings.getInstance();
        return changed(compilerField.getTextField(), settings.compilerPath())
                || changed(stdlibField.getTextField(), settings.stdlibPath())
                || changed(nodeField.getTextField(), settings.nodePath())
                || !extraArgsModel.getItems().equals(settings.extraArgs())
                || lspEnabledBox.isSelected() != settings.isLspEnabled()
                || compilerDiagnosticsBox.isSelected() != settings.isCompilerDiagnostics()
                || warningsBox.isSelected() != settings.isWarnings()
                || keywordInlayBox.isSelected() != settings.isKeywordInlayHints()
                || parameterInlayBox.isSelected() != settings.isParameterInlayHints()
                || referenceCountBox.isSelected() != settings.isReferenceCountInlayHints()
                || alignCaseBox.isSelected() != settings.isAlignCaseValues()
                || lineWidthSpinner.getNumber() != settings.formatLineWidth();
    }

    @Override
    public void apply() throws ConfigurationException {
        MortiseSettings settings = MortiseSettings.getInstance();
        Set<String> before = lspFingerprint(settings);

        settings.setCompilerPath(compilerField.getText());
        settings.setStdlibPath(stdlibField.getText());
        settings.setNodePath(nodeField.getText());
        settings.setExtraArgs(extraArgsModel.getItems());
        settings.setLspEnabled(lspEnabledBox.isSelected());
        settings.setCompilerDiagnostics(compilerDiagnosticsBox.isSelected());
        settings.setWarnings(warningsBox.isSelected());
        settings.setKeywordInlayHints(keywordInlayBox.isSelected());
        settings.setParameterInlayHints(parameterInlayBox.isSelected());
        settings.setReferenceCountInlayHints(referenceCountBox.isSelected());
        settings.setAlignCaseValues(alignCaseBox.isSelected());
        settings.setFormatLineWidth(lineWidthSpinner.getNumber());

        ToolchainStatus.invalidate();
        com.mortise.idea.lsp.MortiseLspProvider.invalidateAvailability();
        settings.notifyChanged();

        /*
         * 语言服务器支持 workspace/didChangeConfiguration 热更新：把新设置直接推给运行中的客户端，
         * 不必重载窗口。推不到的字段（如 lspEnabled 开关本身）仍提示重启
         */
        boolean changed = !before.equals(lspFingerprint(settings));
        boolean pushed = false;
        if (changed) {
            for (Project project : ProjectManager.getInstance().getOpenProjects()) {
                MortiseLspSettingsSync.push(project);
                pushed = true;
            }
        }
        if (changed && !pushed) {
            MortiseNotifications.info(null, "Mortise LSP 设置已变更",
                    "重载窗口或点「重启语言服务器」后生效",
                    MortiseConfigurable::attachRestartAction);
        }
    }

    @Override
    public void reset() {
        if (panel == null) return;
        loadFields(MortiseSettings.getInstance());
    }

    @Override
    public void disposeUIResources() {
        panel = null;
    }

    /** 字段提示：鼠标悬停可见；JTextField 没有 emptyText，用 tooltip 表达 */
    private static void hint(@NotNull TextFieldWithBrowseButton field, @NotNull String text) {
        field.getTextField().setToolTipText(text);
        field.setToolTipText(text);
    }

    private @NotNull JPanel buildPanel() {
        compilerField = fileField("选择 mortisec 可执行文件", false);
        stdlibField = fileField("选择标准库目录", true);
        nodeField = fileField("选择 Node 可执行文件", false);
        /* 留空即可自动查找；把「填哪一层」写进提示，这是实际最容易填错的地方 */
        hint(compilerField, "留空自动查找：PATH / 工作区 compiler/build");
        hint(stdlibField, "留空自动查找；也可填仓库根或 stdlib 目录");
        hint(nodeField, "留空自动查找：PATH / nvm / volta / fnm / asdf");

        extraArgsModel = new CollectionListModel<>(new ArrayList<>());
        extraArgsList = new JBList<>(extraArgsModel);
        extraArgsList.setEmptyText("无额外编译参数");
        JPanel extraArgsPanel = ToolbarDecorator.createDecorator(extraArgsList)
                .setAddAction(button -> addExtraArg())
                .setEditAction(button -> editExtraArg())
                .setRemoveAction(button -> removeExtraArg())
                .setPreferredSize(new java.awt.Dimension(600, 140))
                .createPanel();

        lspEnabledBox = new JBCheckBox("启用语言服务器（LSP）");
        compilerDiagnosticsBox = new JBCheckBox("编译器诊断");
        warningsBox = new JBCheckBox("显示 warning");
        keywordInlayBox = new JBCheckBox("关键字行内提示");
        parameterInlayBox = new JBCheckBox("形参名行内提示");
        referenceCountBox = new JBCheckBox("引用计数显示在签名右侧");
        alignCaseBox = new JBCheckBox("case 值对齐");
        lineWidthSpinner = new JBIntSpinner(0, 0, LINE_WIDTH_MAX);

        JPanel built = FormBuilder.createFormBuilder()
                .addLabeledComponent("编译器路径", compilerField)
                .addLabeledComponent("标准库路径", stdlibField)
                .addLabeledComponent("Node 路径", nodeField)
                .addLabeledComponent("额外编译参数", extraArgsPanel)
                .addSeparator()
                .addComponent(lspEnabledBox)
                .addComponent(compilerDiagnosticsBox)
                .addComponent(warningsBox)
                .addComponent(keywordInlayBox)
                .addComponent(parameterInlayBox)
                .addComponent(referenceCountBox)
                .addComponent(alignCaseBox)
                .addLabeledComponent("格式化折行宽度（0 = 默认）", lineWidthSpinner)
                .addComponent(new JBLabel("编译器路径留空时依次查找 MORTISE_COMPILER、PATH、工作区 compiler/build"))
                .addComponent(new JBLabel("标准库路径可填仓库根（含 stdlib/）、stdlib/ 或 stdlib/mortise/lang；"
                        + "留空时依次查找 MORTISE_STDLIB、工作区根、mortisec 上级目录"))
                .addComponent(new JBLabel("Node 路径留空时依次查找 MORTISE_NODE、PATH、"
                        + "常见安装位置、nvm / volta / fnm / asdf（取最新版本）"))
                .addComponentFillVertically(new JPanel(), 0)
                .getPanel();
        loadFields(MortiseSettings.getInstance());
        return built;
    }

    // 按设置回填控件：组件创建与 reset 共用
    private void loadFields(@NotNull MortiseSettings settings) {
        compilerField.setText(nullToEmpty(settings.compilerPath()));
        stdlibField.setText(nullToEmpty(settings.stdlibPath()));
        nodeField.setText(nullToEmpty(settings.nodePath()));
        extraArgsModel.replaceAll(new ArrayList<>(settings.extraArgs()));
        lspEnabledBox.setSelected(settings.isLspEnabled());
        compilerDiagnosticsBox.setSelected(settings.isCompilerDiagnostics());
        warningsBox.setSelected(settings.isWarnings());
        keywordInlayBox.setSelected(settings.isKeywordInlayHints());
        parameterInlayBox.setSelected(settings.isParameterInlayHints());
        referenceCountBox.setSelected(settings.isReferenceCountInlayHints());
        alignCaseBox.setSelected(settings.isAlignCaseValues());
        lineWidthSpinner.setNumber(settings.formatLineWidth());
    }

    private @NotNull TextFieldWithBrowseButton fileField(@NotNull String title, boolean directory) {
        TextFieldWithBrowseButton field = new TextFieldWithBrowseButton();
        FileChooserDescriptor descriptor = directory
                ? FileChooserDescriptorFactory.createSingleFolderDescriptor()
                : FileChooserDescriptorFactory.createSingleFileDescriptor();
        descriptor.setTitle(title);
        field.addBrowseFolderListener(new com.intellij.openapi.ui.TextBrowseFolderListener(descriptor));
        return field;
    }

    private void addExtraArg() {
        String value = Messages.showInputDialog("额外编译参数", "添加编译参数", Messages.getQuestionIcon());
        if (value == null) return;
        String trimmed = value.trim();
        if (trimmed.isEmpty()) return;
        extraArgsModel.add(trimmed);
    }

    private void editExtraArg() {
        int index = extraArgsList.getSelectedIndex();
        if (index < 0) return;
        String value = Messages.showInputDialog(extraArgsModel.getElementAt(index), "修改编译参数",
                Messages.getQuestionIcon());
        if (value == null) return;
        String trimmed = value.trim();
        if (trimmed.isEmpty()) return;
        extraArgsModel.remove(index);
        extraArgsModel.add(index, trimmed);
    }

    private void removeExtraArg() {
        int index = extraArgsList.getSelectedIndex();
        if (index < 0) return;
        extraArgsModel.remove(index);
    }

    private static boolean changed(@NotNull JTextField field, @Nullable String value) {
        return !field.getText().trim().equals(nullToEmpty(value));
    }

    private static @NotNull String nullToEmpty(@Nullable String value) {
        return value == null ? "" : value;
    }

    // LSP 相关设置的指纹：变更后需要重启语言服务器，其余设置即时生效
    private static @NotNull Set<String> lspFingerprint(@NotNull MortiseSettings settings) {
        Set<String> values = new LinkedHashSet<>();
        for (String key : LSP_KEYS) {
            values.add(key + "=" + switch (key) {
                case "compilerPath" -> nullToEmpty(settings.compilerPath());
                case "stdlibPath" -> nullToEmpty(settings.stdlibPath());
                case "nodePath" -> nullToEmpty(settings.nodePath());
                case "extraArgs" -> String.join("\u0000", settings.extraArgs());
                case "lspEnabled" -> Boolean.toString(settings.isLspEnabled());
                case "keywordInlayHints" -> Boolean.toString(settings.isKeywordInlayHints());
                case "parameterInlayHints" -> Boolean.toString(settings.isParameterInlayHints());
                case "formatLineWidth" -> Integer.toString(settings.formatLineWidth());
                case "alignCaseValues" -> Boolean.toString(settings.isAlignCaseValues());
                default -> "";
            });
        }
        return values;
    }

    private static void attachRestartAction(@NotNull Notification notification) {
        notification.addAction(MortiseNotifications.action("重启语言服务器", () -> {
            if (!MortiseSettings.getInstance().isLspEnabled()) return;
            if (Toolchain.nodeExecutable() == null) return;
            for (Project project : ProjectManager.getInstance().getOpenProjects()) {
                MortiseLspSupport.restart(project);
            }
        }));
    }

    public static @Nullable String pluginVersion() {
        @SuppressWarnings("deprecation")
        IdeaPluginDescriptor descriptor = PluginManager.getPlugin(PluginId.getId(MortisePlugin.PLUGIN_ID));
        if (descriptor == null || descriptor.getVersion() == null || descriptor.getVersion().isBlank()) return null;
        return descriptor.getVersion();
    }
}
