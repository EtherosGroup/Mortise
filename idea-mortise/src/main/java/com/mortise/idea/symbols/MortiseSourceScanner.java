/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.psi.tree.IElementType;
import com.mortise.idea.lang.MortiseKeywords;
import com.mortise.idea.lang.MortiseLexer;
import com.mortise.idea.lang.MortiseTokenTypes;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Deque;
import java.util.List;

// 源码声明扫描：只用词法器，不建 PSI、不起编译器
//
// 提取类型 / 顶层函数 / 字段 / 方法 / 构造器 / 枚举常量 / 局部变量 / 形参
//
// 不走编译器 --symbols-json：补全要拿到未保存缓冲区的符号，LSP 关闭时也要工作
// 声明规则在这里重写一遍，由 MortiseScannerParityTest 逐文件与 mortisec --symbols-json 的顶层声明比对
//
// 扫描容错：语法不完整（编辑到一半）时丢弃认不出的片段，不抛异常
public final class MortiseSourceScanner {

    private MortiseSourceScanner() {
    }

    /** 扫描一份源码；origin 决定符号的来源标记 */
    public static @NotNull MortiseFileScan scan(@NotNull CharSequence text,
                                                @NotNull String filePath,
                                                @NotNull MortiseSymbol.Origin origin) {
        return new Scan(text, filePath, origin).run();
    }

    /** 单元的 package.namespace，非库单元时返回 null */
    public static @Nullable String unitPathOf(@NotNull CharSequence text) {
        String unit = scan(text, "", MortiseSymbol.Origin.CURRENT_FILE).unitPath();
        return unit.isEmpty() ? null : unit;
    }

    // ---------- 词法 token ----------

    private record Tok(@NotNull IElementType type, @NotNull String text, int start, int end) {

        boolean is(@NotNull String word) {
            return text.equals(word);
        }

        // 标识符文本（from 这类上下文关键字也算标识符文本）
        boolean word() {
            if (text.isEmpty()) return false;
            char first = text.charAt(0);
            if (!(first == '_' || Character.isLetter(first))) return false;
            for (int i = 1; i < text.length(); i++) {
                char c = text.charAt(i);
                if (!(c == '_' || Character.isLetterOrDigit(c))) return false;
            }
            return true;
        }
    }

    // 声明所在语境：决定符号落到哪个列表、容器是谁
    private enum Context { TOP_LEVEL, MEMBER, LOCAL }

    private enum FrameKind { TYPE, FUNCTION, OTHER }

    private static final class Frame {
        final FrameKind kind;
        final String name;
        final int start;
        final MortiseSymbol.Kind typeKind;
        int end;
        final List<MortiseSymbol> locals = new ArrayList<>();

        Frame(FrameKind kind, String name, int start, MortiseSymbol.Kind typeKind) {
            this.kind = kind;
            this.name = name;
            this.start = start;
            this.typeKind = typeKind;
        }
    }

    private record ParsedParams(int after, @NotNull List<MortiseSymbol> parameters) {
    }

    // ---------- 扫描器 ----------

    private static final class Scan {

        private final CharSequence text;
        private final String filePath;
        private final MortiseSymbol.Origin origin;
        private final List<Tok> tokens = new ArrayList<>();
        private final Deque<Frame> frames = new ArrayDeque<>();
        private final List<MortiseSymbol> declarations = new ArrayList<>();
        private final List<MortiseSymbol> members = new ArrayList<>();
        private final List<MortiseFileScan.Scope> typeScopes = new ArrayList<>();
        private final List<MortiseFileScan.Scope> localScopes = new ArrayList<>();
        private int[] lineStarts = new int[]{0};
        private int index;
        private Frame pending;
        private String packageName = "";
        private String namespaceName = "";
        private boolean library;
        private String currentTypeName = "";
        private MortiseSymbol.Kind currentTypeKind;
        // 当前所在的函数体（嵌套块里的局部变量也算它的作用域）
        private Frame activeFunction;

        Scan(CharSequence text, String filePath, MortiseSymbol.Origin origin) {
            this.text = text;
            this.filePath = filePath;
            this.origin = origin;
        }

