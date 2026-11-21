/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.configurations.LocatableRunConfigurationOptions;
import com.intellij.util.xmlb.annotations.OptionTag;
import com.intellij.util.xmlb.annotations.Tag;
import org.jetbrains.annotations.NotNull;

/** 运行配置的持久化字段；名称即 XML 属性名，改动会丢用户已存的配置 */
public final class MortiseRunConfigurationOptions extends LocatableRunConfigurationOptions {

    private String mainFile = "";
    private String programArgs = "";
    private String workingDirectory = "";
    private boolean debug = false;
    private boolean boundsCheck = false;
    private boolean checkLeaks = false;
    private boolean nilCheck = false;
    private boolean warnings = false;
    private boolean noGc = false;
    private boolean noIcf = false;
    private String heapSize = "";

    @Tag("mainFile")
    public @NotNull String getMainFile() {
        return mainFile;
    }

    public void setMainFile(@NotNull String value) {
        mainFile = value;
    }

    @Tag("programArgs")
    public @NotNull String getProgramArgs() {
        return programArgs;
    }

    public void setProgramArgs(@NotNull String value) {
        programArgs = value;
    }

    @Tag("workingDirectory")
    public @NotNull String getWorkingDirectory() {
        return workingDirectory;
    }

    public void setWorkingDirectory(@NotNull String value) {
        workingDirectory = value;
    }

    @OptionTag("debug")
    public boolean isDebug() {
        return debug;
    }

    public void setDebug(boolean value) {
        debug = value;
    }

    @OptionTag("boundsCheck")
    public boolean isBoundsCheck() {
        return boundsCheck;
    }

    public void setBoundsCheck(boolean value) {
        boundsCheck = value;
    }

    @OptionTag("checkLeaks")
    public boolean isCheckLeaks() {
        return checkLeaks;
    }

    public void setCheckLeaks(boolean value) {
        checkLeaks = value;
    }

    @OptionTag("nilCheck")
    public boolean isNilCheck() {
        return nilCheck;
    }

    public void setNilCheck(boolean value) {
        nilCheck = value;
    }

    @OptionTag("warnings")
    public boolean isWarnings() {
        return warnings;
    }

    public void setWarnings(boolean value) {
        warnings = value;
    }

    @OptionTag("noGc")
    public boolean isNoGc() {
        return noGc;
    }

    public void setNoGc(boolean value) {
        noGc = value;
    }

    @OptionTag("noIcf")
    public boolean isNoIcf() {
        return noIcf;
    }

    public void setNoIcf(boolean value) {
        noIcf = value;
    }

    @Tag("heapSize")
    public @NotNull String getHeapSize() {
        return heapSize;
    }

    public void setHeapSize(@NotNull String value) {
        heapSize = value;
    }
}
