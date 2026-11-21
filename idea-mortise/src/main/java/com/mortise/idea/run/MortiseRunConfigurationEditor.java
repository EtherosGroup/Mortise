/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.configurations.RunConfiguration;
import com.intellij.openapi.fileChooser.FileChooserDescriptor;
import com.intellij.openapi.options.ConfigurationException;
import com.intellij.openapi.options.SettingsEditor;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.ui.TextFieldWithBrowseButton;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.ui.components.JBCheckBox;
import com.intellij.ui.components.JBLabel;
import com.intellij.ui.components.JBTextField;
import com.intellij.util.ui.FormBuilder;
import org.jetbrains.annotations.NotNull;

import javax.swing.JComponent;
import javax.swing.JPanel;

/** 运行配置设置页：入口文件、程序参数、工作目录、编译器开关 */
public final class MortiseRunConfigurationEditor extends SettingsEditor<RunConfiguration> {

    private final Project project;
    private final TextFieldWithBrowseButton mainFileField = new TextFieldWithBrowseButton();
    private final JBTextField programArgsField = new JBTextField();
    private final TextFieldWithBrowseButton workingDirectoryField = new TextFieldWithBrowseButton();
    private final JBTextField heapSizeField = new JBTextField();
    private final JBCheckBox debugBox = new JBCheckBox("调试信息（-g）");
    private final JBCheckBox boundsCheckBox = new JBCheckBox("数组越界检查（--bounds-check）");
    private final JBCheckBox checkLeaksBox = new JBCheckBox("退出时检查泄漏（--check-leaks）");
    private final JBCheckBox nilCheckBox = new JBCheckBox("空指针检查（--nil-check）");
    private final JBCheckBox warningsBox = new JBCheckBox("显示编译器警告（--warnings）");
    private final JBCheckBox noGcBox = new JBCheckBox("关闭死代码消除（--no-gc）");
    private final JBCheckBox noIcfBox = new JBCheckBox("关闭函数体去重（--no-icf）");

    MortiseRunConfigurationEditor(@NotNull Project project) {
        this.project = project;
        FileChooserDescriptor mainFileDescriptor = new FileChooserDescriptor(true, false, false, false, false, false)
                .withFileFilter(file -> isMortiseFile(file))
                .withTitle("选择 Mortise 入口文件");
        mainFileField.addBrowseFolderListener(project, mainFileDescriptor);
        workingDirectoryField.addBrowseFolderListener(project,
                new FileChooserDescriptor(false, true, false, false, false, false)
                        .withTitle("选择工作目录"));
        heapSizeField.getEmptyText().setText("默认 1048576");
    }

    private static boolean isMortiseFile(@NotNull VirtualFile file) {
        String extension = file.getExtension();
        return "mortise".equalsIgnoreCase(extension) || "mor".equalsIgnoreCase(extension);
    }

    @Override
    protected void resetEditorFrom(@NotNull RunConfiguration configuration) {
        MortiseRunConfigurationOptions options = ((MortiseRunConfiguration) configuration).getOptions();
        mainFileField.setText(options.getMainFile());
        programArgsField.setText(options.getProgramArgs());
        workingDirectoryField.setText(options.getWorkingDirectory());
        heapSizeField.setText(options.getHeapSize());
        debugBox.setSelected(options.isDebug());
        boundsCheckBox.setSelected(options.isBoundsCheck());
        checkLeaksBox.setSelected(options.isCheckLeaks());
        nilCheckBox.setSelected(options.isNilCheck());
        warningsBox.setSelected(options.isWarnings());
        noGcBox.setSelected(options.isNoGc());
        noIcfBox.setSelected(options.isNoIcf());
    }

    @Override
    protected void applyEditorTo(@NotNull RunConfiguration configuration) throws ConfigurationException {
        MortiseRunConfigurationOptions options = ((MortiseRunConfiguration) configuration).getOptions();
        options.setMainFile(mainFileField.getText().trim());
        options.setProgramArgs(programArgsField.getText());
        options.setWorkingDirectory(workingDirectoryField.getText().trim());
        options.setHeapSize(heapSizeField.getText().trim());
        options.setDebug(debugBox.isSelected());
        options.setBoundsCheck(boundsCheckBox.isSelected());
        options.setCheckLeaks(checkLeaksBox.isSelected());
        options.setNilCheck(nilCheckBox.isSelected());
        options.setWarnings(warningsBox.isSelected());
        options.setNoGc(noGcBox.isSelected());
        options.setNoIcf(noIcfBox.isSelected());
        String heapSize = options.getHeapSize();
        if (!heapSize.isEmpty()) {
            try {
                long value = Long.parseLong(heapSize);
                if (value < 65_536L || value > (1L << 30)) {
                    throw new ConfigurationException("堆大小应在 65536 到 1073741824 之间");
                }
            } catch (NumberFormatException e) {
                throw new ConfigurationException("堆大小必须是整数：" + heapSize);
            }
        }
        if (options.getMainFile().isBlank()) {
            throw new ConfigurationException("请选择入口文件");
        }
    }

    @Override
    protected @NotNull JComponent createEditor() {
        JPanel options = new JPanel();
        options.setLayout(new java.awt.GridLayout(0, 2, 8, 4));
        options.add(debugBox);
        options.add(boundsCheckBox);
        options.add(checkLeaksBox);
        options.add(nilCheckBox);
        options.add(warningsBox);
        options.add(noGcBox);
        options.add(noIcfBox);

        return FormBuilder.createFormBuilder()
                .addLabeledComponent(new JBLabel("入口文件："), mainFileField)
                .addLabeledComponent(new JBLabel("程序参数："), programArgsField)
                .addLabeledComponent(new JBLabel("工作目录："), workingDirectoryField)
                .addLabeledComponent(new JBLabel("堆大小："), heapSizeField)
                .addComponent(new JBLabel("编译器开关："))
                .addComponent(options)
                .addComponentFillVertically(new JPanel(), 0)
                .getPanel();
    }

    @Override
    public void disposeEditor() {
        // 无外部资源
    }
}
