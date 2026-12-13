/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.format;

import com.intellij.formatting.service.FormattingService;
import com.intellij.formatting.service.FormattingServiceUtil;
import com.intellij.openapi.util.TextRange;
import com.intellij.psi.PsiFile;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lang.MortiseFileType;
import com.mortise.idea.lsp.MortiseLspProvider;
import com.mortise.idea.settings.MortiseSettings;

import java.util.List;
import java.util.concurrent.Callable;
import java.util.concurrent.TimeUnit;

// 原生格式化：内置格式化器入口、选区按行、CRLF 与 IDE 格式化服务选择
public final class MortiseFormattingServiceTest extends BasePlatformTestCase {

    private static final MortiseFormatter.Options OPTIONS = new MortiseFormatter.Options(0, false);
    private boolean lspEnabled;

    @Override
    protected void setUp() throws Exception {
        super.setUp();
        MortiseSettings settings = MortiseSettings.getInstance();
        lspEnabled = settings.isLspEnabled();
        settings.setLspEnabled(false);
        MortiseLspProvider.invalidateAvailability();
    }

    @Override
    protected void tearDown() throws Exception {
        MortiseSettings.getInstance().setLspEnabled(lspEnabled);
        MortiseLspProvider.invalidateAvailability();
        super.tearDown();
    }

    public void testFullFormatNormalizesIndent() throws Exception {
        String formatted = offEdt(() -> MortiseFormattingService.formatFull(
                "package demo;\ns32 main(){\nreturn 0;\n}\n", OPTIONS));
        assertTrue("应把 return 缩进 4 格：\n" + formatted, formatted.contains("    return 0;"));
        assertFalse("不应保留顶格 return：\n" + formatted, formatted.contains("\nreturn 0;"));
    }

    public void testRangeFormatOnlyChangesSelectedLines() throws Exception {
        String text = String.join("\n",
                "package demo;",
                "",
                "s32 main() {",
                "s32 x = 1;",
                "s32 y = 2;",
                "return x + y;",
                "}",
                "");
        int start = text.indexOf("s32 x");
        int end = text.indexOf("return");
        String formatted = offEdt(() -> MortiseFormattingService.formatRanges(text,
                List.of(new TextRange(start, end)), OPTIONS));
        assertTrue("选中行应缩进：\n" + formatted, formatted.contains("    s32 x = 1;"));
        assertTrue("选中行应缩进：\n" + formatted, formatted.contains("    s32 y = 2;"));
        assertTrue("选择范围外的 package 行不应改变：\n" + formatted,
                formatted.startsWith("package demo;\n"));
    }

    public void testCrlfPreserved() throws Exception {
        String formatted = offEdt(() -> MortiseFormattingService.formatFull(
                "package demo;\r\ns32 main(){\r\nreturn 0;\r\n}\r\n", OPTIONS));
        assertTrue("应保留 CRLF：\n" + formatted, formatted.contains("\r\n"));
        assertFalse("不应混入单独的 LF：\n" + formatted, formatted.replace("\r\n", "").contains("\n"));
    }

    private static <T> T offEdt(Callable<T> callable) throws Exception {
        return com.intellij.openapi.application.ApplicationManager.getApplication()
                .executeOnPooledThread(callable).get(30, TimeUnit.SECONDS);
    }

    public void testServiceSelectedWhenLspDisabled() {
        PsiFile file = myFixture.configureByText(MortiseFileType.INSTANCE,
                "package demo;\ns32 main(){return 0;}\n");
        FormattingService service = FormattingServiceUtil.findService(file, false, false);
        assertTrue("LSP 关闭时应选中插件格式化服务，实际 " + service.getClass().getName(),
                service instanceof MortiseFormattingService);
        assertTrue(service.canFormat(file));
        assertTrue("应声明显式格式化能力", service.getFeatures().contains(FormattingService.Feature.AD_HOC_FORMATTING));
        assertTrue("应声明片段格式化能力", service.getFeatures().contains(FormattingService.Feature.FORMAT_FRAGMENTS));
    }
}
