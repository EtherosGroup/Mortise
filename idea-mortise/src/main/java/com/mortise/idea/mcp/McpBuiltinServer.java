/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import org.jetbrains.annotations.NotNull;

import java.lang.reflect.Method;
import java.util.Map;

/**
 * IDEA 内置 MCP 服务器状态
 *
 * 读取 com.intellij.mcpserver 的设置与运行状态：端口、开关、运行中、连接地址
 * 反射调用，主插件未安装 MCP 服务器插件时不产生类链接
 */
public final class McpBuiltinServer {

    private static final String SETTINGS_CLASS = "com.intellij.mcpserver.settings.McpServerSettings";
    private static final String SERVICE_CLASS = "com.intellij.mcpserver.impl.McpServerService";

    private McpBuiltinServer() {
    }

    /** 状态 JSON */
    public static @NotNull String describeJson() {
        return McpJson.stringify(describe());
    }

    /** 状态字段；插件未安装时返回空表 */
    public static @NotNull Map<String, Object> describe() {
        Boolean enabled = enabled();
        Integer configuredPort = configuredPort();
        Boolean running = running();
        Integer port = port();
        String streamUrl = streamUrl();
        Map<String, Object> value = McpJson.object();
        value.put("available", enabled != null);
        if (enabled != null) value.put("enabled", enabled);
        if (configuredPort != null) value.put("configuredPort", configuredPort);
        if (running != null) value.put("running", running);
        if (port != null && port > 0) value.put("port", port);
        if (streamUrl != null && !streamUrl.isEmpty()) value.put("streamUrl", streamUrl);
        return value;
    }

    // ---------- 设置 ----------

    private static @org.jetbrains.annotations.Nullable Boolean enabled() {
        Object state = state();
        Object value = invoke(state, "getEnableMcpServer");
        return value instanceof Boolean flag ? flag : null;
    }

    private static @org.jetbrains.annotations.Nullable Integer configuredPort() {
        Object state = state();
        Object value = invoke(state, "getMcpServerPort");
        return value instanceof Number number ? number.intValue() : null;
    }

    private static @org.jetbrains.annotations.Nullable Object state() {
        Object settings = settings();
        return settings == null ? null : invoke(settings, "getState");
    }

    private static @org.jetbrains.annotations.Nullable Object settings() {
        try {
            Class<?> type = Class.forName(SETTINGS_CLASS);
            Method getInstance = type.getMethod("getInstance");
            return getInstance.invoke(null);
        } catch (Throwable throwable) {
            return null;
        }
    }

    // ---------- 服务 ----------

    private static @org.jetbrains.annotations.Nullable Boolean running() {
        Object value = invoke(service(), "isRunning");
        return value instanceof Boolean flag ? flag : null;
    }

    private static @org.jetbrains.annotations.Nullable Integer port() {
        Object value = invoke(service(), "getPort");
        return value instanceof Number number ? number.intValue() : null;
    }

    private static @org.jetbrains.annotations.Nullable String streamUrl() {
        Object value = invoke(service(), "getServerStreamUrl");
        return value instanceof String text ? text : null;
    }

    private static @org.jetbrains.annotations.Nullable Object service() {
        try {
            Class<?> type = Class.forName(SERVICE_CLASS);
            Object companion = type.getField("Companion").get(null);
            Method getInstance = companion.getClass().getMethod("getInstance");
            return getInstance.invoke(companion);
        } catch (Throwable throwable) {
            return null;
        }
    }

    private static @org.jetbrains.annotations.Nullable Object invoke(@org.jetbrains.annotations.Nullable Object target,
                                                                      @NotNull String method) {
        if (target == null) return null;
        try {
            return target.getClass().getMethod(method).invoke(target);
        } catch (Throwable throwable) {
            return null;
        }
    }
}
