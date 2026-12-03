/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;
import java.util.TreeSet;
import java.util.stream.Stream;

// 扫描器与编译器的对照测试：逐文件比较顶层声明（名称 / 种类 / 枚举常量）
//
// 补全用的扫描器是编译器解析规则的手写副本，风险是随语言演进漂移：
// 编译器新增一种声明形态而扫描器没跟上时，补全少给符号且不报错
// 这里直接拿 `mortisec --symbols-json` 对整棵标准库逐文件比对，名字或种类不一致即失败
// 找不到编译器时跳过（CI 里先 `make -C compiler`）
public final class MortiseScannerParityTest extends BasePlatformTestCase {

    // 对照文件数上限：整棵标准库 40 左右，留余量
    private static final int MAX_FILES = 200;

    public void testTopLevelDeclarationsMatchCompilerOnStdlib() throws Exception {
        Path repo = locateRepoRoot();
        if (repo == null) {
            System.out.println("[parity] 跳过：找不到仓库根");
            return;
        }
        Path compiler = repo.resolve("compiler/build/mortisec");
        if (!Files.isExecutable(compiler)) {
            System.out.println("[parity] 跳过：找不到可执行的 mortisec（先 make -C compiler）");
            return;
        }
        List<Path> stdlib = listMortiseFiles(repo.resolve("stdlib/mortise"));
        assertFalse("标准库目录里没有 .mortise 文件", stdlib.isEmpty());
        int compared = 0;
        for (Path file : stdlib) {
            String source = Files.readString(file, StandardCharsets.UTF_8);
            MortiseFileScan scan = MortiseSourceScanner.scan(source, file.toString(), MortiseSymbol.Origin.STDLIB);
            Set<String> ours = describe(scan);
            Set<String> theirs = compilerSymbols(compiler, file);
            if (theirs == null) {
                fail("编译器解析失败：" + file);
            }
            assertEquals("顶层声明与编译器不一致：" + repo.relativize(file), theirs, ours);
            compared++;
        }
        // 示例程序同样对照：标准库之外的声明形态（顶层函数 / main 之外的入口）也覆盖
        for (Path file : listMortiseFiles(repo.resolve("examples"))) {
            String source = Files.readString(file, StandardCharsets.UTF_8);
            MortiseFileScan scan = MortiseSourceScanner.scan(source, file.toString(), MortiseSymbol.Origin.PROJECT);
            Set<String> theirs = compilerSymbols(compiler, file);
            if (theirs == null) {
                System.out.println("[parity] 跳过无法解析的示例：" + repo.relativize(file));
                continue;
            }
            assertEquals("顶层声明与编译器不一致：" + repo.relativize(file), theirs, describe(scan));
            compared++;
        }
        assertTrue("对照文件数应大于 0", compared > 0);
        System.out.println("[parity] 对照 " + compared + " 个文件（标准库 + 示例），顶层声明一致");
    }

    // ---------- 解析器真相 ----------

    private static Set<String> compilerSymbols(Path compiler, Path file) throws Exception {
        List<String> command = new ArrayList<>();
        command.add(compiler.toString());
        command.add("--symbols-json");
        command.add(file.toString());
        ProcessBuilder builder = new ProcessBuilder(command);
        builder.directory(file.getParent().toFile());
        builder.redirectErrorStream(false);
        Process process = builder.start();
        String stdout;
        String stderr;
        try (InputStream out = process.getInputStream(); InputStream err = process.getErrorStream()) {
            stdout = new String(out.readAllBytes(), StandardCharsets.UTF_8);
            stderr = new String(err.readAllBytes(), StandardCharsets.UTF_8);
        }
        int code = process.waitFor();
        if (code != 0 || stdout.isBlank()) return null;
        JsonObject root;
        try {
            root = JsonParser.parseString(stdout).getAsJsonObject();
        } catch (RuntimeException broken) {
            return null;
        }
        Set<String> result = new TreeSet<>();
        Path target = file.toAbsolutePath().normalize();
        for (JsonElement element : root.getAsJsonArray("symbols")) {
            JsonObject symbol = element.getAsJsonObject();
            // --symbols-json 会把 import 闭包里的其它文件的符号一起列出（实测 hmac 会带上 hash 的全部函数）
            // 只比较本文件的符号
            String symbolFile = string(symbol, "file");
            if (!symbolFile.isEmpty()) {
                Path declared = file.toAbsolutePath().getFileSystem().getPath(symbolFile).toAbsolutePath().normalize();
                if (!declared.equals(target)) continue;
            }
            String kind = string(symbol, "kind");
            String name = string(symbol, "name");
            String container = symbol.has("container") && !symbol.get("container").isJsonNull()
                    ? symbol.get("container").getAsString() : "";
            if ("enumConstant".equals(kind)) {
                result.add("enumConstant:" + container + "." + name);
                continue;
            }
            if (!container.isEmpty()) continue;
            String mapped = switch (kind) {
                case "class", "abstractClass", "interface", "enum", "annotation", "function" -> kind;
                default -> "";
            };
            if (!mapped.isEmpty()) result.add(mapped + ":" + name);
        }
        return result;
    }

    private static String string(JsonObject object, String key) {
        return object.has(key) && !object.get(key).isJsonNull() ? object.get(key).getAsString() : "";
    }

    // ---------- 扫描器输出 ----------

    private static Set<String> describe(MortiseFileScan scan) {
        Set<String> result = new TreeSet<>();
        for (MortiseSymbol symbol : scan.declarations()) {
            String kind = switch (symbol.kind()) {
                case CLASS -> "class";
                case ABSTRACT_CLASS -> "abstractClass";
                case INTERFACE -> "interface";
                case ENUM -> "enum";
                case ANNOTATION -> "annotation";
                case FUNCTION -> "function";
                case ENUM_CONSTANT -> "enumConstant";
                default -> "";
            };
            if (kind.isEmpty()) continue;
            if ("enumConstant".equals(kind)) result.add("enumConstant:" + symbol.container() + "." + symbol.name());
            else result.add(kind + ":" + symbol.name());
        }
        return result;
    }

    // ---------- 定位 ----------

    private static Path locateRepoRoot() {
        String configured = System.getProperty("mortise.repoRoot");
        if (configured != null && !configured.isBlank()) {
            Path path = Path.of(configured);
            if (isRepoRoot(path)) return path;
        }
        Path dir = Path.of(System.getProperty("user.dir")).toAbsolutePath();
        for (int level = 0; level < 5 && dir != null; level++) {
            if (isRepoRoot(dir)) return dir;
            dir = dir.getParent();
        }
        return null;
    }

    private static boolean isRepoRoot(Path path) {
        return path != null
                && Files.isDirectory(path.resolve("compiler"))
                && Files.isDirectory(path.resolve("stdlib"))
                && Files.isDirectory(path.resolve("idea-mortise"));
    }

    private static List<Path> listMortiseFiles(Path root) throws IOException {
        List<Path> files = new ArrayList<>();
        if (!Files.isDirectory(root)) return files;
        try (Stream<Path> stream = Files.walk(root)) {
            stream.filter(Files::isRegularFile)
                    .filter(path -> path.getFileName().toString().endsWith(".mortise"))
                    .sorted()
                    .limit(MAX_FILES)
                    .forEach(files::add);
        }
        return files;
    }
}