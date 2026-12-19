/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.icons.AllIcons;
import com.intellij.ide.structureView.StructureViewBuilder;
import com.intellij.ide.structureView.StructureViewTreeElement;
import com.intellij.ide.structureView.TreeBasedStructureViewBuilder;
import com.intellij.ide.structureView.StructureViewModel;
import com.intellij.ide.structureView.StructureViewModelBase;
import com.intellij.ide.util.treeView.smartTree.TreeElement;
import com.intellij.lang.Language;
import com.intellij.lang.LanguageStructureViewBuilder;
import com.intellij.lang.PsiStructureViewFactory;
import com.intellij.navigation.ItemPresentation;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.fileEditor.FileDocumentManager;
import com.intellij.openapi.fileEditor.FileEditorManager;
import com.intellij.openapi.project.Project;
import com.intellij.psi.PsiFile;
import com.mortise.idea.MortiseIcons;
import com.mortise.idea.lsp.MortiseLspSupport;
import com.mortise.idea.symbols.MortiseFileScan;
import com.mortise.idea.symbols.MortiseSourceScanner;
import com.mortise.idea.symbols.MortiseSymbol;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.Icon;
import java.util.ArrayList;
import java.util.List;

// 结构视图（大纲 / 面包屑）
//
// LSP 运行中直接委托给平台注册的 LSP structure view factory（language = ANY）
// LSP 不在时用词法扫描出的声明，避免本地语言没有结构视图
public final class MortiseStructureViewFactory implements PsiStructureViewFactory {

    @Override
    public @Nullable StructureViewBuilder getStructureViewBuilder(@NotNull PsiFile psiFile) {
        if (psiFile.getFileType() != MortiseFileType.INSTANCE) return null;
        if (MortiseLspSupport.hasRunningClient(psiFile.getProject())) {
            PsiStructureViewFactory any = LanguageStructureViewBuilder.INSTANCE.forLanguage(Language.ANY);
            StructureViewBuilder lsp = any == null ? null : any.getStructureViewBuilder(psiFile);
            if (lsp != null) return lsp;
        }
        return new Builder(psiFile);
    }

    private static final class Builder extends TreeBasedStructureViewBuilder {
        private final PsiFile file;

        private Builder(@NotNull PsiFile file) {
            this.file = file;
        }

        @Override
        public @NotNull StructureViewModel createStructureViewModel(@Nullable Editor editor) {
            MortiseFileScan scan = scan(file);
            return new StructureViewModelBase(file, editor, new Node(file, null, children(file, scan), null));
        }
    }

    private static final class Node implements StructureViewTreeElement {
        private final PsiFile file;
        private final MortiseSymbol symbol;
        private final List<Node> children;
        private final Node parent;

        private Node(@NotNull PsiFile file,
                     @Nullable MortiseSymbol symbol,
                     @NotNull List<Node> children,
                     @Nullable Node parent) {
            this.file = file;
            this.symbol = symbol;
            this.children = children;
            this.parent = parent;
        }

        @Override
        public Object getValue() {
            return symbol == null ? file : symbol;
        }

        @Override
        public @NotNull ItemPresentation getPresentation() {
            return new ItemPresentation() {
                @Override
                public @Nullable String getPresentableText() {
                    return symbol == null ? file.getName() : symbol.name();
                }

                @Override
                public @Nullable String getLocationString() {
                    return symbol == null || symbol.detail().isEmpty() ? null : symbol.detail();
                }

                @Override
                public @Nullable Icon getIcon(boolean unused) {
                    return symbol == null ? MortiseIcons.FILE : iconOf(symbol.kind());
                }
            };
        }

        @Override
        public TreeElement @NotNull [] getChildren() {
            return children.toArray(StructureViewTreeElement.EMPTY_ARRAY);
        }

        @Nullable
        Node getParent() {
            return parent;
        }

        @Override
        public boolean canNavigate() {
            return true;
        }

        @Override
        public boolean canNavigateToSource() {
            return true;
        }

        @Override
        public void navigate(boolean requestFocus) {
            Project project = file.getProject();
            if (file.getVirtualFile() == null) return;
            FileEditorManager.getInstance(project).openFile(file.getVirtualFile(), true);
            if (symbol == null) return;
            Editor editor = FileEditorManager.getInstance(project).getSelectedTextEditor();
            Document document = FileDocumentManager.getInstance().getDocument(file.getVirtualFile());
            if (editor == null || document == null) return;
            int line = Math.max(0, Math.min(symbol.line() - 1, document.getLineCount() - 1));
            int offset = document.getLineStartOffset(line);
            editor.getCaretModel().moveToOffset(offset);
            editor.getScrollingModel().scrollToCaret(com.intellij.openapi.editor.ScrollType.MAKE_VISIBLE);
        }
    }

    private static @NotNull MortiseFileScan scan(@NotNull PsiFile file) {
        return MortiseSourceScanner.scan(file.getText(),
                file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath(),
                MortiseSymbol.Origin.CURRENT_FILE);
    }

    private static @NotNull List<Node> children(@NotNull PsiFile file, @NotNull MortiseFileScan scan) {
        List<Node> top = new ArrayList<>();
        for (MortiseSymbol symbol : scan.declarations()) {
            if (symbol.kind() == MortiseSymbol.Kind.ENUM_CONSTANT) continue;
            List<Node> members = new ArrayList<>();
            if (symbol.isType()) {
                for (MortiseSymbol member : scan.members()) {
                    if (!symbol.name().equals(member.container())) continue;
                    members.add(new Node(file, member, List.of(), null));
                }
                for (MortiseSymbol constant : scan.declarations()) {
                    if (constant.kind() == MortiseSymbol.Kind.ENUM_CONSTANT
                            && symbol.name().equals(constant.container())) {
                        members.add(new Node(file, constant, List.of(), null));
                    }
                }
            }
            top.add(new Node(file, symbol, members, null));
        }
        return top;
    }

    private static @NotNull Icon iconOf(@NotNull MortiseSymbol.Kind kind) {
        return switch (kind) {
            case CLASS -> AllIcons.Nodes.Class;
            case ABSTRACT_CLASS -> AllIcons.Nodes.AbstractClass;
            case INTERFACE -> AllIcons.Nodes.Interface;
            case ENUM -> AllIcons.Nodes.Enum;
            case ANNOTATION -> AllIcons.Nodes.Annotationtype;
            case FUNCTION -> AllIcons.Nodes.Function;
            case METHOD, CONSTRUCTOR, DESTRUCTOR -> AllIcons.Nodes.Method;
            default -> AllIcons.Nodes.Field;
        };
    }
}
