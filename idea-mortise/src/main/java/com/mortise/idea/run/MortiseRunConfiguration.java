/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.ExecutionException;
import com.intellij.execution.Executor;
import com.intellij.execution.configurations.ConfigurationFactory;
import com.intellij.execution.configurations.LocatableConfigurationBase;
import com.intellij.execution.configurations.RunConfiguration;
import com.intellij.execution.configurations.RunProfileState;
import com.intellij.execution.configurations.RuntimeConfigurationError;
import com.intellij.execution.configurations.RuntimeConfigurationException;
import com.intellij.execution.runners.ExecutionEnvironment;
import com.intellij.openapi.options.SettingsEditor;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.util.InvalidDataException;
import com.intellij.openapi.util.JDOMExternalizerUtil;
import com.intellij.openapi.util.WriteExternalException;
import org.jdom.Element;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * Mortise 运行配置：编译成 ELF 后执行
 *
 * 编译与执行两步合一 —— 用户在 Run 里点一次就能跑，不需要手动 build 再运行
 */
public final class MortiseRunConfiguration extends LocatableConfigurationBase<MortiseRunConfigurationOptions> {

    private static final String TAG = "MortiseRunConfiguration";

    MortiseRunConfiguration(@NotNull Project project, @NotNull ConfigurationFactory factory, @Nullable String name) {
        super(project, factory, name);
    }

    @Override
    protected @NotNull Class<? extends MortiseRunConfigurationOptions> getDefaultOptionsClass() {
        return MortiseRunConfigurationOptions.class;
    }

    @Override
    protected @NotNull MortiseRunConfigurationOptions getOptions() {
        return (MortiseRunConfigurationOptions) super.getOptions();
    }

    @Override
    public @NotNull SettingsEditor<? extends RunConfiguration> getConfigurationEditor() {
        return new MortiseRunConfigurationEditor(getProject());
    }

    @Override
    public void checkConfiguration() throws RuntimeConfigurationException {
        String mainFile = getOptions().getMainFile();
        if (mainFile.isBlank()) {
            throw new RuntimeConfigurationError("未指定入口文件：在运行配置里选一个 .mortise / .mor 文件");
        }
        Path path = resolveMainFile(mainFile);
        if (path == null || !Files.isRegularFile(path)) {
            throw new RuntimeConfigurationError("入口文件不存在：" + mainFile);
        }
        if (com.mortise.idea.toolchain.Toolchain.compilerPath(getProject()) == null) {
            throw new RuntimeConfigurationError("找不到 mortisec：设置 → 工具 → Mortise → 编译器路径");
        }
    }

    @Override
    public @Nullable RunProfileState getState(@NotNull Executor executor,
                                              @NotNull ExecutionEnvironment environment) throws ExecutionException {
        return new MortiseRunProfileState(environment, this);
    }

    @Override
    public void readExternal(@NotNull Element element) throws InvalidDataException {
        super.readExternal(element);
        MortiseRunConfigurationOptions options = getOptions();
        options.setMainFile(JDOMExternalizerUtil.readField(element, "mainFile", ""));
        options.setProgramArgs(JDOMExternalizerUtil.readField(element, "programArgs", ""));
        options.setWorkingDirectory(JDOMExternalizerUtil.readField(element, "workingDirectory", ""));
        options.setHeapSize(JDOMExternalizerUtil.readField(element, "heapSize", ""));
        options.setDebug("true".equals(JDOMExternalizerUtil.readField(element, "debug", "false")));
        options.setBoundsCheck("true".equals(JDOMExternalizerUtil.readField(element, "boundsCheck", "false")));
        options.setCheckLeaks("true".equals(JDOMExternalizerUtil.readField(element, "checkLeaks", "false")));
        options.setNilCheck("true".equals(JDOMExternalizerUtil.readField(element, "nilCheck", "false")));
        options.setWarnings("true".equals(JDOMExternalizerUtil.readField(element, "warnings", "false")));
        options.setNoGc("true".equals(JDOMExternalizerUtil.readField(element, "noGc", "false")));
        options.setNoIcf("true".equals(JDOMExternalizerUtil.readField(element, "noIcf", "false")));
    }

