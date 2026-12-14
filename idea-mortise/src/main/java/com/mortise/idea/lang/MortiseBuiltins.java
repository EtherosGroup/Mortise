/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

// 编译器内建命名空间函数（memory / sys）
//
// 来源是 compiler/src/sema.c 的内建表：这些函数无需 import，也不在任何库单元里，
// 符号索引与标准库扫描都看不到它们，补全与快速文档需要独立词表
// 与 vscode-mortise/src/lsp/server.js 的 BUILTIN_NS_FUNCS 同名同签名
// （MortiseBuiltinsTest 双向核对，两侧不一致即失败）
public final class MortiseBuiltins {

    /** 一条内建函数 */
    public record Builtin(@NotNull String namespace,
                          @NotNull String name,
                          @NotNull String signature,
                          @NotNull String summary) {

        /** 限定名，形如 sys::write */
        public @NotNull String qualifiedName() {
            return namespace + "::" + name;
        }
    }

    /** 限定位置上的命名空间与已输入前缀 */
    public record Qualified(@NotNull String namespace, @NotNull String prefix) {
    }

    public static final String MEMORY = "memory";
    public static final String SYS = "sys";

    // 顺序即补全列表顺序：先内存原语，再宿主原语
    private static final List<Builtin> TABLE = List.of(
            // ---------- memory ----------
            new Builtin(MEMORY, "alloc", "alloc(s64 size) → void*",
                    "分配 size 字节，失败返回 null（规范 §10.3）"),
            new Builtin(MEMORY, "free", "free(void* p)",
                    "释放 alloc / realloc 得到的块；free(null) 为空操作"),
            new Builtin(MEMORY, "realloc", "realloc(void* p, s64 size) → void*",
                    "扩缩块；p 为 null 等同 alloc，size 为 0 等同 free"),

            // ---------- sys：Linux 宿主原语 ----------
            new Builtin(SYS, "write", "write(s32 fd, char[] data[, s32 n]) → ssize",
                    "Linux write(2)；省略长度时取数组头"),
            new Builtin(SYS, "read", "read(s32 fd, char[] buf[, s32 n]) → ssize",
                    "Linux read(2)；返回字节数，0 为 EOF"),
            new Builtin(SYS, "out", "out(char[] data[, s32 n]) → ssize",
                    "追加到运行时输出缓冲，满 64 KiB 或 flush 时写出"),
            new Builtin(SYS, "flush", "flush()",
                    "立即写出运行时输出缓冲"),
            new Builtin(SYS, "open", "open(char[] path, s32 flags) → s32",
                    "Linux open(2)；path 须 NUL 结尾，失败返回负 errno"),
            new Builtin(SYS, "close", "close(s32 fd) → s32",
                    "Linux close(2)"),
            new Builtin(SYS, "unlink", "unlink(char[] path) → s32",
                    "Linux unlink(2)，删除文件"),
            new Builtin(SYS, "rename", "rename(char[] old, char[] new) → s32",
                    "Linux rename(2)"),
            new Builtin(SYS, "lseek", "lseek(s32 fd, s64 off, s32 whence) → s64",
                    "Linux lseek(2)；whence 0 / 1 / 2 为 SET / CUR / END"),
            new Builtin(SYS, "mkdir", "mkdir(char[] path, s32 mode) → s32",
                    "Linux mkdir(2)；mode 如 0755"),
            new Builtin(SYS, "rmdir", "rmdir(char[] path) → s32",
                    "Linux rmdir(2)"),
            new Builtin(SYS, "getdents", "getdents(s32 fd, char[] buf) → ssize",
                    "Linux getdents64(2)；缓冲长度取数组头"),
            new Builtin(SYS, "getpid", "getpid() → s32",
                    "当前进程 pid"),
            new Builtin(SYS, "getenv", "getenv(char[] name) → char*",
                    "环境变量的值（等号之后），未设置返回 null"),
            new Builtin(SYS, "time", "time() → s64",
                    "Unix 时间戳（秒）"),
            new Builtin(SYS, "timeMs", "timeMs() → s64",
                    "Unix 时间戳（毫秒）"),
            new Builtin(SYS, "sleepMs", "sleepMs(s32 ms) → s32",
                    "睡眠毫秒"),

            // ---------- sys：原子操作（单条 lock 指令） ----------
            new Builtin(SYS, "atomicAdd", "atomicAdd(s64* p, s64 v) → s64",
                    "原子加，返回旧值"),
            new Builtin(SYS, "atomicSub", "atomicSub(s64* p, s64 v) → s64",
                    "原子减，返回旧值"),
            new Builtin(SYS, "atomicAnd", "atomicAnd(s64* p, s64 v) → s64",
                    "原子按位与，返回旧值"),
            new Builtin(SYS, "atomicOr", "atomicOr(s64* p, s64 v) → s64",
                    "原子按位或，返回旧值"),
            new Builtin(SYS, "atomicXor", "atomicXor(s64* p, s64 v) → s64",
                    "原子按位异或，返回旧值"),
            new Builtin(SYS, "atomicXchg", "atomicXchg(s64* p, s64 v) → s64",
                    "原子交换，返回旧值"),
            new Builtin(SYS, "atomicCas", "atomicCas(s64* p, s64 expect, s64 v) → bool",
                    "原子比较交换，返回是否成功"),
            new Builtin(SYS, "atomicLoad", "atomicLoad(s64* p) → s64",
                    "原子读"),
            new Builtin(SYS, "atomicStore", "atomicStore(s64* p, s64 v)",
                    "原子写"),
            new Builtin(SYS, "atomicFence", "atomicFence()",
                    "全屏障（mfence）"),

            // ---------- sys：线程与协程 ----------
            new Builtin(SYS, "spawnThread", "spawnThread(入口函数) → s32",
                    "在 4 槽静态池里启动线程（原型 / 回归用）"),
            new Builtin(SYS, "joinThread", "joinThread(s32 id) → s32",
                    "等待静态池线程结束"),
            new Builtin(SYS, "threadYield", "threadYield() → s32",
                    "让出时间片"),
            new Builtin(SYS, "spawnThreadArg",
                    "spawnThreadArg(入口函数, ThreadSafe arg[, usize stackSize]) → usize",
                    "动态线程；返回句柄，0 为失败"),
            new Builtin(SYS, "joinThreadArg", "joinThreadArg(usize handle) → s32",
                    "等待动态线程结束并释放栈"),
            new Builtin(SYS, "coCreate",
                    "coCreate(入口函数, ThreadSafe arg[, usize stackSize]) → usize",
                    "栈式协程；返回句柄"),
            new Builtin(SYS, "coResume", "coResume(usize handle) → s32",
                    "切到协程，直到它 yield 或结束"),
            new Builtin(SYS, "coYield", "coYield() → s32",
                    "让回主上下文"),
            new Builtin(SYS, "coFree", "coFree(usize handle)",
                    "释放协程栈"),

            // ---------- sys：futex ----------
            new Builtin(SYS, "futexWait", "futexWait(s32* p, s32 expected) → s32",
                    "futex 等待；指针处的值等于 expected 时睡眠"),
            new Builtin(SYS, "futexWaitTimeout",
                    "futexWaitTimeout(s32* p, s32 expected, s32 ms) → s32",
                    "带超时的 futex 等待（毫秒）"),
            new Builtin(SYS, "futexWake", "futexWake(s32* p, s32 n) → s32",
                    "唤醒至多 n 个等待者"));

