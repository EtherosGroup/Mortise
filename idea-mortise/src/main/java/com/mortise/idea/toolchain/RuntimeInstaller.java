/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.toolchain;

import com.intellij.ide.plugins.IdeaPluginDescriptor;
import com.intellij.ide.plugins.PluginManager;
import com.intellij.openapi.application.PathManager;
import com.intellij.openapi.diagnostic.Logger;
import com.intellij.openapi.extensions.PluginId;
import com.mortise.idea.MortisePlugin;
import org.jetbrains.annotations.NotNull;

import java.io.IOException;
import java.io.InputStream;
import java.io.UncheckedIOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;

/**
 * 随插件分发的 Node 运行时（LSP / MCP 服务器源码）
 *
 * 运行时负载打包在插件 jar 的 /mortise-runtime 下，Node 需要真实文件路径，
 * 首次使用时解包到系统缓存目录（按插件版本分目录，升级后重新解包）
 */
public final class RuntimeInstaller {

    private static final Logger LOG = Logger.getInstance(RuntimeInstaller.class);
    private static final String MANIFEST = "/mortise-runtime/manifest.txt";
    private static volatile Path installed;

    private RuntimeInstaller() {
    }

    /** 解包后的运行时目录（含 src/、cli/、package.json） */
    public static @NotNull Path runtimeDir() {
        Path cached = installed;
        if (cached != null && Files.isDirectory(cached)) return cached;
        synchronized (RuntimeInstaller.class) {
            if (installed != null && Files.isDirectory(installed)) return installed;
            installed = install();
            return installed;
        }
    }

    /** LSP 服务器入口 */
    public static @NotNull Path lspServerEntry() {
        return runtimeDir().resolve("src").resolve("lsp").resolve("server.js");
    }

    /** MCP 服务器入口 */
    public static @NotNull Path mcpServerEntry() {
        return runtimeDir().resolve("src").resolve("mcp").resolve("server.mjs");
    }

    /** 格式化 CLI 入口 */
    public static @NotNull Path formatEntry() {
        return runtimeDir().resolve("cli").resolve("format.mjs");
    }

    private static @NotNull Path install() {
        String version = pluginVersion();
        Path target = Paths.get(PathManager.getSystemPath(), "mortise-runtime", version);
        Path marker = target.resolve(".complete");
        if (Files.isRegularFile(marker)) return target;

        List<String> entries = readManifest();
        if (entries.isEmpty()) {
            throw new IllegalStateException("插件缺少 mortise-runtime/manifest.txt");
        }
        Path temp = target.resolveSibling(target.getFileName() + ".tmp-" + System.nanoTime());
        try {
            Files.createDirectories(temp);
            for (String entry : entries) {
                copyResource(entry, temp.resolve(entry));
            }
            Files.createDirectories(target.getParent());
            deleteRecursively(target);
            Files.move(temp, target, StandardCopyOption.ATOMIC_MOVE);
            Files.writeString(target.resolve(".complete"), "", StandardCharsets.UTF_8);
            LOG.info("解包 Node 运行时：" + target);
            return target;
        } catch (IOException e) {
            deleteRecursively(temp);
            throw new UncheckedIOException("解包 Node 运行时失败：" + target, e);
        }
    }

    private static @NotNull List<String> readManifest() {
        List<String> entries = new ArrayList<>();
        try (InputStream in = RuntimeInstaller.class.getResourceAsStream(MANIFEST)) {
            if (in == null) return entries;
            for (String line : new String(in.readAllBytes(), StandardCharsets.UTF_8).split("\n")) {
                String trimmed = line.trim();
                if (trimmed.isEmpty() || trimmed.startsWith("#")) continue;
                entries.add(trimmed);
            }
        } catch (IOException e) {
            LOG.warn("读取 mortise-runtime/manifest.txt 失败", e);
        }
        return entries;
    }

    private static void copyResource(@NotNull String entry, @NotNull Path destination) throws IOException {
        try (InputStream in = RuntimeInstaller.class.getResourceAsStream(MortisePlugin.RUNTIME_RESOURCE_ROOT + "/" + entry)) {
            if (in == null) throw new IOException("缺少运行时文件：" + entry);
            Files.createDirectories(destination.getParent());
            Files.copy(in, destination, StandardCopyOption.REPLACE_EXISTING);
        }
    }

    private static void deleteRecursively(@NotNull Path path) {
        if (!Files.exists(path)) return;
        try (var stream = Files.walk(path)) {
            stream.sorted(Comparator.reverseOrder()).forEach(p -> {
                try {
                    Files.deleteIfExists(p);
                } catch (IOException ignored) {
                    // 残留文件不影响下次解包
                }
            });
        } catch (IOException ignored) {
            // 同上
        }
    }

    private static @NotNull String pluginVersion() {
        IdeaPluginDescriptor descriptor = PluginManager.getPlugin(PluginId.getId(MortisePlugin.PLUGIN_ID));
        if (descriptor == null || descriptor.getVersion() == null || descriptor.getVersion().isBlank()) {
            return "dev";
        }
        return descriptor.getVersion();
    }
}