        MortiseFileScan run() {
            tokenize();
            while (index < tokens.size()) {
                Tok token = tokens.get(index);
                if (token.is("{")) {
                    pushFrame(token.start());
                    index++;
                    continue;
                }
                if (token.is("}")) {
                    popFrame(token.start());
                    index++;
                    continue;
                }
                Frame frame = frames.peek();
                if (frame == null) {
                    parseTopLevel();
                } else if (frame.kind == FrameKind.TYPE) {
                    parseMember(frame);
                } else if (frame.kind == FrameKind.FUNCTION) {
                    parseBody();
                } else if (activeFunction != null) {
                    // 嵌套块（if / while / 裸块）里的局部变量只在块内可见
                    parseBody();
                } else {
                    index++;
                }
            }
            while (!frames.isEmpty()) popFrame(text.length());
            return new MortiseFileScan(packageName, namespaceName, library,
                    declarations, members, typeScopes, localScopes);
        }

        // ---------- token 化与位置 ----------

        private void tokenize() {
            List<Integer> starts = new ArrayList<>();
            starts.add(0);
            for (int i = 0; i < text.length(); i++) {
                if (text.charAt(i) == '\n') starts.add(i + 1);
            }
            lineStarts = starts.stream().mapToInt(Integer::intValue).toArray();
            MortiseLexer lexer = new MortiseLexer();
            lexer.start(text);
            while (lexer.getTokenType() != null) {
                IElementType type = lexer.getTokenType();
                if (type != MortiseTokenTypes.WHITE_SPACE && !MortiseTokenTypes.COMMENTS.contains(type)) {
                    tokens.add(new Tok(type, lexer.getTokenText().toString(),
                            lexer.getTokenStart(), lexer.getTokenEnd()));
                }
                lexer.advance();
            }
        }

        /* 1 起行号；非行首偏移取插入点（-found-1），不能直接用 -found */
        private int lineOf(int offset) {
            int found = Arrays.binarySearch(lineStarts, offset);
            return found >= 0 ? found + 1 : -found - 1;
        }

        // ---------- 作用域栈 ----------

        private void pushFrame(int braceStart) {
            Frame frame = pending;
            pending = null;
            if (frame == null || frame.start != braceStart) {
                frame = new Frame(FrameKind.OTHER, "", braceStart, null);
            }
            frames.push(frame);
            if (frame.kind == FrameKind.TYPE) {
                currentTypeName = frame.name;
                currentTypeKind = frame.typeKind;
            } else if (frame.kind == FrameKind.FUNCTION) {
                activeFunction = frame;
            }
        }

        private void popFrame(int endOffset) {
            if (frames.isEmpty()) return;
            Frame frame = frames.pop();
            frame.end = endOffset;
            if (frame.kind == FrameKind.TYPE) {
                typeScopes.add(new MortiseFileScan.Scope(frame.name, frame.start, frame.end, List.of()));
                Frame parent = frames.peek();
                currentTypeName = parent != null && parent.kind == FrameKind.TYPE ? parent.name : "";
                currentTypeKind = parent != null && parent.kind == FrameKind.TYPE ? parent.typeKind : null;
            } else if (frame.kind == FrameKind.FUNCTION) {
                localScopes.add(new MortiseFileScan.Scope(frame.name, frame.start, frame.end, frame.locals));
                activeFunction = null;
                for (Frame enclosing : frames) {
                    if (enclosing.kind == FrameKind.FUNCTION) {
                        activeFunction = enclosing;
                        break;
                    }
                }
            } else if (activeFunction != null && !frame.locals.isEmpty()) {
                // 函数体内的嵌套块（if / while / 裸块）：局部变量只在块内可见，单独记一段作用域
                localScopes.add(new MortiseFileScan.Scope(activeFunction.name, frame.start, frame.end, frame.locals));
            }
        }

        // ---------- 顶层 ----------

