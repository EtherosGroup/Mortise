/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.List;
import java.util.Set;

// 上下文关键字的位置判定
//
// from / transform / move / iteration / finally / in / require 不是保留字：词法层一律给 IDENTIFIER，
// 本类在完整 token 流上判定哪些位置显示为关键字，规则与 compiler/src/parser.c 一致：
//   from / transform / iteration 类与接口成员声明起始处
//   require 类型声明的泛型参数表里、类型参数名之后
//   move foreach 的 in 之后且后跟 place 起点
//   finally catch/try 块之后且后跟 {
//   in foreach 头部
// 结果供 MortiseContextualKeywordAnnotator 叠加颜色；纯函数
public final class MortiseContextualWords {

    /** 一段应显示为关键字的词位 */
    public record KeywordRange(int start, int end, @NotNull String word) {
    }

    private record Tok(IElementType type, int start, int end, @NotNull String text) {
    }

    // 声明位置可判定的上下文关键字
    private static final Set<String> DECLARABLE = Set.of("from", "transform", "iteration");
    private static final Set<String> CONTEXTUAL = Set.of("from", "transform", "move", "iteration", "finally", "in", "require");

    private MortiseContextualWords() {
    }

    // 文本里应显示为上下文关键字的词位
    //
    // @param text 文件全文
    // @return 按 start 升序的词位（不重叠）
    public static @NotNull List<KeywordRange> keywordRanges(@NotNull CharSequence text) {
        List<Tok> toks = tokenize(text);
        int n = toks.size();
        List<KeywordRange> out = new ArrayList<>();
        if (n == 0) {
            return out;
        }
        Deque<Frame> frames = new ArrayDeque<>();
        boolean pendingClassBody = false;
        boolean pendingForeach = false;
        boolean overrideSeen = false;
        boolean lastWasAnnotation = false;
        // 声明头：class / interface / annotation / enum 之后到 { 或 ; 之间，require 只在其中识别
        boolean declarationHeader = false;
        int angleDepth = 0;
        int parenDepth = 0;
        int foreachDepth = -1;
        int annotationArgsDepth = 0;
        Tok prev = null;

        for (int i = 0; i < n; i++) {
            Tok t = toks.get(i);
            String w = t.text();
            boolean classBody = !frames.isEmpty() && frames.peek().classBody;
            boolean memberStart = classBody && frames.peek().memberStart;

            // 泛型参数表的尖括号深度：词法器只在类型上下文给出 GENERIC_LT / GENERIC_GT
            if (t.type() == MortiseTokenTypes.GENERIC_LT) {
                angleDepth++;
            } else if (t.type() == MortiseTokenTypes.GENERIC_GT) {
                angleDepth = Math.max(0, angleDepth - 1);
            }

            if (annotationArgsDepth > 0) {
                if (t.type() == MortiseTokenTypes.LPAREN) {
                    annotationArgsDepth++;
                } else if (t.type() == MortiseTokenTypes.RPAREN) {
                    annotationArgsDepth--;
                }
                prev = t;
                continue;
            }

            if (t.type() == MortiseTokenTypes.LBRACE) {
                declarationHeader = false;
                angleDepth = 0;
                if (pendingClassBody) {
                    frames.push(new Frame(true, true));
                    pendingClassBody = false;
                } else {
                    frames.push(new Frame(false, false));
                }
                prev = t;
                continue;
            }
            if (t.type() == MortiseTokenTypes.RBRACE) {
                if (!frames.isEmpty()) {
                    frames.pop();
                }
                if (!frames.isEmpty() && frames.peek().classBody) {
                    frames.peek().memberStart = true;
                    overrideSeen = false;
                }
                prev = t;
                continue;
            }
            if (t.type() == MortiseTokenTypes.SEMICOLON && classBody) {
                frames.peek().memberStart = true;
                overrideSeen = false;
                declarationHeader = false;
                angleDepth = 0;
                prev = t;
                continue;
            }
            if (t.type() == MortiseTokenTypes.SEMICOLON) {
                declarationHeader = false;
                angleDepth = 0;
                prev = t;
                continue;
            }

            // class / interface / annotation / enum 之后的下一个 { 是类体
            if (t.type() == MortiseTokenTypes.KEYWORD_DECLARATION
                    && ("class".equals(w) || "interface".equals(w) || "annotation".equals(w) || "enum".equals(w))) {
                pendingClassBody = true;
                declarationHeader = true;
                angleDepth = 0;
                if (classBody) {
                    frames.peek().memberStart = false;
                }
                prev = t;
                continue;
            }

            if (memberStart) {
                if (t.type() == MortiseTokenTypes.KEYWORD_MODIFIER) {
                    if ("override".equals(w)) {
                        overrideSeen = true;
                    }
                    prev = t;
                    continue;
                }
                if (t.type() == MortiseTokenTypes.ANNOTATION) {
                    lastWasAnnotation = true;
                    prev = t;
                    continue;
                }
                if (t.type() == MortiseTokenTypes.LPAREN && lastWasAnnotation) {
                    annotationArgsDepth = 1;
                    lastWasAnnotation = false;
                    prev = t;
                    continue;
                }
                if (overrideSeen && "iteration".equals(w)
                        && !(i + 1 < n && toks.get(i + 1).type() == MortiseTokenTypes.DCOLON)) {
                    out.add(new KeywordRange(t.start(), t.end(), w));
                    frames.peek().memberStart = false;
                    overrideSeen = false;
                    prev = t;
                    continue;
                }
                if (DECLARABLE.contains(w)) {
                    boolean keyword = switch (w) {
                        case "from" -> matchesFrom(toks, i);
                        case "transform" -> matchesTransform(toks, i);
                        case "iteration" -> matchesIteration(toks, i);
                        default -> false;
                    };
                    if (keyword) {
                        out.add(new KeywordRange(t.start(), t.end(), w));
                    }
                }
                frames.peek().memberStart = false;
                overrideSeen = false;
                lastWasAnnotation = false;
            }

            // foreach 头部跟踪：in / move 只在这里是关键字
            if (t.type() == MortiseTokenTypes.LPAREN) {
                parenDepth++;
                if (pendingForeach) {
                    foreachDepth = parenDepth;
                    pendingForeach = false;
                }
            } else if (t.type() == MortiseTokenTypes.RPAREN) {
                if (foreachDepth >= 0 && parenDepth == foreachDepth) {
                    foreachDepth = -1;
                }
                if (parenDepth > 0) {
                    parenDepth--;
                }
            } else if (t.type() == MortiseTokenTypes.KEYWORD_CONTROL && "foreach".equals(w)) {
                pendingForeach = true;
            }

            if (CONTEXTUAL.contains(w)) {
                if ("require".equals(w) && declarationHeader && angleDepth >= 1 && prev != null
                        && isWordToken(prev)) {
                    out.add(new KeywordRange(t.start(), t.end(), w));
                } else if ("in".equals(w) && foreachDepth >= 0 && parenDepth == foreachDepth) {
                    out.add(new KeywordRange(t.start(), t.end(), w));
                } else if ("move".equals(w) && prev != null && "in".equals(prev.text())
                        && i + 1 < n && placeStart(toks, i + 1)) {
                    out.add(new KeywordRange(t.start(), t.end(), w));
                } else if ("finally".equals(w) && prev != null
                        && prev.type() == MortiseTokenTypes.RBRACE
                        && i + 1 < n && toks.get(i + 1).type() == MortiseTokenTypes.LBRACE) {
                    out.add(new KeywordRange(t.start(), t.end(), w));
                }
            }
            prev = t;
        }
        return out;
    }

