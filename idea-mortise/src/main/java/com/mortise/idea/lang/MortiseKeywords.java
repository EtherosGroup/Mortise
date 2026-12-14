/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.psi.tree.IElementType;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

// 关键字、上下文关键字与基础类型词表
//
// 与 vscode-mortise/src/keywords.js 逐条对应（词、分组、中文名、语义说明；上下文关键字 7 个）
// 分组决定高亮 token：控制流、上下文、声明、修饰符、其它、new、引用、基础类型、内置常量
// tools/check-lang.mjs 双向核对两边的词与分组
public final class MortiseKeywords {

    /** 词表来源分组 */
    public enum Group { KEYWORD, CONTEXTUAL, TYPE }

    /** 一条词表条目 */
    public record Entry(@NotNull String word,
                        @NotNull IElementType token,
                        @NotNull Group group,
                        @NotNull String name,
                        @NotNull String doc) {
    }

    private static final List<Entry> TABLE = List.of(
            // 40 个保留字
            new Entry("package", MortiseTokenTypes.KEYWORD_OTHER, Group.KEYWORD, "包声明", "声明本编译单元的包路径"),
            new Entry("import", MortiseTokenTypes.KEYWORD_OTHER, Group.KEYWORD, "导入", "从库或本工程导入符号"),
            new Entry("namespace", MortiseTokenTypes.KEYWORD_OTHER, Group.KEYWORD, "命名空间", "声明命名空间前缀"),
            new Entry("library", MortiseTokenTypes.KEYWORD_DECLARATION, Group.KEYWORD, "库单元", "声明本单元是库（无 main）"),
            new Entry("instance", MortiseTokenTypes.KEYWORD_DECLARATION, Group.KEYWORD, "显式实例化", "库单元显式补充一个泛型实例化"),
            new Entry("class", MortiseTokenTypes.KEYWORD_DECLARATION, Group.KEYWORD, "类", "声明类"),
            new Entry("copy", MortiseTokenTypes.KEYWORD_DECLARATION, Group.KEYWORD, "复制类型", "copy class：赋值即复制值语义"),
            new Entry("interface", MortiseTokenTypes.KEYWORD_DECLARATION, Group.KEYWORD, "接口", "声明接口（只有签名）"),
            new Entry("extends", MortiseTokenTypes.KEYWORD_OTHER, Group.KEYWORD, "继承", "继承基类"),
            new Entry("implements", MortiseTokenTypes.KEYWORD_OTHER, Group.KEYWORD, "实现接口", "声明实现一个或多个接口"),
            new Entry("override", MortiseTokenTypes.KEYWORD_MODIFIER, Group.KEYWORD, "覆写", "覆写基类或接口的方法"),
            new Entry("enum", MortiseTokenTypes.KEYWORD_DECLARATION, Group.KEYWORD, "枚举", "声明枚举类"),
            new Entry("abstract", MortiseTokenTypes.KEYWORD_MODIFIER, Group.KEYWORD, "抽象", "抽象类 / 抽象方法（无实现）"),
            new Entry("annotation", MortiseTokenTypes.KEYWORD_DECLARATION, Group.KEYWORD, "注解声明", "声明注解类型"),
            new Entry("construct", MortiseTokenTypes.KEYWORD_OTHER, Group.KEYWORD, "构造", "转换体里给出构造结果"),
            new Entry("new", MortiseTokenTypes.KEYWORD_NEW, Group.KEYWORD, "新建", "在堆上创建对象或数组"),
            new Entry("self", MortiseTokenTypes.KEYWORD_MODIFIER, Group.KEYWORD, "文件内可见", "权限：仅本文件可见"),
            new Entry("public", MortiseTokenTypes.KEYWORD_MODIFIER, Group.KEYWORD, "公开", "权限：所有单元可见"),
            new Entry("private", MortiseTokenTypes.KEYWORD_MODIFIER, Group.KEYWORD, "私有", "权限：仅本类内可见"),
            new Entry("final", MortiseTokenTypes.KEYWORD_MODIFIER, Group.KEYWORD, "不可变", "不可变绑定；T& 上的只读借用"),
            new Entry("super", MortiseTokenTypes.KEYWORD_REFERENCE, Group.KEYWORD, "基类", "访问基类成员 / 调用基类构造"),
            new Entry("throw", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "抛出", "抛出异常"),
            new Entry("try", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "尝试", "异常保护区（可带 finally）"),
            new Entry("catch", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "捕获", "捕获异常（类型匹配或 catch (...)）"),
            new Entry("if", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "如果", "条件分支"),
            new Entry("else", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "否则", "条件分支的另一支"),
            new Entry("for", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "循环", "三段式循环"),
            new Entry("while", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "当", "条件循环"),
            new Entry("foreach", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "遍历", "遍历数组"),
            new Entry("switch", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "分支", "多分支选择"),
            new Entry("case", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "分支项", "switch 的一个分支"),
            new Entry("default", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "默认分支", "switch 的默认分支"),
            new Entry("break", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "跳出", "跳出循环 / switch"),
            new Entry("continue", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "继续", "进入下一轮循环"),
            new Entry("return", MortiseTokenTypes.KEYWORD_CONTROL, Group.KEYWORD, "返回", "从函数返回"),
            new Entry("void", MortiseTokenTypes.TYPE_PRIMITIVE, Group.KEYWORD, "无返回", "无返回值"),
            new Entry("true", MortiseTokenTypes.CONSTANT_LANGUAGE, Group.KEYWORD, "真", "布尔真"),
            new Entry("false", MortiseTokenTypes.CONSTANT_LANGUAGE, Group.KEYWORD, "假", "布尔假"),
            new Entry("null", MortiseTokenTypes.CONSTANT_LANGUAGE, Group.KEYWORD, "空", "空对象 / 空指针"),
            new Entry("this", MortiseTokenTypes.KEYWORD_REFERENCE, Group.KEYWORD, "当前实例", "当前对象"),

            // 上下文关键字：只在语法形态明确的位置才是关键字，其余位置是标识符
            new Entry("from", MortiseTokenTypes.KEYWORD_CONTEXTUAL, Group.CONTEXTUAL, "来源转换", "其它类型 → 本类的转换（仅声明位置）"),
            new Entry("transform", MortiseTokenTypes.KEYWORD_CONTEXTUAL, Group.CONTEXTUAL, "转换为", "本类 → 其它类型的转换（仅声明位置）"),
            new Entry("move", MortiseTokenTypes.KEYWORD_CONTEXTUAL, Group.CONTEXTUAL, "按值遍历", "foreach 里按值消费数组（循环后源失效）"),
            new Entry("iteration", MortiseTokenTypes.KEYWORD_CONTEXTUAL, Group.CONTEXTUAL, "迭代协议", "声明本类可被 foreach 遍历（返回 T[]，仅声明位置）"),
            new Entry("finally", MortiseTokenTypes.KEYWORD_CONTEXTUAL, Group.CONTEXTUAL, "异常收尾", "无论是否抛出都执行"),
            new Entry("in", MortiseTokenTypes.KEYWORD_CONTEXTUAL, Group.CONTEXTUAL, "遍历中", "foreach 的集合分隔"),
            new Entry("require", MortiseTokenTypes.KEYWORD_CONTEXTUAL, Group.CONTEXTUAL, "泛型约束", "泛型类型参数的上界要求（仅类型参数表）"),

            // 16 个非 void 基础类型
            new Entry("bool", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "布尔", "布尔值（true / false）"),
            new Entry("char", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "字符", "字符 / 字节（ASCII）"),
            new Entry("u8", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "无符号 8 位", "无符号整数"),
            new Entry("u16", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "无符号 16 位", "无符号整数"),
            new Entry("u32", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "无符号 32 位", "无符号整数"),
            new Entry("u64", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "无符号 64 位", "无符号整数"),
            new Entry("s8", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "有符号 8 位", "有符号整数"),
            new Entry("s16", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "有符号 16 位", "有符号整数"),
            new Entry("s32", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "有符号 32 位", "有符号整数"),
            new Entry("s64", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "有符号 64 位", "有符号整数"),
            new Entry("f32", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "单精度浮点", "单精度浮点"),
            new Entry("f64", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "双精度浮点", "双精度浮点"),
            new Entry("usize", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "无符号指针宽整数", "无符号容量 / 索引（x86_64 下等价 u64）"),
            new Entry("ssize", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "有符号指针宽整数", "有符号容量（x86_64 下等价 s64）"),
            new Entry("uptr", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "无符号指针宽整数", "无符号指针宽整数（与 usize 同宽）"),
            new Entry("sptr", MortiseTokenTypes.TYPE_PRIMITIVE, Group.TYPE, "有符号指针宽整数", "有符号指针宽整数（与 ssize 同宽）"));

    private static final Map<String, Entry> BY_WORD;

    static {
        Map<String, Entry> map = new LinkedHashMap<>();
        for (Entry entry : TABLE) {
            Entry previous = map.put(entry.word(), entry);
            if (previous != null) {
                throw new IllegalStateException("词表重复：" + entry.word());
            }
        }
        BY_WORD = Collections.unmodifiableMap(map);
    }

    private MortiseKeywords() {
    }

    /** 全部条目，顺序与 keywords.js 一致 */
    public static @NotNull List<Entry> all() {
        return TABLE;
    }

    /** 按词查条目，非关键字或基础类型时返回 null */
    public static @Nullable Entry of(@Nullable String word) {
        return word == null ? null : BY_WORD.get(word);
    }

    /** 是否关键字或基础类型 */
    public static boolean isWord(@Nullable String word) {
        return of(word) != null;
    }
}
