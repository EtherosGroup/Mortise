/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.ExecutionException;
import com.intellij.execution.configurations.CommandLineState;
import com.intellij.execution.configurations.GeneralCommandLine;
import com.intellij.execution.process.KillableColoredProcessHandler;
import com.intellij.execution.process.ProcessHandler;
import com.intellij.execution.process.ProcessTerminatedListener;
import com.intellij.execution.runners.ExecutionEnvironment;
import com.intellij.openapi.progress.ProgressIndicator;
import com.intellij.openapi.progress.ProgressManager;
import com.intellij.openapi.progress.Task;
import com.mortise.idea.MortiseNotifications;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.CompilerRunner;
import com.mortise.idea.toolchain.Toolchain;
import org.jetbrains.annotations.NotNull;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * 运行状态：先用 mortisec 编成 ELF，再启动产物
 *
 * 编译在后台任务里跑（带进度条与可取消），失败时把编译器输出原样报到控制台
 */
final class MortiseRunProfileState extends CommandLineState {

    private final MortiseRunConfiguration configuration;

    MortiseRunProfileState(@NotNull ExecutionEnvironment environment,
                           @NotNull MortiseRunConfiguration configuration) {
        super(environment);
        this.configuration = configuration;
    }

    @Override
    protected @NotNull ProcessHandler startProcess() throws ExecutionException {
        Path mainFile = configuration.resolveMainFile(configuration.getOptions().getMainFile());
        if (mainFile == null || !Files.isRegularFile(mainFile)) {
            throw new ExecutionException("入口文件不存在：" + configuration.getOptions().getMainFile());
        }
        Path compiler = Toolchain.compilerPath(configuration.getProject());
        if (compiler == null) {
            throw new ExecutionException("找不到 mortisec：设置 → 工具 → Mortise → 编译器路径");
        }

        Path outputDirectory = outputDirectory(mainFile);
        String stem = mainFile.getFileName().toString().replaceFirst("\\.[^.]+$", "");
        Path elf = outputDirectory.resolve(stem + ".elf");
        try {
            Files.createDirectories(outputDirectory);
        } catch (Exception e) {
            throw new ExecutionException("无法创建产物目录：" + outputDirectory, e);
        }

        CompilerRunner.Result result = compile(compiler, mainFile, elf);
        if (!result.succeeded()) {
            throw new ExecutionException(compilerFailureMessage(result, mainFile));
        }
        if (!Files.isRegularFile(elf)) {
            throw new ExecutionException("编译器没有产出可执行文件：" + elf);
        }
        try {
            elf.toFile().setExecutable(true, false);
        } catch (Exception ignored) {
            // 可执行位设置失败时由运行阶段报错
        }

        List<String> command = new ArrayList<>();
        command.add(elf.toString());
        command.addAll(configuration.programArguments());
        GeneralCommandLine commandLine = new GeneralCommandLine(command);
        commandLine.setCharset(StandardCharsets.UTF_8);
        Path workingDirectory = workingDirectory(mainFile, outputDirectory);
        commandLine.withWorkingDirectory(workingDirectory);

        KillableColoredProcessHandler handler = new KillableColoredProcessHandler(commandLine);
        ProcessTerminatedListener.attach(handler);
        return handler;
    }

    /**
     * 产物目录
     *
     * 默认放 IDE 系统目录下的 mortise-run/<路径哈希>，不污染用户源码树；
     * 运行配置里显式指定工作目录时才落到该目录下的 .mortise-run
     */
    private Path outputDirectory(@NotNull Path mainFile) {
        String configured = configuration.getOptions().getWorkingDirectory();
        if (!configured.isBlank()) {
            return resolveWorkingDirectory(configured).resolve(".mortise-run");
        }
        String key = Integer.toHexString(mainFile.toAbsolutePath().toString().hashCode());
        return Path.of(com.intellij.openapi.application.PathManager.getSystemPath())
                .resolve("mortise-run")
                .resolve(key);
    }

    private @NotNull Path resolveWorkingDirectory(@NotNull String configured) {
        Path path = Path.of(configured);
        if (path.isAbsolute()) return path.normalize();
        String basePath = configuration.getProject().getBasePath();
        if (basePath == null) return path.toAbsolutePath().normalize();
        return Path.of(basePath).resolve(path).normalize();
    }

    private Path workingDirectory(@NotNull Path mainFile, @NotNull Path fallback) {
        String configured = configuration.getOptions().getWorkingDirectory();
        if (!configured.isBlank()) return resolveWorkingDirectory(configured);
        Path parent = mainFile.getParent();
        return parent == null ? fallback : parent;
    }

    /** 后台编译；进度条可取消，取消时抛 ProcessCanceledException 由平台处理 */
    private CompilerRunner.Result compile(@NotNull Path compiler,
                                          @NotNull Path mainFile,
                                          @NotNull Path elf) throws ExecutionException {
        CompilerRunner.Result[] holder = new CompilerRunner.Result[1];
        ExecutionException[] failure = new ExecutionException[1];
        ProgressManager.getInstance().run(new Task.Modal(configuration.getProject(), "编译 Mortise 程序", true) {
            @Override
            public void run(@NotNull ProgressIndicator indicator) {
                indicator.setIndeterminate(true);
                indicator.setText("mortisec " + mainFile.getFileName());
                try {
                    List<String> args = new ArrayList<>(configuration.compilerArguments());
                    args.add("-o");
                    args.add(elf.toString());
                    holder[0] = CompilerRunner.run(configuration.getProject(), mainFile, args,
                            CompilerRunner.DEFAULT_TIMEOUT_MS);
                } catch (CompilerRunner.MissingCompilerException e) {
                    failure[0] = new ExecutionException(e.getMessage());
                } catch (Exception e) {
                    failure[0] = new ExecutionException("编译失败：" + e.getMessage(), e);
                }
            }
        });
        if (failure[0] != null) throw failure[0];
        if (holder[0] == null) throw new ExecutionException("编译没有返回结果");
        return holder[0];
    }

    private static @NotNull String compilerFailureMessage(@NotNull CompilerRunner.Result result,
                                                          @NotNull Path mainFile) {
        StringBuilder text = new StringBuilder();
        text.append("编译失败：").append(mainFile.getFileName()).append('\n');
        if (!result.stderr().isBlank()) text.append(result.stderr().strip()).append('\n');
        if (!result.stdout().isBlank()) text.append(result.stdout().strip());
        if (text.charAt(text.length() - 1) != '\n') text.append('\n');
        return text.toString();
    }

    /** 编译前把 stdlib 与额外参数带上（与 CompilerRunner 的默认行为一致） */
    static @NotNull List<String> withStdlib(@NotNull List<String> args, @NotNull Path stdlib) {
        List<String> extended = new ArrayList<>(args);
        extended.add("--stdlib");
        extended.add(stdlib.toString());
        extraArgs().forEach(extended::add);
        return extended;
    }

    private static @NotNull List<String> extraArgs() {
        return MortiseSettings.getInstance().extraArgs();
    }

    /** 编译失败提示也走通知，控制台之外再给一条可见反馈 */
    void reportFailure(@NotNull String message) {
        MortiseNotifications.error(configuration.getProject(), "Mortise 运行失败", message);
    }
}