        private void parseTopLevel() {
            MortiseSymbol.Visibility visibility = MortiseSymbol.Visibility.PACKAGE;
            boolean abstractModifier = false;
            boolean copyModifier = false;
            int declarationStart = index;
            while (index < tokens.size()) {
                Tok token = tokens.get(index);
                MortiseSymbol.Visibility candidate = visibilityOf(token.text());
                if (candidate != null) {
                    visibility = candidate;
                    index++;
                    continue;
                }
                if (token.is("abstract")) {
                    abstractModifier = true;
                    index++;
                    continue;
                }
                if (token.is("copy")) {
                    copyModifier = true;
                    index++;
                    continue;
                }
                if (token.is("final") || token.is("override")) {
                    index++;
                    continue;
                }
                if (token.type() == MortiseTokenTypes.ANNOTATION) {
                    index++;
                    continue;
                }
                break;
            }
            if (index >= tokens.size()) return;
            Tok head = tokens.get(index);
            if (head.is("package")) {
                parsePackage();
                return;
            }
            if (head.is("library")) {
                parseLibrary();
                return;
            }
            if (head.is("namespace")) {
                index++;
                String name = nameAt(index);
                if (name != null) {
                    namespaceName = name;
                    index++;
                }
                skipToSemicolon();
                return;
            }
            if (head.is("import")) {
                skipToSemicolon();
                return;
            }
            if (isTypeDeclarationKeyword(head.text())) {
                parseTypeDeclaration(head.text(), visibility, abstractModifier, copyModifier, declarationStart);
                return;
            }
            if (startsType(head)) {
                parseDeclaration(Context.TOP_LEVEL, visibility);
                return;
            }
            index++;
        }

        private void parsePackage() {
            int declarationStart = index;
            index++;
            StringBuilder path = new StringBuilder();
            while (index < tokens.size()) {
                Tok token = tokens.get(index);
                index++;
                if (token.is(";")) break;
                if (token.is(".")) {
                    if (path.length() > 0) path.append('.');
                    continue;
                }
                path.append(token.text());
            }
            packageName = path.toString();
            if (declarationStart == index) index++;
        }

        private void parseLibrary() {
            index++;
            if (index < tokens.size() && tokens.get(index).is("namespace")) index++;
            String name = nameAt(index);
            if (name != null) {
                namespaceName = name;
                index++;
            }
            library = true;
            skipToSemicolon();
        }

        private void parseTypeDeclaration(String keyword,
                                          MortiseSymbol.Visibility visibility,
                                          boolean abstractModifier,
                                          boolean copyModifier,
                                          int declarationStart) {
            Tok keywordToken = tokens.get(index);
            index++;
            String name = nameAt(index);
            if (name == null) {
                index++;
                return;
            }
            index++;
            int lastEnd = tokens.get(index - 1).end();
            if (index < tokens.size() && isAngleOpen(tokens.get(index))) {
                int afterGenerics = skipAngles(index);
                if (afterGenerics > 0) {
                    lastEnd = tokens.get(afterGenerics - 1).end();
                    index = afterGenerics;
                }
            }
            while (index < tokens.size() && !tokens.get(index).is("{") && !tokens.get(index).is(";")) {
                index++;
            }
            MortiseSymbol.Kind kind = switch (keyword) {
                case "interface" -> MortiseSymbol.Kind.INTERFACE;
                case "enum" -> MortiseSymbol.Kind.ENUM;
                case "annotation" -> MortiseSymbol.Kind.ANNOTATION;
                default -> abstractModifier ? MortiseSymbol.Kind.ABSTRACT_CLASS : MortiseSymbol.Kind.CLASS;
            };
            String detail = text.subSequence(tokens.get(declarationStart).start(), lastEnd).toString();
            declarations.add(new MortiseSymbol(name, kind, "", unitPath(), packageName, detail,
                    visibility, origin, filePath, lineOf(keywordToken.start())));
            if (index < tokens.size() && tokens.get(index).is("{")) {
                pending = new Frame(FrameKind.TYPE, name, tokens.get(index).start(), kind);
            }
        }

        // ---------- 类型体（成员） ----------