    // 泛型参数表里的标识符：词法器按深度给出 TYPE_ARGUMENT / TYPE_REFERENCE / TYPE_DECLARATION
    private static boolean isWordToken(@NotNull Tok token) {
        return token.type() == MortiseTokenTypes.IDENTIFIER
                || token.type() == MortiseTokenTypes.TYPE_ARGUMENT
                || token.type() == MortiseTokenTypes.TYPE_REFERENCE
                || token.type() == MortiseTokenTypes.TYPE_DECLARATION;
    }

    private static final class Frame {
        final boolean classBody;
        boolean memberStart;

        Frame(boolean classBody, boolean memberStart) {
            this.classBody = classBody;
            this.memberStart = memberStart;
        }
    }

    private record Delimiter(int index, boolean brace, boolean semicolon, int tokenCount, Tok last) {
    }

    // from 形态：花括号前最后一个 token 是变量名
    private static boolean matchesFrom(List<Tok> toks, int i) {
        Delimiter d = scanType(toks, i + 1);
        if (d == null || !d.brace() || d.tokenCount() < 2) {
            return false;
        }
        Tok last = d.last();
        return last != null && last.type() == MortiseTokenTypes.IDENTIFIER;
    }

    // transform 形态：类型后直接跟花括号
    private static boolean matchesTransform(List<Tok> toks, int i) {
        Delimiter d = scanType(toks, i + 1);
        return d != null && d.brace() && d.tokenCount() >= 1;
    }

