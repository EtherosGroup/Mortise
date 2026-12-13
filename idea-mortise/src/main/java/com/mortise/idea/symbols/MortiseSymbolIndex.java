/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.openapi.Disposable;
import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.components.Service;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.fileEditor.FileDocumentManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.roots.ContentIterator;
import com.intellij.openapi.roots.ProjectFileIndex;
import com.intellij.openapi.util.Disposer;
import com.intellij.openapi.vfs.LocalFileSystem;
import com.intellij.openapi.vfs.VfsUtilCore;
import com.intellij.openapi.vfs.VirtualFile;
import com.intellij.openapi.vfs.VirtualFileManager;
import com.intellij.openapi.vfs.newvfs.BulkFileListener;
import com.intellij.openapi.vfs.newvfs.events.VFileEvent;
import com.intellij.psi.util.PsiModificationTracker;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.toolchain.MortiseFiles;
import com.mortise.idea.toolchain.Toolchain;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.stream.Stream;

// 工程与标准库的符号索引（按工程缓存）
//
// 目标：输入 Ma 时给出标准库的 Map、工程内其它库单元的类型与函数
// 索引在键入过程中被反复查询：
// - 文件文本优先取打开着的文档（未保存的编辑可见），无文档时读 VFS
// - 每个文件按修改戳缓存扫描结果，只重扫变了的文件
// - 重新扫描前用 PsiModificationTracker 判断有无必要
// - 文件数与体积都有上限，超大工程退化为前 N 个文件
//
// 不用 FileBasedIndex：Mortise 没有 stub 与稳定的文件类型索引需求，
// 自建内存缓存直接复用词法扫描器（MortiseSourceScanner），
// 也避开自定义索引在 dumb mode / 未索引工程里的兼容问题
@Service(Service.Level.PROJECT)
public final class MortiseSymbolIndex implements Disposable {

    // 工程内最多收录的文件数
    private static final int MAX_PROJECT_FILES = 3000;
    // 标准库最多收录的文件数（本仓库 40 左右）
    private static final int MAX_STDLIB_FILES = 800;
    // 单个文件上限，超过不扫
    private static final long MAX_FILE_BYTES = 2L * 1024 * 1024;
    // 标准库目录递归深度：分层标准库最深是 util/concurrent/，给到 8 层
    private static final int MAX_STDLIB_DEPTH = 8;
    // stdlibStamp 的「文件不可读」哨兵：不能用负数，打开文档的戳取反后也是负数
    private static final long STAMP_MISSING = Long.MIN_VALUE;

    private final Project project;
    private final Disposable disposable = Disposer.newDisposable();
    private final MortiseSettings.Listener settingsListener = this::invalidate;
    // 文件路径到上次扫描结果（键带来源前缀）
    private final Map<String, CachedFile> cache = new HashMap<>();
    private volatile Snapshot current;
    private volatile boolean dirty = true;
    private long currentStamp = Long.MIN_VALUE;
    private String stdlibPath = "";

    public MortiseSymbolIndex(@NotNull Project project) {
        this.project = project;
        Disposer.register(project, disposable);
        // 文件增删改后让索引失效，仅关心 Mortise 源文件
        ApplicationManager.getApplication().getMessageBus().connect(disposable)
                .subscribe(VirtualFileManager.VFS_CHANGES, new BulkFileListener() {
                    @Override
                    public void after(@NotNull List<? extends VFileEvent> events) {
                        for (VFileEvent event : events) {
                            VirtualFile file = event.getFile();
                            if (file != null && MortiseFiles.isMortiseFile(file)) {
                                dirty = true;
                                return;
                            }
                        }
                    }
                });
        // 标准库与编译器路径变了，索引必须重扫
        MortiseSettings.getInstance().addListener(settingsListener);
    }

    public static @NotNull MortiseSymbolIndex getInstance(@NotNull Project project) {
        return project.getService(MortiseSymbolIndex.class);
    }

