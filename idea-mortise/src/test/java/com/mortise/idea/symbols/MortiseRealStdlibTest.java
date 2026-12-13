/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.symbols;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.settings.MortiseSettings;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

// 真实标准库上的用户故事：输入 Ma 能搜到 Map，IM 驼峰命中 IntHashMap
//
// 与夹具测试互补：这里用仓库里真实的 stdlib/mortise（56 个公开类型）
// 覆盖「标准库布局变了 / 工具链定位变了」这类只有真实数据才暴露的问题
// 找不到仓库根或标准库时跳过（CI 里仓库总是完整的）
public final class MortiseRealStdlibTest extends BasePlatformTestCase {

    private String previousStdlib;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        previousStdlib = MortiseSettings.getInstance().stdlibPath();
    }

    @Override
    protected void tearDown() throws Exception {
        try {
            MortiseSettings settings = MortiseSettings.getInstance();
            settings.setStdlibPath(previousStdlib);
            settings.notifyChanged();
        } finally {
            super.tearDown();
        }
    }

    public void testRealStdlibMapIsOfferedForPrefixMa() throws Exception {
        Path stdlib = configureRealStdlib();
        if (stdlib == null) return;
        List<MortiseSymbolCompletion.Candidate> candidates = candidates("    Ma");
        MortiseSymbolCompletion.Candidate map = find(candidates, "Map");
        assertNotNull("真实标准库的 Map 未进候选：" + names(candidates), map);
        assertEquals("mortise.util.map", map.symbol().unitPath());
        assertTrue("标准库类型应附自动 import", map.autoImport());
    }

    public void testRealStdlibCamelHump() throws Exception {
        Path stdlib = configureRealStdlib();
        if (stdlib == null) return;
        List<MortiseSymbolCompletion.Candidate> candidates = candidates("    IM");
        assertTrue("IM 应驼峰命中真实标准库的 IntHashMap：" + names(candidates),
                contains(candidates, "IntHashMap"));
    }

    public void testRealStdlibGenericContainerForPrefixAr() throws Exception {
        Path stdlib = configureRealStdlib();
        if (stdlib == null) return;
        List<MortiseSymbolCompletion.Candidate> candidates = candidates("    Ar");
        assertTrue("Ar 应命中真实标准库的 ArrayList：" + names(candidates),
                contains(candidates, "ArrayList"));
        MortiseSymbolCompletion.Candidate list = find(candidates, "ArrayList");
        assertNotNull(list);
        assertEquals("mortise.util.list", list.symbol().unitPath());
    }

    // 驼峰不漏配相邻单词：Ma 命中 Map，不命中 MutexGuard
    public void testCamelMatchDoesNotLeakAcrossWords() throws Exception {
        Path stdlib = configureRealStdlib();
        if (stdlib == null) return;
        List<MortiseSymbolCompletion.Candidate> candidates = candidates("    Ma");
        assertTrue("Ma 应命中 Map：" + names(candidates), contains(candidates, "Map"));
        assertFalse("Ma 不应跨词命中 MutexGuard：" + names(candidates), contains(candidates, "MutexGuard"));
    }

    // 工程内库单元与真实标准库同时可见
    public void testProjectLibraryAndRealStdlibTogether() throws Exception {
        Path stdlib = configureRealStdlib();
        if (stdlib == null) return;
        myFixture.addFileToProject("lib/local.mortise", String.join("\n",
                "package demo.local;",
                "",
                "library namespace api;",
                "",
                "public class LocalWidget {",
                "}",
                ""));
        List<MortiseSymbolCompletion.Candidate> wi = candidates("    Lo");
        assertTrue("工程库单元的 LocalWidget 应可见：" + names(wi), contains(wi, "LocalWidget"));
        List<MortiseSymbolCompletion.Candidate> ma = candidates("    Ma");
        assertTrue("同一次补全里真实标准库的 Map 也应可见", contains(ma, "Map"));
    }

    // 标准库符号的快速文档：当前文件里没有声明，走工程/标准库索引
    public void testStdlibSymbolHasDocumentation() throws Exception {
        Path stdlib = configureRealStdlib();
        if (stdlib == null) return;
        String text = String.join("\n",
                "package demo.app;",
                "",
                "s32 main() {",
                "    Map m = null;",
                "    return 0;",
                "}",
                "");
        com.intellij.psi.PsiFile file = myFixture.configureByText(com.mortise.idea.lang.MortiseFileType.INSTANCE, text);
        com.intellij.psi.PsiElement element = file.findElementAt(text.indexOf("Map"));
        String doc = new com.mortise.idea.lang.MortiseDocumentationProvider().generateDoc(element, null);
        assertNotNull("标准库 Map 应有快速文档", doc);
        assertTrue("文档应含 Map：" + doc, doc.contains("Map"));
        assertTrue("文档应含单元路径：" + doc, doc.contains("mortise.util.map"));
    }

    // ---------- 辅助 ----------

    private Path configureRealStdlib() {
        Path repo = locateRepoRoot();
        if (repo == null) {
            System.out.println("[real-stdlib] 跳过：找不到仓库根");
            return null;
        }
        Path stdlib = repo.resolve("stdlib/mortise");
        if (!Files.isDirectory(stdlib)) {
            System.out.println("[real-stdlib] 跳过：找不到 " + stdlib);
            return null;
        }
        MortiseSettings settings = MortiseSettings.getInstance();
        settings.setStdlibPath(stdlib.toString());
        settings.notifyChanged();
        return stdlib;
    }

    private List<MortiseSymbolCompletion.Candidate> candidates(String tail) {
        String text = String.join("\n",
                "package demo.app;",
                "",
                "s32 main() {",
                tail,
                "    return 0;",
                "}",
                "");
        int caret = text.indexOf(tail) + tail.length();
        return MortiseSymbolCompletion.candidates(getProject(), text, "App.mortise", caret, tail.trim());
    }

    private static boolean contains(List<MortiseSymbolCompletion.Candidate> candidates, String name) {
        return find(candidates, name) != null;
    }

    private static MortiseSymbolCompletion.Candidate find(List<MortiseSymbolCompletion.Candidate> candidates,
                                                          String name) {
        for (MortiseSymbolCompletion.Candidate candidate : candidates) {
            if (candidate.symbol().name().equals(name)) return candidate;
        }
        return null;
    }

    private static String names(List<MortiseSymbolCompletion.Candidate> candidates) {
        StringBuilder builder = new StringBuilder();
        for (MortiseSymbolCompletion.Candidate candidate : candidates) {
            if (builder.length() > 0) builder.append(", ");
            builder.append(candidate.symbol().name());
            if (builder.length() > 500) break;
        }
        return builder.toString();
    }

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
}