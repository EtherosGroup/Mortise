/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.lang.ASTNode;
import com.intellij.lang.folding.FoldingBuilderEx;
import com.intellij.lang.folding.FoldingDescriptor;
import com.intellij.openapi.editor.Document;
import com.intellij.openapi.util.TextRange;
import com.intellij.psi.PsiElement;
import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * 折叠：花括号块、switch 的 case/default 分支、多行块注释、文件头连续 import 块
 *
 * 区域由 {@link #computeRegions(CharSequence)} 按词法 token 算出，
 * 注释与字符串是单 token，其中的花括号不会被当作块边界
 */
public final class MortiseFoldingBuilder extends FoldingBuilderEx {

    static final String BLOCK_PLACEHOLDER = "{ … }";
    static final String BRANCH_PLACEHOLDER = "…";
    static final String COMMENT_PLACEHOLDER = "/* … */";
    static final String DOC_COMMENT_PLACEHOLDER = "/** … */";
    static final String IMPORT_PLACEHOLDER = "import …";

    /** 一处折叠区域：字节偏移与占位文本 */
    public record Region(int start, int end, @NotNull String placeholder) {
    }

    /** 词法 token 快照 */
    private record Token(IElementType type, int start, int end, String text) {
    }

    @Override
    public FoldingDescriptor @NotNull [] buildFoldRegions(@NotNull PsiElement root,
                                                          @NotNull Document document,
                                                          boolean quick) {
        List<Region> regions = computeRegions(document.getCharsSequence());
        if (regions.isEmpty()) {
            return FoldingDescriptor.EMPTY;
        }
        List<FoldingDescriptor> descriptors = new ArrayList<>(regions.size());
        for (Region region : regions) {
            PsiElement element = root.findElementAt(region.start());
            if (element == null) {
                element = root;
            }
            descriptors.add(new FoldingDescriptor(element, region.start(), region.end(), null, region.placeholder()));
        }
        return descriptors.toArray(FoldingDescriptor.EMPTY);
    }

    @Override
    public @NotNull String getPlaceholderText(@NotNull ASTNode node) {
        return BLOCK_PLACEHOLDER;
    }

    @Override
    public boolean isCollapsedByDefault(@NotNull ASTNode node) {
        return false;
    }

    /**
     * 纯函数：文本 → 折叠区域
     *
     * 行数判断按换行符计算，不依赖 Document，便于自检脚本直接调用
     */
    public static @NotNull List<Region> computeRegions(@NotNull CharSequence text) {
        List<Token> tokens = tokenize(text);
        if (tokens.isEmpty()) {
            return List.of();
        }
        int[] lineStarts = lineStarts(text);
        List<Region> regions = new ArrayList<>();
        addCommentRegions(tokens, lineStarts, regions);
        int[] braceMatch = matchBraces(tokens);
        addBlockRegions(tokens, braceMatch, lineStarts, regions);
        addSwitchRegions(tokens, braceMatch, lineStarts, regions);
        addImportRegions(tokens, lineStarts, regions);
        regions.sort((a, b) -> Integer.compare(a.start(), b.start()));
        return regions;
    }

    // ---------- 区域构造 ----------

    private static void addCommentRegions(List<Token> tokens, int[] lineStarts, List<Region> regions) {
        for (Token token : tokens) {
            boolean documentation = token.type() == MortiseTokenTypes.DOC_COMMENT;
            if (!documentation && token.type() != MortiseTokenTypes.BLOCK_COMMENT) {
                continue;
            }
            if (!isMultiLine(token.start(), token.end(), lineStarts)) {
                continue;
            }
            add(token.start(), token.end(), documentation ? DOC_COMMENT_PLACEHOLDER : COMMENT_PLACEHOLDER, regions);
        }
    }

    private static void addBlockRegions(List<Token> tokens, int[] braceMatch, int[] lineStarts,
                                        List<Region> regions) {
        for (int i = 0; i < tokens.size(); i++) {
            if (tokens.get(i).type() != MortiseTokenTypes.LBRACE) {
                continue;
            }
            int close = braceMatch[i];
            if (close < 0) {
                continue;
            }
            int start = tokens.get(i).start();
            int end = tokens.get(close).end();
            if (!isMultiLine(start, end, lineStarts)) {
                continue;
            }
            add(start, end, BLOCK_PLACEHOLDER, regions);
        }
    }

    /** switch 体内同一层的 case/default 各成一段，段尾到下一个分支或 switch 收括号 */
    private static void addSwitchRegions(List<Token> tokens, int[] braceMatch, int[] lineStarts,
                                         List<Region> regions) {
        for (int i = 0; i < tokens.size(); i++) {
            Token token = tokens.get(i);
            if (token.type() != MortiseTokenTypes.KEYWORD_CONTROL || !"switch".equals(token.text())) {
                continue;
            }
            int brace = nextToken(tokens, i + 1, MortiseTokenTypes.LBRACE);
            if (brace < 0) {
                continue;
            }
            int bodyEnd = braceMatch[brace];
            if (bodyEnd < 0) {
                continue;
            }
            List<Integer> branchStarts = new ArrayList<>();
            int depth = 0;
            for (int j = brace + 1; j < bodyEnd; j++) {
                Token inner = tokens.get(j);
                if (inner.type() == MortiseTokenTypes.LBRACE) {
                    depth++;
                    continue;
                }
                if (inner.type() == MortiseTokenTypes.RBRACE) {
                    depth--;
                    continue;
                }
                if (depth == 0 && inner.type() == MortiseTokenTypes.KEYWORD_CONTROL
                        && ("case".equals(inner.text()) || "default".equals(inner.text()))) {
                    branchStarts.add(j);
                }
            }
            for (int b = 0; b < branchStarts.size(); b++) {
                int startIndex = branchStarts.get(b);
                int limit = b + 1 < branchStarts.size()
                        ? tokens.get(branchStarts.get(b + 1)).start()
                        : tokens.get(bodyEnd).start();
                int start = tokens.get(startIndex).start();
                int end = trimToLastToken(tokens, startIndex + 1, limit);
                if (end <= start || !isMultiLine(start, end, lineStarts)) {
                    continue;
                }
                add(start, end, BRANCH_PLACEHOLDER, regions);
            }
        }
    }

    /** 文件头连续 import：首条起、末条分号止 */
    private static void addImportRegions(List<Token> tokens, int[] lineStarts, List<Region> regions) {
        List<Token> imports = new ArrayList<>();
        boolean atStatementStart = true;
        for (int i = 0; i < tokens.size(); i++) {
            Token token = tokens.get(i);
            if (isIgnorable(token.type())) {
                continue;
            }
            if (atStatementStart) {
                if (token.type() == MortiseTokenTypes.KEYWORD_OTHER
                        && ("import".equals(token.text()) || "package".equals(token.text()))) {
                    if ("import".equals(token.text())) {
                        imports.add(token);
                    }
                    atStatementStart = false;
                    continue;
                }
                if (token.type() == MortiseTokenTypes.SEMICOLON) {
                    atStatementStart = true;
                    continue;
                }
                break;
            }
            if (token.type() == MortiseTokenTypes.SEMICOLON) {
                if (!imports.isEmpty()) {
                    int start = imports.get(0).start();
                    int end = token.end();
                    if (isMultiLine(start, end, lineStarts)) {
                        add(start, end, IMPORT_PLACEHOLDER, regions);
                    }
                }
                atStatementStart = true;
            }
        }
    }

    // ---------- 工具 ----------

    private static boolean isIgnorable(IElementType type) {
        return type == MortiseTokenTypes.WHITE_SPACE
                || type == MortiseTokenTypes.LINE_COMMENT
                || type == MortiseTokenTypes.BLOCK_COMMENT
                || type == MortiseTokenTypes.DOC_COMMENT;
    }

    private static int trimToLastToken(List<Token> tokens, int from, int limit) {
        int end = limit;
        for (int i = from; i < tokens.size(); i++) {
            Token token = tokens.get(i);
            if (token.start() >= limit) {
                break;
            }
            if (token.type() == MortiseTokenTypes.WHITE_SPACE) {
                continue;
            }
            end = Math.min(token.end(), limit);
        }
        return end;
    }

    private static int nextToken(List<Token> tokens, int from, IElementType type) {
        for (int i = from; i < tokens.size(); i++) {
            if (tokens.get(i).type() == type) {
                return i;
            }
        }
        return -1;
    }

    /** 括号配对表：左花括号下标 → 右花括号下标，未配对的为 -1 */
    private static int[] matchBraces(List<Token> tokens) {
        int[] match = new int[tokens.size()];
        Arrays.fill(match, -1);
        ArrayDeque<Integer> stack = new ArrayDeque<>();
        for (int i = 0; i < tokens.size(); i++) {
            IElementType type = tokens.get(i).type();
            if (type == MortiseTokenTypes.LBRACE) {
                stack.push(i);
            } else if (type == MortiseTokenTypes.RBRACE && !stack.isEmpty()) {
                match[stack.pop()] = i;
            }
        }
        return match;
    }

    private static List<Token> tokenize(CharSequence text) {
        List<Token> tokens = new ArrayList<>();
        MortiseLexer lexer = new MortiseLexer();
        lexer.start(text);
        while (lexer.getTokenType() != null) {
            int start = lexer.getTokenStart();
            int end = lexer.getTokenEnd();
            tokens.add(new Token(lexer.getTokenType(), start, end, text.subSequence(start, end).toString()));
            lexer.advance();
        }
        return tokens;
    }

    /** 每行起始偏移 */
    private static int[] lineStarts(CharSequence text) {
        List<Integer> starts = new ArrayList<>();
        starts.add(0);
        for (int i = 0; i < text.length(); i++) {
            if (text.charAt(i) == '\n') {
                starts.add(i + 1);
            }
        }
        int[] result = new int[starts.size()];
        for (int i = 0; i < starts.size(); i++) {
            result[i] = starts.get(i);
        }
        return result;
    }

    private static int lineOf(int offset, int[] lineStarts) {
        int index = Arrays.binarySearch(lineStarts, offset);
        return index >= 0 ? index : -index - 2;
    }

    private static boolean isMultiLine(int start, int end, int[] lineStarts) {
        return lineOf(start, lineStarts) != lineOf(Math.max(start, end - 1), lineStarts);
    }

    private static void add(int start, int end, String placeholder, List<Region> regions) {
        if (end > start) {
            regions.add(new Region(start, end, placeholder));
        }
    }
}