    /** 当前快照，必要时重建 */
    public @NotNull Snapshot snapshot() {
        ApplicationManager.getApplication().assertReadAccessAllowed();
        long stamp = PsiModificationTracker.getInstance(project).getModificationCount();
        Snapshot cached = current;
        if (!dirty && cached != null && stamp == currentStamp) return cached;
        synchronized (this) {
            if (project.isDisposed()) return new Snapshot(List.of(), List.of());
            long fresh = PsiModificationTracker.getInstance(project).getModificationCount();
            if (!dirty && current != null && fresh == currentStamp) return current;
            Path stdlib = Toolchain.stdlibDir(project);
            // VFS 路径统一用 / 分隔（Windows 上也如此），按 Path.toString() 比较会漏
            stdlibPath = stdlib == null ? "" : stdlib.toString().replace('\\', '/');
            Map<String, CachedFile> next = new HashMap<>();
            List<MortiseSymbol> projectSymbols = scanProject(next);
            List<MortiseSymbol> stdlibSymbols = scanStdlib(next, stdlib);
            cache.clear();
            cache.putAll(next);
            Snapshot snapshot = new Snapshot(projectSymbols, stdlibSymbols);
            current = snapshot;
            currentStamp = fresh;
            dirty = false;
            return snapshot;
        }
    }

    // ---------- 工程文件 ----------

    private List<MortiseSymbol> scanProject(Map<String, CachedFile> next) {
        List<VirtualFile> files = new ArrayList<>();
        ProjectFileIndex fileIndex = ProjectFileIndex.getInstance(project);
        fileIndex.iterateContent((ContentIterator) file -> {
            if (files.size() >= MAX_PROJECT_FILES) return false;
            if (file.isDirectory() || !MortiseFiles.isMortiseFile(file)) return true;
            if (!file.isValid() || file.getLength() <= 0 || file.getLength() > MAX_FILE_BYTES) return true;
            // 标准库单独扫：工程里嵌套着一份标准库（本仓库布局）时不重复收录
            if (!stdlibPath.isEmpty() && file.getPath().startsWith(stdlibPath)) return true;
            files.add(file);
            return true;
        });
        List<MortiseSymbol> symbols = new ArrayList<>();
        for (VirtualFile file : files) {
            String key = "p:" + file.getPath();
            long stamp = stampOf(file);
            CachedFile cached = cache.get(key);
            MortiseFileScan scan;
            if (cached != null && cached.stamp() == stamp) {
                scan = cached.scan();
            } else {
                String text = textOf(file);
                if (text == null) continue;
                scan = MortiseSourceScanner.scan(text, file.getPath(), MortiseSymbol.Origin.PROJECT);
            }
            next.put(key, new CachedFile(stamp, scan));
            addImportable(symbols, scan);
        }
        return symbols;
    }

    // ---------- 标准库 ----------

    private List<MortiseSymbol> scanStdlib(Map<String, CachedFile> next, @Nullable Path stdlibRoot) {
        if (stdlibRoot == null) return List.of();
        List<Path> files = new ArrayList<>();
        try (Stream<Path> stream = Files.walk(stdlibRoot, MAX_STDLIB_DEPTH)) {
            Iterator<Path> iterator = stream.iterator();
            while (iterator.hasNext() && files.size() < MAX_STDLIB_FILES) {
                Path path;
                try {
                    path = iterator.next();
                } catch (RuntimeException stop) {
                    break;
                }
                try {
                    if (!Files.isRegularFile(path) || isHidden(path)) continue;
                    String name = path.getFileName().toString();
                    if (!name.endsWith(".mortise") && !name.endsWith(".mor")) continue;
                    if (Files.size(path) > MAX_FILE_BYTES) continue;
                    files.add(path);
                } catch (IOException ignored) {
                    // 读不到的条目直接跳过
                }
            }
        } catch (IOException ignored) {
            return List.of();
        }
        Collections.sort(files);
        List<MortiseSymbol> symbols = new ArrayList<>();
        for (Path path : files) {
            String key = "s:" + path;
            long stamp = stdlibStamp(path);
            if (stamp == STAMP_MISSING) continue;
            CachedFile cached = cache.get(key);
            MortiseFileScan scan;
            if (cached != null && cached.stamp() == stamp) {
                scan = cached.scan();
            } else {
                String text = stdlibText(path);
                if (text == null) continue;
                scan = MortiseSourceScanner.scan(text, path.toString(), MortiseSymbol.Origin.STDLIB);
            }
            next.put(key, new CachedFile(stamp, scan));
            addImportable(symbols, scan);
        }
        return symbols;
    }

