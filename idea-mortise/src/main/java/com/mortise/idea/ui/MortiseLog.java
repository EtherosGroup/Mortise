/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.ui;

import com.intellij.openapi.components.Service;
import com.intellij.openapi.project.Project;
import org.jetbrains.annotations.NotNull;

import java.time.LocalTime;
import java.time.format.DateTimeFormatter;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

/**
 * 「Mortise」输出面板的行缓冲
 *
 * 排障时用户要能直接看到：工具链定位结果、LSP 是否起来、动作执行了什么
 * 保留最近 500 行，面板关闭后清空
 */
@Service(Service.Level.PROJECT)
public final class MortiseLog {

    private static final int MAX_LINES = 500;
    private static final DateTimeFormatter TIME = DateTimeFormatter.ofPattern("HH:mm:ss");

    /** 新行监听 */
    public interface Listener {
        void lineAdded(@NotNull String line);
    }

    private final Deque<String> lines = new ArrayDeque<>();
    private final List<Listener> listeners = new CopyOnWriteArrayList<>();

    public static @NotNull MortiseLog getInstance(@NotNull Project project) {
        return project.getService(MortiseLog.class);
    }

    public void info(@NotNull String message) {
        append("INFO", message);
    }

    public void warn(@NotNull String message) {
        append("WARN", message);
    }

    public void error(@NotNull String message) {
        append("ERROR", message);
    }

    /** 多行内容一次写入：每行前缀相同，便于整段复制 */
    public void block(@NotNull String level, @NotNull String text) {
        for (String line : text.split("\n")) {
            append(level, line);
        }
    }

    public synchronized void clear() {
        lines.clear();
    }

    public synchronized @NotNull List<String> snapshot() {
        return new ArrayList<>(lines);
    }

    public void addListener(@NotNull Listener listener) {
        listeners.add(listener);
    }

    public void removeListener(@NotNull Listener listener) {
        listeners.remove(listener);
    }

    private synchronized void append(@NotNull String level, @NotNull String message) {
        String line = TIME.format(LocalTime.now()) + "  " + level + "  " + message;
        lines.addLast(line);
        while (lines.size() > MAX_LINES) {
            lines.removeFirst();
        }
        for (Listener listener : listeners) {
            listener.lineAdded(line);
        }
    }
}
