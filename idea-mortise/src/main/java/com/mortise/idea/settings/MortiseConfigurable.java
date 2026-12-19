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
import com.mortise.idea.action.ShowToolchainAction;
import com.mortise.idea.lsp.MortiseLspSettingsSync;
import com.mortise.idea.MortisePlugin;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.toolchain.MortiseToolchainValidator;
import com.mortise.idea.toolchain.Toolchain;
import com.mortise.idea.toolchain.ToolchainStatus;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.JButton;
import javax.swing.JComponent;
import javax.swing.JPanel;
import javax.swing.JTextField;
import java.awt.FlowLayout;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

// 设置页：工具链路径、编译器诊断开关、LSP 与格式化参数
// 字段名与 MortiseSettings.State 同名，改动会丢用户已有配置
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
        String pathError = MortiseToolchainValidator.error(
                compilerField.getText(), stdlibField.getText(), nodeField.getText());
        if (pathError != null) throw new ConfigurationException(pathError);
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

        // 语言服务器支持 workspace/didChangeConfiguration 热更新：新设置直接推给运行中的客户端
        // 推不到的字段（如 lspEnabled 开关本身）仍提示重启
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
                    "生效方式：重载窗口，或「重启语言服务器」",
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

    // 字段提示：JTextField 没有 emptyText，用 tooltip 表达
    private static void hint(@NotNull TextFieldWithBrowseButton field, @NotNull String text) {
        field.getTextField().setToolTipText(text);
        field.setToolTipText(text);
    }

    private void autoFillToolchain() {
        Project project = currentProject();
        Path compiler = Toolchain.compilerPath(project);
        Path stdlib = Toolchain.stdlibDir(project);
        Path node = Toolchain.nodeExecutable();
        boolean filled = false;
        if (compiler != null) {
            compilerField.setText(compiler.toString());
            filled = true;
        }
        if (stdlib != null) {
            stdlibField.setText(stdlib.toString());
            filled = true;
        }
        if (node != null) {
            nodeField.setText(node.toString());
            filled = true;
        }
        if (!filled) {
            Messages.showInfoMessage(project, "没有找到 mortisec / 标准库 / Node，请手动填写或用「检测工具链」查看原因。",
                    "Mortise 工具链");
        }
    }

    private @NotNull JPanel buildPanel() {
        compilerField = fileField("选择 mortisec 可执行文件", false);
        stdlibField = fileField("选择标准库目录", true);
        nodeField = fileField("选择 Node 可执行文件", false);
        // 留空即自动查找；「填哪一层」写进提示
        hint(compilerField, "查找顺序：PATH、工作区 compiler/build（留空即自动查找）");
        hint(stdlibField, "可填仓库根或 stdlib 目录（留空即自动查找）");
        hint(nodeField, "查找顺序：PATH、nvm / volta / fnm / asdf（留空即自动查找）");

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
        warningsBox = new JBCheckBox("显示 warning（--warnings）");
        keywordInlayBox = new JBCheckBox("关键字行内提示");
        parameterInlayBox = new JBCheckBox("形参名行内提示");
        referenceCountBox = new JBCheckBox("签名右侧显示引用计数");
        alignCaseBox = new JBCheckBox("case 值列对齐");
        lineWidthSpinner = new JBIntSpinner(0, 0, LINE_WIDTH_MAX);

        JButton checkToolchain = new JButton("检测工具链");
        checkToolchain.addActionListener(event -> ShowToolchainAction.showDialog(currentProject()));
        JButton autoFillToolchain = new JButton("自动填入");
        autoFillToolchain.addActionListener(event -> autoFillToolchain());
        JPanel toolchainPanel = new JPanel(new FlowLayout(FlowLayout.LEFT, 0, 0));
        toolchainPanel.add(checkToolchain);
        toolchainPanel.add(autoFillToolchain);
        toolchainPanel.add(new JBLabel("  查看定位结果，或把找到的路径填进上面的输入框"));

        JPanel built = FormBuilder.createFormBuilder()
                .addLabeledComponent("编译器路径", compilerField)
                .addLabeledComponent("标准库路径", stdlibField)
                .addLabeledComponent("Node 路径", nodeField)
                .addComponent(toolchainPanel)
                .addLabeledComponent("额外编译参数", extraArgsPanel)
                .addSeparator()
                .addComponent(lspEnabledBox)
                .addComponent(compilerDiagnosticsBox)
                .addComponent(warningsBox)
                .addComponent(keywordInlayBox)
                .addComponent(parameterInlayBox)
                .addComponent(referenceCountBox)
                .addComponent(alignCaseBox)
                .addLabeledComponent("格式化折行宽度（0 = 不折行）", lineWidthSpinner)
                .addComponent(new JBLabel("编译器路径查找顺序：MORTISE_COMPILER、PATH、工作区 compiler/build"))
                .addComponent(new JBLabel("标准库路径取值：仓库根（含 stdlib/）、stdlib/、stdlib/mortise（分层标准库根）"
                        + "；查找顺序：MORTISE_STDLIB、工作区根、mortisec 上级目录"))
                .addComponent(new JBLabel("Node 路径查找顺序：MORTISE_NODE、PATH、"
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

    private static @Nullable Project currentProject() {
        for (Project project : ProjectManager.getInstance().getOpenProjects()) {
            if (!project.isDisposed()) return project;
        }
        return null;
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
