/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.openapi.vfs.VirtualFile;
import com.mortise.idea.MortisePlugin;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.nio.file.Path;
import java.util.Locale;

// Mortise 源文件判定：扩展名与 MortisePlugin.EXTENSIONS 对齐
public final class MortiseFiles {

    private MortiseFiles() {
    }

    public static boolean isMortiseFile(@Nullable VirtualFile file) {
        if (file == null || file.isDirectory()) return false;
        return isMortiseName(file.getName());
    }

    public static boolean isMortisePath(@Nullable Path path) {
        if (path == null) return false;
        Path name = path.getFileName();
        return name != null && isMortiseName(name.toString());
    }

    public static boolean isMortiseName(@NotNull String name) {
        int dot = name.lastIndexOf('.');
        if (dot < 0 || dot + 1 >= name.length()) return false;
        String extension = name.substring(dot + 1).toLowerCase(Locale.ROOT);
        for (String candidate : MortisePlugin.EXTENSIONS) {
            if (candidate.equalsIgnoreCase(extension)) return true;
        }
        return false;
    }
}