    private static final List<String> NAMESPACES = List.of(MEMORY, SYS);
    private static final Map<String, List<Builtin>> BY_NAMESPACE;
    private static final Map<String, Builtin> BY_QUALIFIED;

    static {
        Map<String, List<Builtin>> byNamespace = new LinkedHashMap<>();
        for (String namespace : NAMESPACES) {
            byNamespace.put(namespace, new ArrayList<>());
        }
        Map<String, Builtin> byQualified = new LinkedHashMap<>();
        for (Builtin builtin : TABLE) {
            byNamespace.get(builtin.namespace()).add(builtin);
            Builtin previous = byQualified.put(builtin.qualifiedName(), builtin);
            if (previous != null) {
                throw new IllegalStateException("内建重复：" + builtin.qualifiedName());
            }
        }
        byNamespace.replaceAll((namespace, members) -> Collections.unmodifiableList(members));
        BY_NAMESPACE = Collections.unmodifiableMap(byNamespace);
        BY_QUALIFIED = Collections.unmodifiableMap(byQualified);
    }

    private MortiseBuiltins() {
    }

    /** 全部内建命名空间，顺序即补全顺序 */
    public static @NotNull List<String> namespaces() {
        return NAMESPACES;
    }

    /** 是否内建命名空间 */
    public static boolean isNamespace(@Nullable String word) {
        return word != null && NAMESPACES.contains(word);
    }

