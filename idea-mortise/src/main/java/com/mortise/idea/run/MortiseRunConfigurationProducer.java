/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.actions.ConfigurationContext;
import com.intellij.execution.actions.LazyRunConfigurationProducer;
import com.intellij.execution.configurations.ConfigurationFactory;
import com.intellij.openapi.util.Ref;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import org.jetbrains.annotations.NotNull;

import java.nio.file.Path;

/**
 * 右键 / 运行按钮：当前打开的是 Mortise 文件就直接可运行
 *
 * 入口文件取当前编辑器里的文件；工作区相对路径便于配置随项目移动
 */
public final class MortiseRunConfigurationProducer extends LazyRunConfigurationProducer<MortiseRunConfiguration> {

    @Override
    public @NotNull ConfigurationFactory getConfigurationFactory() {
        return MortiseRunConfigurationType.factory();
    }

    @Override
    protected boolean setupConfigurationFromContext(@NotNull MortiseRunConfiguration configuration,
                                                    @NotNull ConfigurationContext context,
                                                    @NotNull Ref<PsiElement> sourceElement) {
        var location = context.getLocation();
        PsiElement element = location == null ? null : location.getPsiElement();
        if (element == null) return false;
        PsiFile file = element.getContainingFile();
        if (file == null || !isMortiseFile(file)) return false;
        String path = relativePath(configuration, file);
        if (path == null) return false;
        configuration.getOptions().setMainFile(path);
        configuration.setName(suggestName(path));
        return true;
    }

    @Override
    public boolean isConfigurationFromContext(@NotNull MortiseRunConfiguration configuration,
                                              @NotNull ConfigurationContext context) {
        var location = context.getLocation();
        PsiElement element = location == null ? null : location.getPsiElement();
        if (element == null) return false;
        PsiFile file = element.getContainingFile();
        if (file == null || !isMortiseFile(file)) return false;
        String path = relativePath(configuration, file);
        return path != null && path.equals(configuration.getOptions().getMainFile());
    }

    private static boolean isMortiseFile(@NotNull PsiFile file) {
        String name = file.getName();
        return name.endsWith(".mortise") || name.endsWith(".mor");
    }

    private static String relativePath(@NotNull MortiseRunConfiguration configuration, @NotNull PsiFile file) {
        var virtualFile = file.getVirtualFile();
        if (virtualFile == null) return null;
        Path absolute = Path.of(virtualFile.getPath());
        String basePath = configuration.getProject().getBasePath();
        if (basePath == null) return absolute.toString();
        Path base = Path.of(basePath);
        if (!absolute.startsWith(base)) return absolute.toString();
        return base.relativize(absolute).toString();
    }

    private static String suggestName(@NotNull String path) {
        String name = Path.of(path).getFileName().toString();
        int dot = name.lastIndexOf('.');
        return dot > 0 ? name.substring(0, dot) : name;
    }
}
