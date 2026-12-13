/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.find.findUsages.FindUsagesHandler;
import com.intellij.find.findUsages.FindUsagesHandlerFactory;
import com.intellij.find.findUsages.FindUsagesOptions;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.psi.tree.IElementType;
import com.intellij.usageView.UsageInfo;
import com.intellij.util.Processor;
import com.mortise.idea.lsp.MortiseLspSupport;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// 「查找引用」的本地兜底
//
// LSP 运行中由语言服务器的 references 处理；LSP 不在时用 FindUsagesHandler 扫当前文件同名标识符
public final class MortiseFindUsagesHandlerFactory extends FindUsagesHandlerFactory {

    @Override
    public boolean canFindUsages(@NotNull PsiElement element) {
        PsiFile file = element.getContainingFile();
        if (file == null || file.getFileType() != MortiseFileType.INSTANCE) return false;
        if (MortiseLspSupport.hasRunningClient(file.getProject())) return false;
        String text = element.getText();
        if (text.isEmpty() || MortiseKeywords.isWord(text)) return false;
        IElementType type = element.getNode() == null ? null : element.getNode().getElementType();
        return type == MortiseTokenTypes.IDENTIFIER
                || type == MortiseTokenTypes.TYPE_DECLARATION
                || type == MortiseTokenTypes.TYPE_REFERENCE
                || type == MortiseTokenTypes.TYPE_ARGUMENT;
    }

    @Override
    public @Nullable FindUsagesHandler createFindUsagesHandler(@NotNull PsiElement element, boolean forHighlightUsages) {
        if (!canFindUsages(element)) return null;
        return new Handler(element);
    }

    private static final class Handler extends FindUsagesHandler {
        private Handler(@NotNull PsiElement element) {
            super(element);
        }

        @Override
        public boolean processElementUsages(@NotNull PsiElement element,
                                            @NotNull Processor<? super UsageInfo> processor,
                                            @NotNull FindUsagesOptions options) {
            PsiFile file = element.getContainingFile();
            if (file == null || file.getFileType() != MortiseFileType.INSTANCE) return true;
            String name = element.getText();
            if (name.isEmpty() || MortiseKeywords.isWord(name)) return true;
            String text = file.getText();
            String path = file.getVirtualFile() == null ? "" : file.getVirtualFile().getPath();
            for (MortiseUsageSearch.Occurrence occurrence : MortiseUsageSearch.occurrences(
                    file.getProject(), file, text, path, name, element.getTextOffset())) {
                PsiElement psi = occurrence.file().findElementAt(occurrence.offset());
                if (psi == null) continue;
                if (!processor.process(new UsageInfo(psi))) return false;
            }
            return true;
        }
    }
}