        private void parseMember(Frame frame) {
            MortiseSymbol.Visibility visibility = MortiseSymbol.Visibility.PACKAGE;
            while (index < tokens.size()) {
                Tok token = tokens.get(index);
                MortiseSymbol.Visibility candidate = visibilityOf(token.text());
                if (candidate != null) {
                    visibility = candidate;
                    index++;
                    continue;
                }
                if (token.is("abstract") || token.is("final") || token.is("override")) {
                    index++;
                    continue;
                }
                if (token.type() == MortiseTokenTypes.ANNOTATION) {
                    index++;
                    continue;
                }
                break;
            }
            if (index >= tokens.size()) return;
            Tok head = tokens.get(index);
            if (head.is("~")) {
                parseDestructor(frame);
                return;
            }
            if (head.is("from")) {
                parseConversion("from");
                return;
            }
            if (head.is("transform")) {
                parseConversion("transform");
                return;
            }
            if (head.is("iteration")) {
                index++;
                int afterType = parseTypeExpression(index);
                index = afterType > 0 ? afterType : index + 1;
                if (index < tokens.size() && tokens.get(index).is(";")) index++;
                return;
            }
            if (isNameToken(head) && head.text().equals(frame.name)
                    && index + 1 < tokens.size() && tokens.get(index + 1).is("(")) {
                parseConstructor(frame, visibility);
                return;
            }
            if (frame.typeKind == MortiseSymbol.Kind.ENUM && isEnumConstantStart(index)) {
                parseEnumConstant(frame);
                return;
            }
            if (startsType(head)) {
                parseDeclaration(Context.MEMBER, visibility);
                return;
            }
            index++;
        }

        private void parseDestructor(Frame frame) {
            index++;
            String name = nameAt(index);
            if (name == null) return;
            index++;
            if (index < tokens.size() && tokens.get(index).is("(")) {
                ParsedParams params = parseParams(index, "~" + name);
                if (params == null) return;
                index = params.after();
            }
            if (index < tokens.size() && tokens.get(index).is("{")) {
                pending = new Frame(FrameKind.FUNCTION, "~" + name, tokens.get(index).start(), null);
            } else if (index < tokens.size() && tokens.get(index).is(";")) {
                index++;
            }
        }

        private void parseConversion(String keyword) {
            index++;
            int typeStart = index;
            int afterType = parseTypeExpression(index);
            if (afterType < 0) return;
            String typeText = text.subSequence(tokens.get(typeStart).start(), tokens.get(afterType - 1).end()).toString();
            index = afterType;
            if ("from".equals(keyword)) {
                String variable = nameAt(index);
                if (variable != null) index++;
            }
            String detail = keyword + " " + typeText;
            members.add(new MortiseSymbol(keyword.equals("from") ? "from" : "transform",
                    MortiseSymbol.Kind.METHOD, currentTypeName, unitPath(), packageName, detail,
                    MortiseSymbol.Visibility.PUBLIC, origin, filePath, lineOf(tokens.get(typeStart - 1).start())));
            if (index < tokens.size() && tokens.get(index).is("{")) {
                pending = new Frame(FrameKind.FUNCTION, keyword, tokens.get(index).start(), null);
            } else if (index < tokens.size() && tokens.get(index).is(";")) {
                index++;
            }
        }

        private void parseConstructor(Frame frame, MortiseSymbol.Visibility visibility) {
            Tok nameToken = tokens.get(index);
            String name = nameToken.text();
            index++;
            ParsedParams params = parseParams(index, name);
            if (params == null) return;
            String signature = text.subSequence(nameToken.start(), tokens.get(params.after() - 1).end()).toString();
            members.add(new MortiseSymbol(name, MortiseSymbol.Kind.CONSTRUCTOR, frame.name, unitPath(),
                    packageName, signature, visibility, origin, filePath, lineOf(nameToken.start())));
            index = params.after();
            if (index < tokens.size() && tokens.get(index).is("{")) {
                Frame body = new Frame(FrameKind.FUNCTION, name, tokens.get(index).start(), null);
                body.locals.addAll(params.parameters());
                pending = body;
            } else if (index < tokens.size() && tokens.get(index).is(";")) {
                index++;
            }
        }

