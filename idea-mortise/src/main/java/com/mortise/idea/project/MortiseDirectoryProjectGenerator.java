/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.project;

import com.intellij.facet.ui.ValidationResult;
import com.intellij.openapi.module.Module;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.roots.ModuleRootModificationUtil;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.platform.DirectoryProjectGeneratorBase;
import com.mortise.idea.MortiseIcons;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.Icon;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

// 平台「新建工程」向导里的 Mortise 项目类型
//
// 只生成 src/main.mortise 骨架；模块内容根由向导创建，这里再确保包含项目目录
public final class MortiseDirectoryProjectGenerator extends DirectoryProjectGeneratorBase<Object> {

    @Override
    public @NotNull String getName() {
        return "Mortise";
    }

    @Override
    public @Nullable String getDescription() {
        return "生成 src/main.mortise 骨架（package / stdio import / main）";
    }

    @Override
    public @NotNull Icon getLogo() {
        return MortiseIcons.FILE;
    }

    @Override
    public void generateProject(@NotNull Project project, @NotNull VirtualFile baseDir,
                                Object settings, @Nullable Module module) {
        Path directory = Path.of(baseDir.getPath());
        Path main = directory.resolve("src").resolve("main.mortise");
        if (!Files.exists(main)) {
            try {
                MortiseProjectCreator.create(directory);
            } catch (IOException e) {
                com.intellij.openapi.diagnostic.Logger.getInstance(getClass())
                        .error("创建 Mortise 项目失败：" + directory, e);
            }
        }
        baseDir.refresh(false, true);
        if (module != null) ModuleRootModificationUtil.addContentRoot(module, baseDir);
    }

    @Override
    public @NotNull ValidationResult validate(@NotNull String baseDirPath) {
        Path path;
        try {
            path = Path.of(baseDirPath);
        } catch (RuntimeException invalid) {
            return new ValidationResult("路径不合法：" + baseDirPath);
        }
        if (Files.exists(path) && !Files.isDirectory(path)) {
            return new ValidationResult("目标不是目录：" + baseDirPath);
        }
        return ValidationResult.OK;
    }
}
