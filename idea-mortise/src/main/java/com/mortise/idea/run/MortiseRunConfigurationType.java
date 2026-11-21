/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.configurations.ConfigurationTypeBase;
import com.mortise.idea.MortiseIcons;

/** 运行配置类型：Run Configuration 里出现「Mortise 程序」 */
public final class MortiseRunConfigurationType extends ConfigurationTypeBase {

    public static final String ID = "MortiseRunConfiguration";
    static final String DISPLAY_NAME = "Mortise 程序";

    public MortiseRunConfigurationType() {
        super(ID, DISPLAY_NAME, "编译成 ELF 后运行 Mortise 程序", MortiseIcons.FILE);
        addFactory(new MortiseConfigurationFactory(this));
    }

    /** 运行配置唯一工厂；producer 与设置页共用 */
    public static com.intellij.execution.configurations.ConfigurationFactory factory() {
        return com.intellij.execution.configurations.ConfigurationTypeUtil
                .findConfigurationType(MortiseRunConfigurationType.class)
                .getConfigurationFactories()[0];
    }
}