    // ---------- 文件文本与戳 ----------

    private static long stampOf(@NotNull VirtualFile file) {
        Document document = FileDocumentManager.getInstance().getDocument(file);
        return document != null ? document.getModificationStamp() : file.getModificationStamp();
    }

    private static long stdlibStamp(@NotNull Path path) {
        // 打开着的文档用文档修改戳（未保存编辑也算变更），无文档时用磁盘 mtime + size
        // 两个域用符号区分：文档戳取反（磁盘戳恒正）
        VirtualFile file = LocalFileSystem.getInstance().findFileByIoFile(path.toFile());
        if (file != null) {
            Document document = FileDocumentManager.getInstance().getDocument(file);
            if (document != null) return ~document.getModificationStamp();
        }
        try {
            return Files.getLastModifiedTime(path).toMillis() * 31L + Files.size(path);
        } catch (IOException missing) {
            return STAMP_MISSING;
        }
    }

    private static @Nullable String textOf(@NotNull VirtualFile file) {
        Document document = FileDocumentManager.getInstance().getDocument(file);
        if (document != null) return document.getText();
        try {
            return VfsUtilCore.loadText(file);
        } catch (IOException unreadable) {
            return null;
        }
    }

    private static @Nullable String stdlibText(@NotNull Path path) {
        // 标准库可能就在当前工程里（本仓库布局）：打开着的文档优先，未保存的改动可见
        VirtualFile file = LocalFileSystem.getInstance().findFileByIoFile(path.toFile());
        if (file != null) {
            String text = textOf(file);
            if (text != null) return text;
        }
        try {
            return Files.readString(path, StandardCharsets.UTF_8);
        } catch (IOException unreadable) {
            return null;
        }
    }

    private static boolean isHidden(@NotNull Path path) {
        for (Path element : path) {
            String name = element.toString();
            if (!name.isEmpty() && name.charAt(0) == '.') return true;
        }
        return false;
    }

    private static void addImportable(@NotNull List<MortiseSymbol> out, @NotNull MortiseFileScan scan) {
        for (MortiseSymbol symbol : scan.declarations()) {
            if (symbol.importable()) out.add(symbol);
        }
    }

    private void invalidate() {
        dirty = true;
    }

    @Override
    public void dispose() {
        /* 插件被动态卸载时设置服务可能已随类加载器一起不可用；卸载过程中不要再拉起来 */
        try {
            MortiseSettings settings = MortiseSettings.getInstance();
            if (settings != null) settings.removeListener(settingsListener);
        } catch (RuntimeException ignored) {
            // 类加载器正在卸载
        }
    }

    /** 上次扫描的符号表（工程与标准库，都只含可 import 的顶层声明） */
    public record Snapshot(@NotNull List<MortiseSymbol> projectSymbols,
                           @NotNull List<MortiseSymbol> stdlibSymbols) {
        public Snapshot {
            projectSymbols = List.copyOf(projectSymbols);
            stdlibSymbols = List.copyOf(stdlibSymbols);
        }
    }

    private record CachedFile(long stamp, @NotNull MortiseFileScan scan) {
    }
}