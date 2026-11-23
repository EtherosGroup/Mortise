/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.settings;

import com.intellij.openapi.application.ApplicationManager;
import com.intellij.openapi.components.PersistentStateComponent;
import com.intellij.openapi.components.Service;
import com.intellij.openapi.components.State;
import com.intellij.openapi.components.Storage;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

/**
 * 插件设置：应用级持久化（mortise.xml）
 * 状态变更由设置页调用 {@link #notifyChanged()} 广播，消费方按需刷新
 */
@Service(Service.Level.APP)
@State(name = "MortiseSettings", storages = @Storage("mortise.xml"))
public final class MortiseSettings implements PersistentStateComponent<MortiseSettings.State> {

    /** 持久化字段；名称即 XML 属性名，改动会丢用户配置 */
    public static final class State {
        public String compilerPath = "";
        public String stdlibPath = "";
        public String nodePath = "";
        public List<String> extraArgs = new ArrayList<>();
        public boolean lspEnabled = true;
        public boolean compilerDiagnostics = true;
        public boolean warnings = false;
        public boolean keywordInlayHints = false;
        /** 声明签名**右侧**显示「N 处引用」（行内提示；从代码镜头上方挪过来，默认开） */
        public boolean referenceCountInlayHints = true;
        public boolean parameterInlayHints = false;
        public int formatLineWidth = 0;
        public boolean alignCaseValues = false;
    }

    /** 设置变更监听 */
    public interface Listener {
        void settingsChanged();
    }

    private final List<Listener> listeners = new CopyOnWriteArrayList<>();
    private State state = new State();

    public static MortiseSettings getInstance() {
        return ApplicationManager.getApplication().getService(MortiseSettings.class);
    }

    @Override
    public @NotNull State getState() {
        return state;
    }

    @Override
    public void loadState(@NotNull State value) {
        state = value == null ? new State() : value;
    }

    public void addListener(@NotNull Listener listener) {
        listeners.add(listener);
    }

    public void removeListener(@NotNull Listener listener) {
        listeners.remove(listener);
    }

    public void notifyChanged() {
        for (Listener listener : listeners) {
            listener.settingsChanged();
        }
    }

    public @Nullable String compilerPath() {
        return blankToNull(state.compilerPath);
    }

    public void setCompilerPath(@Nullable String value) {
        state.compilerPath = value == null ? "" : value.trim();
    }

    public @Nullable String stdlibPath() {
        return blankToNull(state.stdlibPath);
    }

    public void setStdlibPath(@Nullable String value) {
        state.stdlibPath = value == null ? "" : value.trim();
    }

    public @Nullable String nodePath() {
        return blankToNull(state.nodePath);
    }

    public void setNodePath(@Nullable String value) {
        state.nodePath = value == null ? "" : value.trim();
    }

    public List<String> extraArgs() {
        if (state.extraArgs == null) state.extraArgs = new ArrayList<>();
        return state.extraArgs;
    }

    public void setExtraArgs(@NotNull List<String> value) {
        state.extraArgs = new ArrayList<>(value);
    }

    public boolean isLspEnabled() {
        return state.lspEnabled;
    }

    public void setLspEnabled(boolean value) {
        state.lspEnabled = value;
    }

    public boolean isCompilerDiagnostics() {
        return state.compilerDiagnostics;
    }

    public void setCompilerDiagnostics(boolean value) {
        state.compilerDiagnostics = value;
    }

    public boolean isWarnings() {
        return state.warnings;
    }

    public void setWarnings(boolean value) {
        state.warnings = value;
    }

    public boolean isKeywordInlayHints() {
        return state.keywordInlayHints;
    }

    public void setKeywordInlayHints(boolean value) {
        state.keywordInlayHints = value;
    }

    public boolean isReferenceCountInlayHints() {
        return state.referenceCountInlayHints;
    }

    public void setReferenceCountInlayHints(boolean value) {
        state.referenceCountInlayHints = value;
    }

    public boolean isParameterInlayHints() {
        return state.parameterInlayHints;
    }

    public void setParameterInlayHints(boolean value) {
        state.parameterInlayHints = value;
    }

    public int formatLineWidth() {
        return state.formatLineWidth;
    }

    public void setFormatLineWidth(int value) {
        state.formatLineWidth = Math.max(0, value);
    }

    public boolean isAlignCaseValues() {
        return state.alignCaseValues;
    }

    public void setAlignCaseValues(boolean value) {
        state.alignCaseValues = value;
    }

    private static @Nullable String blankToNull(@Nullable String value) {
        if (value == null) return null;
        String trimmed = value.trim();
        return trimmed.isEmpty() ? null : trimmed;
    }
}
