/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.command.WriteCommandAction;
import com.intellij.openapi.editor.Editor;
import com.intellij.openapi.util.Computable;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;
import com.mortise.idea.symbols.MortiseSymbol;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.concurrent.Callable;

// 编译器缺失符号的一键 import：诊断文本解析、标准库索引解析与真实文档插入
public final class MortiseImportIntentionTest extends BasePlatformTestCase {

    private String previousStdlib;
    private String previousCompiler;
    private boolean lspEnabled;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        lspEnabled = MortiseSettings.getInstance().isLspEnabled();
        MortiseSettings.getInstance().setLspEnabled(false);
        MortiseLspProvider.invalidateAvailability();
        previousStdlib = MortiseSettings.getInstance().stdlibPath();
        previousCompiler = MortiseSettings.getInstance().compilerPath();
        Path repo = locateRepo();
        if (repo != null) {
            Path stdlib = repo.resolve("stdlib/mortise");
            if (Files.isDirectory(stdlib)) {
                MortiseSettings.getInstance().setStdlibPath(stdlib.toString());
            }
            Path compiler = repo.resolve("compiler/build/mortisec");
            if (Files.isRegularFile(compiler)) {
                MortiseSettings.getInstance().setCompilerPath(compiler.toString());
            }
            MortiseSettings.getInstance().notifyChanged();
            com.mortise.idea.toolchain.ToolchainStatus.invalidate();
        }
    }

    @Override
    protected void tearDown() throws Exception {
        try {
            MortiseSettings.getInstance().setStdlibPath(previousStdlib);
            MortiseSettings.getInstance().setCompilerPath(previousCompiler);
            MortiseSettings.getInstance().setLspEnabled(lspEnabled);
            MortiseSettings.getInstance().notifyChanged();
            com.mortise.idea.toolchain.ToolchainStatus.invalidate();
            MortiseLspProvider.invalidateAvailability();
        } finally {
            super.tearDown();
        }
    }

    public void testMissingNameParsing() {
        assertEquals("Map", MortiseImportIntention.missingName("sema error: line 1 col 1: unknown type 'Map'"));
        assertEquals("println", MortiseImportIntention.missingName("undefined function 'println'"));
        assertNull(MortiseImportIntention.missingName("expected punctuation"));
    }

    public void testResolveStdlibType() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE,
                "package demo;\n\ns32 main() { Map m = null; return 0; }\n");
        MortiseSymbol symbol = MortiseImportIntention.resolve(file, "unknown type 'Map'");
        assertNotNull("应能解析标准库 Map", symbol);
        assertEquals("mortise.util.map", symbol.unitPath());
    }

    public void testResolveUnknownReturnsNull() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE,
                "package demo;\n\ns32 main() { Missing m = null; return 0; }\n");
        assertNull(MortiseImportIntention.resolve(file, "unknown type 'Missing'"));
    }

    public void testIntentionInsertsImport() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE,
                "package demo;\n\ns32 main() { Map m = null; return 0; }\n");
        MortiseSymbol symbol = MortiseImportIntention.resolve(file, "unknown type 'Map'");
        assertNotNull(symbol);
        MortiseImportIntention intention = new MortiseImportIntention(symbol);
        Editor editor = myFixture.getEditor();
        assertTrue("intention 应可用", intention.isAvailable(getProject(), editor, file));
        WriteCommandAction.runWriteCommandAction(getProject(), (Computable<Void>) () -> {
            intention.invoke(getProject(), editor, file);
            return null;
        });
        assertTrue("应插入标准库 import：\n" + editor.getDocument().getText(),
                editor.getDocument().getText().contains("import mortise.util.map::Map;"));
    }

    public void testCompilerDiagnosticResolvesImport() throws Exception {
        String text = "package demo;\n\ns32 main() { Map m = null; return 0; }\n";
        Path dir = Files.createTempDirectory("mortise-import-test-");
        Path source = dir.resolve("App.mortise");
        Files.writeString(source, text);
        try {
            com.mortise.idea.toolchain.CompilerRunner.Result result = offEdt(
                    () -> com.mortise.idea.toolchain.CompilerRunner.checkText(null, source, text, false));
            com.mortise.idea.toolchain.Diagnostics.Report report =
                    com.mortise.idea.toolchain.Diagnostics.parse(result.stdout());
            assertNotNull("应解析出诊断 JSON：" + result.stdout() + result.stderr(), report);
            String message = report.diagnostics().stream()
                    .map(com.mortise.idea.toolchain.Diagnostics.Diagnostic::message)
                    .filter(m -> m.contains("Map"))
                    .findFirst().orElse(null);
            assertNotNull("诊断应提到未知类型 Map：" + report.diagnostics(), message);
            PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE, text);
            assertNotNull("诊断文本应能解析到可 import 的符号", MortiseImportIntention.resolve(file, message));
        } finally {
            Files.deleteIfExists(source);
            Files.deleteIfExists(dir);
        }
    }

    private static <T> T offEdt(Callable<T> callable) throws Exception {
        return com.intellij.openapi.application.ApplicationManager.getApplication()
                .executeOnPooledThread(callable).get(30, java.util.concurrent.TimeUnit.SECONDS);
    }

    private static Path locateRepo() {
        Path path = Paths.get("").toAbsolutePath();
        while (path != null) {
            if (Files.isRegularFile(path.resolve("mortise-spec.md"))) return path;
            path = path.getParent();
        }
        return null;
    }
}