        private void parseEnumConstant(Frame frame) {
            Tok nameToken = tokens.get(index);
            index++;
            // 枚举常量可带显式值：Ok = 0,（规范 §7.4），跳到下一个逗号或右花括号
            if (index < tokens.size() && tokens.get(index).is("=")) {
                index++;
                int depth = 0;
                while (index < tokens.size()) {
                    Tok token = tokens.get(index);
                    if (token.is("(")) depth++;
                    else if (token.is(")")) depth = Math.max(0, depth - 1);
                    else if (depth == 0 && (token.is(",") || token.is(";") || token.is("}"))) break;
                    index++;
                }
            }
            if (index < tokens.size() && tokens.get(index).is("(")) {
                int afterArgs = skipBalancedParens(index);
                index = afterArgs > 0 ? afterArgs : index;
            }
            declarations.add(new MortiseSymbol(nameToken.text(), MortiseSymbol.Kind.ENUM_CONSTANT,
                    frame.name, unitPath(), packageName, "value constant",
                    MortiseSymbol.Visibility.PUBLIC, origin, filePath, lineOf(nameToken.start())));
            if (index < tokens.size() && (tokens.get(index).is(",") || tokens.get(index).is(";"))) index++;
        }

        private boolean isEnumConstantStart(int at) {
            if (at >= tokens.size()) return false;
            Tok token = tokens.get(at);
            if (!isNameToken(token)) return false;
            if (at + 1 >= tokens.size()) return true;
            Tok next = tokens.get(at + 1);
            return next.is(",") || next.is(";") || next.is("}") || next.is("(") || next.is("=");
        }

        // ---------- 函数体（局部变量） ----------

        private void parseBody() {
            Tok head = tokens.get(index);
            if (head.is("foreach") || head.is("catch")) {
                int open = index + 1;
                if (open < tokens.size() && tokens.get(open).is("(")) {
                    int typeStart = open + 1;
                    int afterType = parseTypeExpression(typeStart);
                    if (afterType > 0) {
                        String name = nameAt(afterType);
                        Frame target = localTarget();
                        if (name != null && target != null) {
                            String typeText = text.subSequence(tokens.get(typeStart).start(),
                                    tokens.get(afterType - 1).end()).toString();
                            target.locals.add(new MortiseSymbol(name, MortiseSymbol.Kind.VARIABLE,
                                    activeFunction == null ? "" : activeFunction.name,
                                    unitPath(), packageName, typeText, MortiseSymbol.Visibility.FILE,
                                    origin, filePath, lineOf(tokens.get(afterType).start())));
                        }
                    }
                }
                index++;
                return;
            }
            if (startsType(head)) {
                parseDeclaration(Context.LOCAL, MortiseSymbol.Visibility.FILE);
                return;
            }
            index++;
        }

        // ---------- 声明（顶层函数 / 成员 / 局部变量） ----------

        private void parseDeclaration(Context context, MortiseSymbol.Visibility visibility) {
            int typeStart = index;
            int afterType = parseTypeExpression(index);
            if (afterType < 0) {
                index++;
                return;
            }
            String typeText = text.subSequence(tokens.get(typeStart).start(), tokens.get(afterType - 1).end()).toString();
            String name = nameAt(afterType);
            if (name == null) {
                index++;
                return;
            }
            int afterName = afterType + 1;
            if (afterName < tokens.size() && tokens.get(afterName).is("(")) {
                if (context == Context.LOCAL) {
                    index = afterName;
                    return;
                }
                ParsedParams params = parseParams(afterName, name);
                if (params == null) {
                    index++;
                    return;
                }
                String signature = text.subSequence(tokens.get(typeStart).start(),
                        tokens.get(params.after() - 1).end()).toString();
                MortiseSymbol.Kind kind = context == Context.TOP_LEVEL
                        ? MortiseSymbol.Kind.FUNCTION : MortiseSymbol.Kind.METHOD;
                add(context, new MortiseSymbol(name, kind, containerName(context), unitPath(), packageName,
                        signature, visibility, origin, filePath, lineOf(tokens.get(afterType).start())));
                index = params.after();
                if (index < tokens.size() && tokens.get(index).is("{")) {
                    Frame body = new Frame(FrameKind.FUNCTION, name, tokens.get(index).start(), null);
                    body.locals.addAll(params.parameters());
                    pending = body;
                } else if (index < tokens.size() && tokens.get(index).is(";")) {
                    index++;
                }
                return;
            }
            if (afterName < tokens.size()
                    && (tokens.get(afterName).is("=") || tokens.get(afterName).is(";") || tokens.get(afterName).is(","))) {
                MortiseSymbol.Kind kind = switch (context) {
                    case TOP_LEVEL -> MortiseSymbol.Kind.VARIABLE;
                    case MEMBER -> MortiseSymbol.Kind.FIELD;
                    case LOCAL -> MortiseSymbol.Kind.VARIABLE;
                };
                int cursor = afterType;
                while (cursor < tokens.size()) {
                    String declaredName = nameAt(cursor);
                    if (declaredName == null) break;
                    add(context, new MortiseSymbol(declaredName, kind, containerName(context), unitPath(),
                            packageName, typeText, visibility, origin, filePath,
                            lineOf(tokens.get(cursor).start())));
                    cursor++;
                    if (cursor < tokens.size() && tokens.get(cursor).is(",")) {
                        cursor++;
                        continue;
                    }
                    break;
                }
                index = cursor;
                skipToSemicolon();
                return;
            }
            index++;
        }