    // iteration 形态：类型后跟分号或花括号，无体声明只认非单个小写标识符
    private static boolean matchesIteration(List<Tok> toks, int i) {
        Delimiter d = scanType(toks, i + 1);
        if (d == null || d.tokenCount() < 1) {
            return false;
        }
        if (d.brace()) {
            return true;
        }
        if (!d.semicolon()) {
            return false;
        }
        Tok last = d.last();
        return last != null && last.type() != MortiseTokenTypes.IDENTIFIER;
    }

    // 跳过类型表达式，返回紧随其后的分隔符（花括号 / 分号 / 圆括号 / 逗号 / 等号 / 右花括号）
    //
    // 泛型尖括号按 token 文本累计嵌套；提前出现的分隔符直接返回，调用方按形态拒绝
    private static Delimiter scanType(List<Tok> toks, int from) {
        int angle = 0;
        int count = 0;
        Tok last = null;
        for (int j = from; j < toks.size() && j < from + 64; j++) {
            Tok t = toks.get(j);
            if (t.type() == MortiseTokenTypes.LBRACE) {
                return new Delimiter(j, true, false, count, last);
            }
            String text = t.text();
            if (angle == 0 && (t.type() == MortiseTokenTypes.SEMICOLON
                    || t.type() == MortiseTokenTypes.LPAREN
                    || t.type() == MortiseTokenTypes.RPAREN
                    || t.type() == MortiseTokenTypes.COMMA
                    || t.type() == MortiseTokenTypes.RBRACE
                    || t.type() == MortiseTokenTypes.OPERATOR_ASSIGN
                    || "=".equals(text))) {
                return new Delimiter(j, false, t.type() == MortiseTokenTypes.SEMICOLON, count, last);
            }
            if (t.type() == MortiseTokenTypes.GENERIC_LT || "<".equals(text)) {
                angle++;
                count++;
                last = t;
                continue;
            }
            if (t.type() == MortiseTokenTypes.GENERIC_GT || text.startsWith(">")) {
                int closes = 0;
                for (int k = 0; k < text.length(); k++) {
                    if (text.charAt(k) == '>') {
                        closes++;
                    }
                }
                angle = Math.max(0, angle - Math.max(1, closes));
                count++;
                last = t;
                continue;
            }
            count++;
            last = t;
        }
        return null;
    }

    // move 后面是否紧跟 place 起点（标识符 / this / super / 星号）
    private static boolean placeStart(List<Tok> toks, int index) {
        Tok t = toks.get(index);
        boolean startsPlace = t.type() == MortiseTokenTypes.IDENTIFIER
                || t.type() == MortiseTokenTypes.TYPE_REFERENCE
                || "this".equals(t.text())
                || "super".equals(t.text())
                || "*".equals(t.text());
        if (!startsPlace) {
            return false;
        }
        return !(index + 1 < toks.size() && toks.get(index + 1).type() == MortiseTokenTypes.LPAREN);
    }

    private static List<Tok> tokenize(CharSequence text) {
        List<Tok> toks = new ArrayList<>();
        MortiseLexer lexer = new MortiseLexer();
        lexer.start(text);
        while (lexer.getTokenType() != null) {
            IElementType type = lexer.getTokenType();
            int start = lexer.getTokenStart();
            int end = lexer.getTokenEnd();
            if (type != MortiseTokenTypes.WHITE_SPACE
                    && type != MortiseTokenTypes.LINE_COMMENT
                    && type != MortiseTokenTypes.BLOCK_COMMENT
                    && type != MortiseTokenTypes.DOC_COMMENT) {
                toks.add(new Tok(type, start, end, text.subSequence(start, end).toString()));
            }
            lexer.advance();
        }
        return toks;
    }
}
