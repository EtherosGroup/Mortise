/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.stream.Stream;

// 测试用标准库夹具
//
// 补全与索引测试不依赖仓库里的真实标准库（内容会变、路径依赖工作区）
// 这里造一份最小标准库：Map / MapEntry / Matrix（前缀 Ma）与 IntHashMap / IntMap（驼峰 IM），
// 各自带 package + library namespace，用来断言跨单元补全与自动 import 的完整链路
final class MortiseSymbolsTestSupport {

    private MortiseSymbolsTestSupport() {
    }

    static Path createStdlib() throws IOException {
        Path root = Files.createTempDirectory("mortise-test-stdlib-");
        Path util = Files.createDirectories(root.resolve("util"));
        Files.writeString(util.resolve("map.mortise"), String.join("\n",
                "package demo.util;",
                "",
                "library namespace map;",
                "",
                "public class Map<K, V> {",
                "    public K[] keys;",
                "    public usize count;",
                "",
                "    public Map(s32 capacity) {",
                "        this.count = 0;",
                "    }",
                "",
                "    public usize size() { return this.count; }",
                "}",
                "",
                "public class MapEntry {",
                "    public s32 key;",
                "}",
                ""), StandardCharsets.UTF_8);
        Files.writeString(util.resolve("hashmap.mortise"), String.join("\n",
                "package demo.util;",
                "",
                "library namespace hashmap;",
                "",
                "public class IntHashMap {",
                "    public s32 count;",
                "}",
                "",
                "public class IntMap {",
                "    public s32 count;",
                "}",
                "",
                "public class IntHashSet {",
                "    public s32 count;",
                "}",
                ""), StandardCharsets.UTF_8);
        Files.writeString(util.resolve("matrix.mortise"), String.join("\n",
                "package demo.util;",
                "",
                "library namespace matrix;",
                "",
                "public class Matrix {",
                "    public s32 rows;",
                "}",
                ""), StandardCharsets.UTF_8);
        return root;
    }

    static void deleteRecursively(Path root) {
        if (root == null) return;
        try (Stream<Path> stream = Files.walk(root)) {
            stream.sorted(Comparator.reverseOrder()).forEach(path -> {
                try {
                    Files.deleteIfExists(path);
                } catch (IOException ignored) {
                    // 清理失败不影响断言
                }
            });
        } catch (IOException ignored) {
            // 清理失败不影响断言
        }
    }
}