        // 局部变量的落点：最内层非类型体作用域（函数体或嵌套块）
        private Frame localTarget() {
            for (Frame frame : frames) {
                if (frame.kind != FrameKind.TYPE) return frame;
            }
            return null;
        }

        private String containerName(Context context) {
            return switch (context) {
                case TOP_LEVEL -> "";
                case MEMBER -> currentTypeName;
                case LOCAL -> activeFunction == null ? "" : activeFunction.name;
            };
        }

        private void add(Context context, MortiseSymbol symbol) {
            switch (context) {
                case TOP_LEVEL -> declarations.add(symbol);
                case MEMBER -> members.add(symbol);
                case LOCAL -> {
                    Frame target = localTarget();
                    if (target != null) target.locals.add(symbol);
                }
            }
        }

        // ---------- 类型表达式 / 形参 ----------

        private int parseTypeExpression(int at) {
            if (at < 0 || at >= tokens.size()) return -1;
            if (!startsType(tokens.get(at))) return -1;
            int cursor = at + 1;
            while (cursor < tokens.size() && isAngleOpen(tokens.get(cursor))) {
                int afterGenerics = skipAngles(cursor);
                if (afterGenerics < 0) return -1;
                cursor = afterGenerics;
            }
            while (cursor < tokens.size()) {
                Tok token = tokens.get(cursor);
                if (token.type() == MortiseTokenTypes.TYPE_ARRAY
                        || token.type() == MortiseTokenTypes.TYPE_POINTER
                        || token.type() == MortiseTokenTypes.ELLIPSIS
                        || token.is("*") || token.is("&")) {
                    cursor++;
                    continue;
                }
                if (isAngleOpen(token)) {
                    int afterGenerics = skipAngles(cursor);
                    if (afterGenerics < 0) return -1;
                    cursor = afterGenerics;
                    continue;
                }
                break;
            }
            return cursor;
        }

        private boolean isAngleOpen(Tok token) {
            return token.is("<") || token.is("<<");
        }

        // 跳过一段 <...>（含嵌套），返回结束位置的后一个下标；不配平返回 -1
        private int skipAngles(int at) {
            int depth = 0;
            for (int cursor = at; cursor < tokens.size(); cursor++) {
                String token = tokens.get(cursor).text();
                switch (token) {
                    case "<" -> depth += 1;
                    case "<<" -> depth += 2;
                    case ">" -> depth -= 1;
                    case ">>" -> depth -= 2;
                    case "{" , ";", "=", "==" -> {
                        return -1;
                    }
                    default -> {
                        // 其余 token（类型名 / 逗号 / 问号）不影响配平
                    }
                }
                if (depth < 0) return -1;
                if (depth == 0) return cursor + 1;
            }
            return -1;
        }