    @Override
    public void writeExternal(@NotNull Element element) throws WriteExternalException {
        super.writeExternal(element);
        MortiseRunConfigurationOptions options = getOptions();
        JDOMExternalizerUtil.writeField(element, "mainFile", options.getMainFile());
        JDOMExternalizerUtil.writeField(element, "programArgs", options.getProgramArgs());
        JDOMExternalizerUtil.writeField(element, "workingDirectory", options.getWorkingDirectory());
        JDOMExternalizerUtil.writeField(element, "heapSize", options.getHeapSize());
        JDOMExternalizerUtil.writeField(element, "debug", String.valueOf(options.isDebug()));
        JDOMExternalizerUtil.writeField(element, "boundsCheck", String.valueOf(options.isBoundsCheck()));
        JDOMExternalizerUtil.writeField(element, "checkLeaks", String.valueOf(options.isCheckLeaks()));
        JDOMExternalizerUtil.writeField(element, "nilCheck", String.valueOf(options.isNilCheck()));
        JDOMExternalizerUtil.writeField(element, "warnings", String.valueOf(options.isWarnings()));
        JDOMExternalizerUtil.writeField(element, "noGc", String.valueOf(options.isNoGc()));
        JDOMExternalizerUtil.writeField(element, "noIcf", String.valueOf(options.isNoIcf()));
    }

    /** 入口文件绝对路径；配置里存的是工作区相对路径时按项目根解析 */
    public @Nullable Path resolveMainFile(@NotNull String mainFile) {
        Path path = Path.of(mainFile);
        if (path.isAbsolute()) return path;
        String basePath = getProject().getBasePath();
        if (basePath == null) return null;
        return Path.of(basePath).resolve(path).normalize();
    }

    /** 编译参数（不含输出路径与输入文件） */
    public @NotNull List<String> compilerArguments() {
        MortiseRunConfigurationOptions options = getOptions();
        List<String> args = new ArrayList<>();
        args.add("--elf");
        if (options.isDebug()) args.add("-g");
        if (options.isNoGc()) args.add("--no-gc");
        if (options.isNoIcf()) args.add("--no-icf");
        if (options.isBoundsCheck()) args.add("--bounds-check");
        if (options.isCheckLeaks()) args.add("--check-leaks");
        if (options.isNilCheck()) args.add("--nil-check");
        if (options.isWarnings()) args.add("--warnings");
        String heapSize = options.getHeapSize();
        if (!heapSize.isBlank()) {
            args.add("--heap-size");
            args.add(heapSize.trim());
        }
        return args;
    }

    /** 程序参数：按空白切分，支持单双引号包裹带空格的参数 */
    public @NotNull List<String> programArguments() {
        return splitArguments(getOptions().getProgramArgs());
    }

    static @NotNull List<String> splitArguments(@NotNull String text) {
        List<String> result = new ArrayList<>();
        StringBuilder current = new StringBuilder();
        char quote = 0;
        for (int index = 0; index < text.length(); index++) {
            char ch = text.charAt(index);
            if (quote != 0) {
                if (ch == quote) {
                    quote = 0;
                } else {
                    current.append(ch);
                }
                continue;
            }
            if (ch == '"' || ch == '\'') {
                quote = ch;
                continue;
            }
            if (Character.isWhitespace(ch)) {
                if (current.length() > 0) {
                    result.add(current.toString());
                    current.setLength(0);
                }
                continue;
            }
            current.append(ch);
        }
        if (current.length() > 0) result.add(current.toString());
        return result;
    }

    @Override
    public String suggestedName() {
        String mainFile = getOptions().getMainFile();
        if (mainFile.isBlank()) return "Mortise";
        String name = Path.of(mainFile).getFileName().toString();
        int dot = name.lastIndexOf('.');
        return dot > 0 ? name.substring(0, dot) : name;
    }
}
