/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.icons.AllIcons;
import com.intellij.navigation.ChooseByNameContributor;
import com.intellij.navigation.ItemPresentation;
import com.intellij.navigation.NavigationItem;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.fileEditor.FileDocumentManager;
import com.intellij.openapi.fileEditor.FileEditorManager;
import com.intellij.openapi.project.Project;
import com.intellij.openapi.vfs.LocalFileSystem;
import com.intellij.openapi.vfs.VirtualFile;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.symbols.MortiseFileScan;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import com.mortise.idea.symbols.MortiseSymbolIndex;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.Icon;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

// 「转到符号」的本地兜底
//
// LSP 运行中不提供（交给语言服务器的工作区符号）；LSP 不在时给工程库单元、标准库与打开文档里的顶层类型/函数
// 只做导航，不参与补全或引用搜索
public class MortiseChooseByNameContributor implements ChooseByNameContributor {

    private final boolean typesOnly;

    public MortiseChooseByNameContributor() {
        this(false);
    }

    protected MortiseChooseByNameContributor(boolean typesOnly) {
        this.typesOnly = typesOnly;
    }

    @Override
    public String @NotNull [] getNames(@NotNull Project project, boolean includeNonProjectItems) {
        if (MortiseLspSupport.hasRunningClient(project)) return new String[0];
        Set<String> names = new LinkedHashSet<>();
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        addNames(names, snapshot.projectSymbols());
        addNames(names, snapshot.stdlibSymbols());
        for (MortiseSymbol symbol : openFileSymbols(project)) addName(names, symbol);
        return names.toArray(String[]::new);
    }

    @Override
    public NavigationItem @NotNull [] getItemsByName(@NotNull String name,
                                                     @NotNull String pattern,
                                                     @NotNull Project project,
                                                     boolean includeNonProjectItems) {
        if (MortiseLspSupport.hasRunningClient(project)) return new NavigationItem[0];
        List<NavigationItem> items = new ArrayList<>();
        Set<String> seen = new LinkedHashSet<>();
        MortiseSymbolIndex.Snapshot snapshot = MortiseSymbolIndex.getInstance(project).snapshot();
        addItems(items, seen, snapshot.projectSymbols(), name, project);
        addItems(items, seen, snapshot.stdlibSymbols(), name, project);
        for (MortiseSymbol symbol : openFileSymbols(project)) {
            if (!symbol.name().equals(name) || !navigable(symbol)) continue;
            String path = symbol.filePath();
            String key = path + "|" + symbol.line() + "|" + symbol.name();
            if (!seen.add(key)) continue;
            items.add(new NavigationItemImpl(project, symbol, path));
        }
        return items.toArray(new NavigationItem[0]);
    }

    private void addNames(@NotNull Set<String> names, @NotNull List<MortiseSymbol> symbols) {
        for (MortiseSymbol symbol : symbols) addName(names, symbol);
    }

    private void addName(@NotNull Set<String> names, @NotNull MortiseSymbol symbol) {
        if (navigable(symbol)) names.add(symbol.name());
    }

    private void addItems(@NotNull List<NavigationItem> items,
                                 @NotNull Set<String> seen,
                                 @NotNull List<MortiseSymbol> symbols,
                                 @NotNull String name,
                                 @NotNull Project project) {
        for (MortiseSymbol symbol : symbols) {
            if (!symbol.name().equals(name) || !navigable(symbol)) continue;
            String key = symbol.filePath() + "|" + symbol.line() + "|" + symbol.name();
            if (!seen.add(key)) continue;
            items.add(new NavigationItemImpl(project, symbol, symbol.filePath()));
        }
    }

    private boolean navigable(@NotNull MortiseSymbol symbol) {
        if (typesOnly) return symbol.isType();
        return symbol.kind() == MortiseSymbol.Kind.FUNCTION || symbol.isType();
    }

    private static @NotNull List<MortiseSymbol> openFileSymbols(@NotNull Project project) {
        List<MortiseSymbol> symbols = new ArrayList<>();
        for (VirtualFile file : FileEditorManager.getInstance(project).getOpenFiles()) {
            if (!file.isValid() || file.getFileType() != MortiseFileType.INSTANCE) continue;
            Document document = FileDocumentManager.getInstance().getDocument(file);
            if (document == null) continue;
            MortiseFileScan scan = MortiseSourceScanner.scan(document.getText(), file.getPath(),
                    MortiseSymbol.Origin.CURRENT_FILE);
            symbols.addAll(scan.declarations());
        }
        return symbols;
    }

    private record NavigationItemImpl(Project project, MortiseSymbol symbol, String path) implements NavigationItem {

        @Override
        public @NotNull String getName() {
            return symbol.name();
        }

        @Override
        public @Nullable ItemPresentation getPresentation() {
            return new ItemPresentation() {
                @Override
                public @Nullable String getPresentableText() {
                    return symbol.name();
                }

                @Override
                public @Nullable String getLocationString() {
                    return symbol.unitPath().isEmpty() ? path : symbol.unitPath();
                }

                @Override
                public @Nullable Icon getIcon(boolean unused) {
                    return switch (symbol.kind()) {
                        case CLASS, ABSTRACT_CLASS -> AllIcons.Nodes.Class;
                        case INTERFACE -> AllIcons.Nodes.Interface;
                        case ENUM -> AllIcons.Nodes.Enum;
                        case ANNOTATION -> AllIcons.Nodes.Annotationtype;
                        default -> AllIcons.Nodes.Function;
                    };
                }
            };
        }

        @Override
        public void navigate(boolean requestFocus) {
            if (path == null || path.isEmpty()) return;
            VirtualFile file;
            try {
                file = LocalFileSystem.getInstance().findFileByIoFile(Path.of(path).toFile());
            } catch (RuntimeException invalid) {
                return;
            }
            if (file == null || !file.isValid()) return;
            FileEditorManager.getInstance(project).openFile(file, true);
            Document document = FileDocumentManager.getInstance().getDocument(file);
            Editor editor = FileEditorManager.getInstance(project).getSelectedTextEditor();
            if (document == null || editor == null) return;
            int line = Math.max(0, Math.min(symbol.line() - 1, document.getLineCount() - 1));
            editor.getCaretModel().moveToOffset(document.getLineStartOffset(line));
            editor.getScrollingModel().scrollToCaret(com.intellij.openapi.editor.ScrollType.MAKE_VISIBLE);
        }

        @Override
        public boolean canNavigate() {
            return path != null && !path.isEmpty();
        }

        @Override
        public boolean canNavigateToSource() {
            return canNavigate();
        }
    }
}