        private ParsedParams parseParams(int lparen, String container) {
            List<MortiseSymbol> parameters = new ArrayList<>();
            int cursor = lparen + 1;
            int parenDepth = 0;
            int angleDepth = 0;
            while (cursor < tokens.size()) {
                Tok token = tokens.get(cursor);
                if (token.is("(")) {
                    parenDepth++;
                    cursor++;
                    continue;
                }
                if (token.is(")")) {
                    if (parenDepth == 0) return new ParsedParams(cursor + 1, parameters);
                    parenDepth--;
                    cursor++;
                    continue;
                }
                if (token.is("<")) {
                    angleDepth += 1;
                    cursor++;
                    continue;
                }
                if (token.is("<<")) {
                    angleDepth += 2;
                    cursor++;
                    continue;
                }
                if (token.is(">")) {
                    angleDepth = Math.max(0, angleDepth - 1);
                    cursor++;
                    continue;
                }
                if (token.is(">>")) {
                    angleDepth = Math.max(0, angleDepth - 2);
                    cursor++;
                    continue;
                }
                if (token.is("final") || token.type() == MortiseTokenTypes.ELLIPSIS) {
                    cursor++;
                    continue;
                }
                if (parenDepth == 0 && angleDepth == 0) {
                    int afterType = parseTypeExpression(cursor);
                    if (afterType > 0) {
                        String name = nameAt(afterType);
                        if (name != null) {
                            String typeText = text.subSequence(tokens.get(cursor).start(),
                                    tokens.get(afterType - 1).end()).toString();
                            parameters.add(new MortiseSymbol(name, MortiseSymbol.Kind.PARAMETER, container,
                                    unitPath(), packageName, typeText, MortiseSymbol.Visibility.FILE,
                                    origin, filePath, lineOf(tokens.get(afterType).start())));
                            cursor = afterType + 1;
                            continue;
                        }
                    }
                }
                cursor++;
            }
            return null;
        }

        private int skipBalancedParens(int lparen) {
            int depth = 0;
            for (int cursor = lparen; cursor < tokens.size(); cursor++) {
                Tok token = tokens.get(cursor);
                if (token.is("(")) depth++;
                else if (token.is(")")) {
                    depth--;
                    if (depth == 0) return cursor + 1;
                }
            }
            return -1;
        }

        // ---------- 通用 ----------

        // 跳到语句结尾：初始化式里的花括号（数组字面量）成对跳过，只在深度 0 处认 ; 与 }
        private void skipToSemicolon() {
            int braceDepth = 0;
            while (index < tokens.size()) {
                Tok token = tokens.get(index);
                if (token.is("{")) {
                    braceDepth++;
                    index++;
                    continue;
                }
                if (token.is("}")) {
                    if (braceDepth == 0) return;
                    braceDepth--;
                    index++;
                    continue;
                }
                if (braceDepth == 0 && token.is(";")) {
                    index++;
                    return;
                }
                index++;
            }
        }

        private String nameAt(int at) {
            if (at < 0 || at >= tokens.size()) return null;
            Tok token = tokens.get(at);
            return isNameToken(token) ? token.text() : null;
        }

        private static boolean isNameToken(Tok token) {
            if (!token.word()) return false;
            MortiseKeywords.Entry entry = MortiseKeywords.of(token.text());
            return entry == null || entry.group() == MortiseKeywords.Group.CONTEXTUAL;
        }

        private static boolean startsType(Tok token) {
            if (token.type() == MortiseTokenTypes.TYPE_PRIMITIVE) return true;
            if (!token.word()) return false;
            MortiseKeywords.Entry entry = MortiseKeywords.of(token.text());
            if (entry != null && entry.group() != MortiseKeywords.Group.TYPE) return false;
            return Character.isUpperCase(token.text().charAt(0));
        }

        private static MortiseSymbol.Visibility visibilityOf(String word) {
            return switch (word) {
                case "public" -> MortiseSymbol.Visibility.PUBLIC;
                case "self" -> MortiseSymbol.Visibility.FILE;
                case "private" -> MortiseSymbol.Visibility.NAMESPACE;
                default -> null;
            };
        }

        private static boolean isTypeDeclarationKeyword(String word) {
            return word.equals("class") || word.equals("interface")
                    || word.equals("enum") || word.equals("annotation");
        }

        private String unitPath() {
            return new MortiseFileScan(packageName, namespaceName, library, List.of(), List.of(),
                    List.of(), List.of()).unitPath();
        }
    }
}