    /** 某命名空间下的全部内建函数 */
    public static @NotNull List<Builtin> members(@NotNull String namespace) {
        List<Builtin> members = BY_NAMESPACE.get(namespace);
        return members == null ? List.of() : members;
    }

    /** 全部内建函数 */
    public static @NotNull List<Builtin> all() {
        return TABLE;
    }

    /** 按命名空间与名字查内建函数 */
    public static @Nullable Builtin find(@Nullable String namespace, @Nullable String name) {
        if (namespace == null || name == null) return null;
        return BY_QUALIFIED.get(namespace + "::" + name);
    }

    // 光标前的 ns::prefix：补全用，ns 不是内建命名空间时返回 null
    public static @Nullable Qualified qualifiedPrefix(@NotNull CharSequence text, int offset) {
        int end = Math.min(Math.max(offset, 0), text.length());
        int start = end;
        while (start > 0 && isWordChar(text.charAt(start - 1))) start--;
        String namespace = namespaceBefore(text, start);
        if (namespace == null) return null;
        return new Qualified(namespace, text.subSequence(start, end).toString());
    }

    // 名字前是 ns:: 时查内建函数：快速文档与参数提示用
    public static @Nullable Builtin memberAt(@NotNull CharSequence text, int nameStart, int nameEnd) {
        int start = Math.min(Math.max(nameStart, 0), text.length());
        int end = Math.min(Math.max(nameEnd, start), text.length());
        String namespace = namespaceBefore(text, start);
        if (namespace == null) return null;
        return find(namespace, text.subSequence(start, end).toString());
    }

    // 名字后是否紧跟 ::（内建命名空间的概览文档用）
    public static boolean followedByMemberAccess(@NotNull CharSequence text, int nameEnd) {
        int index = Math.min(Math.max(nameEnd, 0), text.length());
        while (index < text.length() && Character.isWhitespace(text.charAt(index))) index++;
        return index + 1 < text.length() && text.charAt(index) == ':' && text.charAt(index + 1) == ':';
    }

    // 位置前的 ns::，ns 是内建命名空间时返回其名
    private static @Nullable String namespaceBefore(@NotNull CharSequence text, int index) {
        int colon = skipWhitespaceBack(text, index);
        if (colon < 2 || text.charAt(colon - 1) != ':' || text.charAt(colon - 2) != ':') return null;
        int nsEnd = skipWhitespaceBack(text, colon - 2);
        int nsStart = nsEnd;
        while (nsStart > 0 && isWordChar(text.charAt(nsStart - 1))) nsStart--;
        if (nsStart >= nsEnd) return null;
        // 多段限定名（pkg.ns::member）不是内建命名空间
        if (nsStart > 0 && text.charAt(nsStart - 1) == '.') return null;
        String namespace = text.subSequence(nsStart, nsEnd).toString();
        return isNamespace(namespace) ? namespace : null;
    }

    private static int skipWhitespaceBack(@NotNull CharSequence text, int index) {
        int cursor = Math.min(Math.max(index, 0), text.length());
        while (cursor > 0 && Character.isWhitespace(text.charAt(cursor - 1))) cursor--;
        return cursor;
    }

    private static boolean isWordChar(char c) {
        return c == '_' || Character.isLetterOrDigit(c);
    }
}
