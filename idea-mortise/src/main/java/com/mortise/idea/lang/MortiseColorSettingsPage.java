/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.editor.colors.TextAttributesKey;
import com.intellij.openapi.fileTypes.SyntaxHighlighter;
import com.intellij.openapi.options.colors.AttributesDescriptor;
import com.intellij.openapi.options.colors.ColorDescriptor;
import com.intellij.openapi.options.colors.ColorSettingsPage;
import com.mortise.idea.MortiseIcons;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import javax.swing.Icon;
import java.util.Map;

// 颜色与字体设置页：属性键给中文名，示例文本覆盖全部 token 种类
public final class MortiseColorSettingsPage implements ColorSettingsPage {

    private static final String DEMO_TEXT = """
            // 单行注释
            /* 块注释
               可跨行 */
            /** 文档注释：生成 API 文档 */
            package demo.app;
            import mortise.text.strings::*;
            import tenon.system.**;

            @Data copy class Point {
                self s32 x;
                final self f64 weight = 0.5;
            }

            public class Box<T extends Drawable> {
                private T value;

                Box(T value) {
                    this.value = value;
                }

                transform Drawable {
                    return new Drawable();
                }

                from s32 v {
                    this.value = null;
                }

                iteration s32 {
                    return this.values();
                }
            }

            s32 main() {
                s32[] items = new s32[];
                char newline = '\\n';
                u64 mask = 0xFF00;
                u64 flags = 0b1010;
                f64 ratio = 1.5e-3;
                bool ready = true && !false;
                switch (mask) {
                    case 0:
                        ready = false;
                        break;
                    default:
                        ready = null == items ? true : false;
                }
                foreach (s32 item in items) {
                    ready = ready || (item < 10);
                }
                foreach (s32 item in move items) {
                    ready = ready || (item < 10);
                }
                try {
                    throw new Error("boom");
                } catch (Error e) {
                    ready = e == null;
                } finally {
                    mask = mask << 1;
                }
                return ready ? 0 : 1;
            }
            """;

    private static final AttributesDescriptor[] DESCRIPTORS = {
            new AttributesDescriptor("单行注释", MortiseSyntaxHighlighter.LINE_COMMENT),
            new AttributesDescriptor("块注释", MortiseSyntaxHighlighter.BLOCK_COMMENT),
            new AttributesDescriptor("文档注释", MortiseSyntaxHighlighter.DOC_COMMENT),
            new AttributesDescriptor("字符串", MortiseSyntaxHighlighter.STRING),
            new AttributesDescriptor("字符串转义", MortiseSyntaxHighlighter.STRING_ESCAPE),
            new AttributesDescriptor("字符字面量", MortiseSyntaxHighlighter.CHARACTER),
            new AttributesDescriptor("数字", MortiseSyntaxHighlighter.NUMBER),
            new AttributesDescriptor("注解", MortiseSyntaxHighlighter.ANNOTATION),
            new AttributesDescriptor("控制流关键字", MortiseSyntaxHighlighter.KEYWORD_CONTROL),
            new AttributesDescriptor("上下文关键字（finally / in）", MortiseSyntaxHighlighter.KEYWORD_CONTEXTUAL),
            new AttributesDescriptor("类型声明关键字", MortiseSyntaxHighlighter.KEYWORD_DECLARATION),
            new AttributesDescriptor("修饰符", MortiseSyntaxHighlighter.KEYWORD_MODIFIER),
            new AttributesDescriptor("其它关键字", MortiseSyntaxHighlighter.KEYWORD_OTHER),
            new AttributesDescriptor("new 关键字", MortiseSyntaxHighlighter.KEYWORD_NEW),
            new AttributesDescriptor("this / super 关键字", MortiseSyntaxHighlighter.KEYWORD_REFERENCE),
            new AttributesDescriptor("基础类型", MortiseSyntaxHighlighter.TYPE_PRIMITIVE),
            new AttributesDescriptor("内置常量（true / false / null）", MortiseSyntaxHighlighter.CONSTANT_LANGUAGE),
            new AttributesDescriptor("声明的类型名", MortiseSyntaxHighlighter.TYPE_DECLARATION),
            new AttributesDescriptor("引用的类型名", MortiseSyntaxHighlighter.TYPE_REFERENCE),
            new AttributesDescriptor("泛型实参", MortiseSyntaxHighlighter.TYPE_ARGUMENT),
            new AttributesDescriptor("类型后缀（[] ** .**）", MortiseSyntaxHighlighter.TYPE_SUFFIX),
            new AttributesDescriptor("运算符", MortiseSyntaxHighlighter.OPERATOR),
            new AttributesDescriptor("赋值运算符", MortiseSyntaxHighlighter.OPERATOR_ASSIGN),
            new AttributesDescriptor("花括号", MortiseSyntaxHighlighter.BRACES),
            new AttributesDescriptor("圆括号", MortiseSyntaxHighlighter.PARENTHESES),
            new AttributesDescriptor("方括号", MortiseSyntaxHighlighter.BRACKETS),
            new AttributesDescriptor("泛型尖括号", MortiseSyntaxHighlighter.GENERIC_BRACKETS),
            new AttributesDescriptor("成员访问点", MortiseSyntaxHighlighter.DOT),
            new AttributesDescriptor("命名空间分隔符", MortiseSyntaxHighlighter.DCOLON),
            new AttributesDescriptor("分号", MortiseSyntaxHighlighter.SEMICOLON),
            new AttributesDescriptor("逗号", MortiseSyntaxHighlighter.COMMA),
            new AttributesDescriptor("冒号", MortiseSyntaxHighlighter.COLON),
            new AttributesDescriptor("省略号", MortiseSyntaxHighlighter.ELLIPSIS),
            new AttributesDescriptor("非法字符", MortiseSyntaxHighlighter.BAD_CHARACTER),
    };

    @Override
    public @Nullable Icon getIcon() {
        return MortiseIcons.FILE;
    }

    @Override
    public @NotNull SyntaxHighlighter getHighlighter() {
        return new MortiseSyntaxHighlighter();
    }

    @Override
    public @NotNull String getDemoText() {
        return DEMO_TEXT;
    }

    @Override
    public @Nullable Map<String, TextAttributesKey> getAdditionalHighlightingTagToDescriptorMap() {
        return null;
    }

    @Override
    public AttributesDescriptor @NotNull [] getAttributeDescriptors() {
        return DESCRIPTORS;
    }

    @Override
    public ColorDescriptor @NotNull [] getColorDescriptors() {
        return ColorDescriptor.EMPTY_ARRAY;
    }

    @Override
    public @NotNull String getDisplayName() {
        return "Mortise";
    }
}
