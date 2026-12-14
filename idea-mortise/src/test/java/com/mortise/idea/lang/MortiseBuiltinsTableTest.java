/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// 内建命名空间（sys / memory）词表：形状、与 LSP 词表双向一致、编译器侧仍然认识、限定位置解析
//
// 三方对照的意图：Java 表、vscode-mortise 的 BUILTIN_NS_FUNCS、compiler/src/sema.c 的内建表
// 任何一方新增而另两方没跟，用户就会看到「LSP 有、本地没有」或「补全有、编译报未定义」
// 编辑器补全的界面路径见 MortiseBuiltinsTest
public final class MortiseBuiltinsTableTest extends BasePlatformTestCase {

    public void testTableShape() {
        assertFalse("内建命名空间不能为空", MortiseBuiltins.namespaces().isEmpty());
        for (String namespace : MortiseBuiltins.namespaces()) {
            assertFalse("命名空间 " + namespace + " 没有内建函数", MortiseBuiltins.members(namespace).isEmpty());
            for (MortiseBuiltins.Builtin builtin : MortiseBuiltins.members(namespace)) {
                assertEquals(namespace, builtin.namespace());
                assertTrue("签名要带函数名：" + builtin.qualifiedName(),
                        builtin.signature().startsWith(builtin.name() + "("));
                assertFalse("说明不能为空：" + builtin.qualifiedName(), builtin.summary().isBlank());
                assertFalse("说明不带句号：" + builtin.qualifiedName(), builtin.summary().contains("。"));
                assertSame("按限定名要能查回：" + builtin.qualifiedName(),
                        builtin, MortiseBuiltins.find(namespace, builtin.name()));
            }
        }
        assertNull("未知成员应为 null", MortiseBuiltins.find(MortiseBuiltins.SYS, "definitelyNotBuiltin"));
        assertNull("未知命名空间应为 null", MortiseBuiltins.find("nosuchns", "write"));
    }

    public void testLspTableMatchesJavaTable() throws Exception {
        Path repo = locateRepoRoot();
        if (repo == null) {
            System.out.println("[builtins] 跳过：找不到仓库根");
            return;
        }
        Path server = repo.resolve("vscode-mortise/src/lsp/server.js");
        if (!Files.isRegularFile(server)) {
            System.out.println("[builtins] 跳过：找不到 " + server);
            return;
        }
        Map<String, String> lsp = lspBuiltins(Files.readString(server, StandardCharsets.UTF_8));
        assertFalse("LSP 侧没有解析到内建词表", lsp.isEmpty());

        Set<String> expected = new LinkedHashSet<>();
        for (MortiseBuiltins.Builtin builtin : MortiseBuiltins.all()) {
            expected.add(builtin.qualifiedName());
            assertEquals("签名与 LSP 侧不一致：" + builtin.qualifiedName(),
                    builtin.signature(), lsp.get(builtin.qualifiedName()));
        }
        Set<String> missing = new LinkedHashSet<>(lsp.keySet());
        missing.removeAll(expected);
        assertTrue("LSP 侧多出 Java 表没有的内建：" + missing, missing.isEmpty());
    }

    public void testCompilerStillKnowsEveryBuiltin() throws Exception {
        Path repo = locateRepoRoot();
        if (repo == null) return;
        Path compiler = repo.resolve("compiler/build/mortisec");
        if (!Files.isExecutable(compiler)) {
            System.out.println("[builtins] 跳过：找不到可执行的 mortisec（先 make -C compiler）");
            return;
        }
        StringBuilder source = new StringBuilder("package builtins;\n\ns32 main() {\n");
        for (MortiseBuiltins.Builtin builtin : MortiseBuiltins.all()) {
            source.append("    ").append(builtin.qualifiedName()).append("();\n");
        }
        source.append("    return 0;\n}\n");
        List<String> messages = check(compiler, source.toString());
        for (String message : messages) {
            assertFalse("编译器不认识内建：" + message, message.contains("undefined namespace member"));
            assertFalse("编译器不认识内建：" + message, message.contains("unknown atomic operation"));
        }

        // 负例：同一判据要能把不存在的成员认出来，否则上面的断言没有意义
        List<String> negative = check(compiler,
                "package builtins;\n\ns32 main() {\n    sys::definitelyNotBuiltin();\n    return 0;\n}\n");
        boolean flagged = negative.stream().anyMatch(m -> m.contains("undefined namespace member"));
        assertTrue("负例未被编译器识别：" + negative, flagged);
    }

