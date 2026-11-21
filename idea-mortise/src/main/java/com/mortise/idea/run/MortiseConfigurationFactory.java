/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.configurations.ConfigurationFactory;
import com.intellij.execution.configurations.ConfigurationType;
import com.intellij.execution.configurations.RunConfiguration;
import com.intellij.openapi.project.Project;
import org.jetbrains.annotations.NotNull;

/** 运行配置工厂：新建的都是空入口文件，由设置页选定 */
public final class MortiseConfigurationFactory extends ConfigurationFactory {

    public MortiseConfigurationFactory(@NotNull ConfigurationType type) {
        super(type);
    }

    @Override
    public @NotNull RunConfiguration createTemplateConfiguration(@NotNull Project project) {
        MortiseRunConfiguration configuration = new MortiseRunConfiguration(
                project, this, MortiseRunConfigurationType.DISPLAY_NAME);
        configuration.setGeneratedName();
        return configuration;
    }

    @Override
    public @NotNull String getId() {
        return "Mortise";
    }
}
