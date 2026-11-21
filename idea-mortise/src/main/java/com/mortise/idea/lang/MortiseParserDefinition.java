/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.extapi.psi.ASTWrapperPsiElement;
import com.intellij.lang.ASTNode;
import com.intellij.lang.LanguageASTFactory;
import com.intellij.lang.ParserDefinition;
import com.intellij.lang.PsiParser;
import com.intellij.lexer.Lexer;
import com.intellij.openapi.project.Project;
import com.intellij.psi.FileViewProvider;
import com.intellij.psi.PsiElement;
import com.intellij.psi.PsiFile;
import com.intellij.psi.impl.source.tree.LeafElement;
import com.intellij.psi.tree.IFileElementType;
import com.intellij.psi.tree.TokenSet;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

/** 解析器定义：词法器 + 平铺解析器 + token 集 */
public final class MortiseParserDefinition implements ParserDefinition {

    static {
        // 叶子 PSI 由 MortiseTokenElement 承载；显式注册避免新增 EP
        LanguageASTFactory.INSTANCE.addExplicitExtension(MortiseLanguage.INSTANCE, new MortiseAstFactory());
    }

    @Override
    public @NotNull Lexer createLexer(@Nullable Project project) {
        return new MortiseLexer();
    }

    @Override
    public @NotNull PsiParser createParser(@Nullable Project project) {
        return new MortiseParser();
    }

    @Override
    public @NotNull IFileElementType getFileNodeType() {
        return MortiseTokenTypes.FILE;
    }

    @Override
    public @NotNull TokenSet getWhitespaceTokens() {
        return MortiseTokenTypes.WHITE_SPACES;
    }

    @Override
    public @NotNull TokenSet getCommentTokens() {
        return MortiseTokenTypes.COMMENTS;
    }

    @Override
    public @NotNull TokenSet getStringLiteralElements() {
        return MortiseTokenTypes.STRING_LITERALS;
    }

    @Override
    public @NotNull PsiElement createElement(@NotNull ASTNode node) {
        if (node instanceof LeafElement) {
            return new MortiseTokenElement(node.getElementType(), node.getText());
        }
        return new ASTWrapperPsiElement(node);
    }

    @Override
    public @NotNull PsiFile createFile(@NotNull FileViewProvider viewProvider) {
        return new MortisePsiFile(viewProvider);
    }
}
