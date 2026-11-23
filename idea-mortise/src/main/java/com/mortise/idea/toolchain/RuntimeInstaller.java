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
        List<String> entries = readManifest();
        if (entries.isEmpty()) {
            throw new IllegalStateException("插件缺少 mortise-runtime/manifest.txt");
        }
        /* 缓存目录名 = 版本 + **负载内容指纹**
         *
         * 只用版本号是不够的：开发期版本号常年不变（0.1.0），而运行时源码一直在改 ⇒
         * 缓存里的 `.complete` 让新代码**永远不会被解压**，IDEA 一直跑旧 LSP/MCP
         * （实测：部署的 `server.js` 是两天前的副本，之后所有修复对它无效）
         * 指纹覆盖每个负载文件的**字节内容**，内容一变就换目录名，自然重新解包 */
        String stamp = contentStamp(entries);
        Path base = Paths.get(PathManager.getSystemPath(), "mortise-runtime");
        Path target = base.resolve(version + "-" + stamp);
        Path marker = target.resolve(".complete");
        if (Files.isRegularFile(marker)) {
            try {
                if (stamp.equals(Files.readString(marker, StandardCharsets.UTF_8).trim())) return target;
            } catch (IOException ignored) {
                // 读不到标记 → 当作不完整，重新解包
            }
        }

        Path temp = target.resolveSibling(target.getFileName() + ".tmp-" + System.nanoTime());
        try {
            Files.createDirectories(temp);
            for (String entry : entries) {
                copyResource(entry, temp.resolve(entry));
            }
            Files.createDirectories(base);
            deleteRecursively(target);
            Files.move(temp, target, StandardCopyOption.ATOMIC_MOVE);
            Files.writeString(target.resolve(".complete"), stamp, StandardCharsets.UTF_8);
            cleanupStaleVersions(base, version, target);
            LOG.info("解包 Node 运行时：" + target);
            return target;
        } catch (IOException e) {
            deleteRecursively(temp);
            throw new UncheckedIOException("解包 Node 运行时失败：" + target, e);
        }
    }

    /* 负载内容指纹：manifest 里每个文件的**名字 + 字节**一起算 SHA-256，取前 12 个十六进制位
     * 只要任一运行时文件变化，指纹就变 → 换缓存目录 → 重新解包 */
    private static @NotNull String contentStamp(@NotNull List<String> entries) {
        try {
            java.security.MessageDigest md = java.security.MessageDigest.getInstance("SHA-256");
            for (String entry : entries) {
                md.update(entry.getBytes(StandardCharsets.UTF_8));
                try (InputStream in = RuntimeInstaller.class.getResourceAsStream(MortisePlugin.RUNTIME_RESOURCE_ROOT + "/" + entry)) {
                    if (in == null) { md.update((byte) 0x1F); continue; }   /* 缺文件也参与指纹 */
                    byte[] buf = new byte[8192];
                    int n;
                    while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
                }
            }
            byte[] digest = md.digest();
            StringBuilder sb = new StringBuilder(12);
            for (int i = 0; i < 6 && i < digest.length; i++) sb.append(String.format("%02x", digest[i]));
            return sb.toString();
        } catch (Exception e) {
            /* 取不到摘要（算法不可用）时退回「不指纹」：仍按版本号缓存，行为与旧版一致 */
            LOG.warn("计算运行时指纹失败，回退到按版本缓存", e);
            return "nostamp";
        }
    }

    /* 清理同一版本号下的旧指纹目录（内容已变，留着只会占空间） */
    private static void cleanupStaleVersions(@NotNull Path base, @NotNull String version, @NotNull Path keep) {
        try (var stream = Files.list(base)) {
            stream.filter(Files::isDirectory)
                  .filter(p -> {
                      String name = p.getFileName().toString();
                      return name.startsWith(version + "-") && !p.equals(keep);
                  })
                  .forEach(RuntimeInstaller::deleteRecursively);
        } catch (IOException ignored) {
            // 清理失败不影响使用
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