    public void testQualifiedPrefixAndMemberLookup() {
        assertEquals(new MortiseBuiltins.Qualified("sys", "wr"),
                MortiseBuiltins.qualifiedPrefix("sys::wr", 7));
        assertEquals(new MortiseBuiltins.Qualified("memory", ""),
                MortiseBuiltins.qualifiedPrefix("  memory::", 10));
        assertNull("普通成员访问不是内建命名空间",
                MortiseBuiltins.qualifiedPrefix("obj.field", 9));
        assertNull("多段限定名的末段不作内建命名空间",
                MortiseBuiltins.qualifiedPrefix("pkg.sys::wr", 12));

        String call = "s32 main() { sys::write(1, x); }";
        MortiseBuiltins.Builtin write = MortiseBuiltins.memberAt(call, call.indexOf("write"), call.indexOf("write") + 5);
        assertNotNull("sys::write 应查到内建", write);
        assertEquals("write(s32 fd, char[] data[, s32 n]) → ssize", write.signature());
        assertNull("sys::nope 查不到内建", MortiseBuiltins.memberAt("sys::nope()", 5, 9));
        assertNull("没有限定前缀时不查内建", MortiseBuiltins.memberAt("write()", 0, 5));

        assertTrue(MortiseBuiltins.followedByMemberAccess("sys::", 3));
        assertTrue(MortiseBuiltins.followedByMemberAccess("sys ::", 3));
        assertFalse(MortiseBuiltins.followedByMemberAccess("sys = 1", 3));
    }

    // ---------- 辅助 ----------

    private static Path locateRepoRoot() {
        Path dir = Path.of(System.getProperty("user.dir")).toAbsolutePath();
        for (int level = 0; level < 5 && dir != null; level++) {
            if (Files.isDirectory(dir.resolve("compiler"))
                    && Files.isDirectory(dir.resolve("stdlib"))
                    && Files.isDirectory(dir.resolve("idea-mortise"))) {
                return dir;
            }
            dir = dir.getParent();
        }
        return null;
    }

    private static List<String> check(Path compiler, String source) throws Exception {
        Path dir = Files.createTempDirectory("mortise-builtins");
        Path file = dir.resolve("Builtins.mortise");
        Files.writeString(file, source, StandardCharsets.UTF_8);
        ProcessBuilder builder = new ProcessBuilder(compiler.toString(), "--check", "--diagnostics-json",
                file.toString());
        builder.directory(dir.toFile());
        builder.redirectErrorStream(true);
        Process process = builder.start();
        String output = new String(process.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        process.waitFor();
        return diagnostics(output);
    }

    private static List<String> diagnostics(String output) {
        List<String> messages = new ArrayList<>();
        int start = output.indexOf('{');
        if (start < 0) return messages;
        try {
            JsonObject root = JsonParser.parseString(output.substring(start)).getAsJsonObject();
            JsonArray array = root.getAsJsonArray("diagnostics");
            if (array == null) return messages;
            for (JsonElement element : array) {
                if (!element.isJsonObject()) continue;
                JsonElement message = element.getAsJsonObject().get("message");
                if (message != null && !message.isJsonNull()) messages.add(message.getAsString());
            }
        } catch (RuntimeException malformed) {
            messages.add(output);
        }
        return messages;
    }

    // 解析 server.js 的 BUILTIN_NS_FUNCS：返回 限定名 → 签名
    private static Map<String, String> lspBuiltins(String source) {
        Map<String, String> map = new LinkedHashMap<>();
        int start = source.indexOf("const BUILTIN_NS_FUNCS = {");
        if (start < 0) return map;
        int end = source.indexOf("\n};", start);
        if (end < 0) return map;
        String block = source.substring(start, end);
        Pattern namespacePattern = Pattern.compile("(?m)^ {4}([A-Za-z_][A-Za-z0-9_]*): \\{$");
        Matcher namespaces = namespacePattern.matcher(block);
        List<Integer> offsets = new ArrayList<>();
        List<String> names = new ArrayList<>();
        while (namespaces.find()) {
            offsets.add(namespaces.end());
            names.add(namespaces.group(1));
        }
        Pattern entryPattern = Pattern.compile("(?m)^ {8}([A-Za-z_][A-Za-z0-9_]*): \\{ sig: \"([^\"]*)\"");
        for (int i = 0; i < offsets.size(); i++) {
            int from = offsets.get(i);
            int to = i + 1 < offsets.size() ? offsets.get(i + 1) : block.length();
            Matcher entries = entryPattern.matcher(block.substring(from, to));
            while (entries.find()) {
                map.put(names.get(i) + "::" + entries.group(1), entries.group(2));
            }
        }
        return map;
    }
}
