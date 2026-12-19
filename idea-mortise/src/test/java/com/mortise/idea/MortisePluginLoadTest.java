/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.ide.plugins.IdeaPluginDescriptor;
import com.intellij.ide.plugins.PluginManager;
import com.intellij.openapi.extensions.PluginId;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import com.mortise.idea.lang.MortiseFileType;
import com.mortise.idea.lang.MortiseLanguage;
import com.mortise.idea.settings.MortiseSettings;

// 插件装载冒烟：真实 IDE 环境里加载插件，验证语言、文件类型与设置服务
// 覆盖 plugin.xml 写错、EP 实现类缺失、服务注册失败
public final class MortisePluginLoadTest extends BasePlatformTestCase {

    public void testPluginRegistered() {
        IdeaPluginDescriptor descriptor = PluginManager.getPlugin(PluginId.getId(MortisePlugin.PLUGIN_ID));
        assertNotNull("插件未注册", descriptor);
        assertEquals(MortisePlugin.PLUGIN_ID, descriptor.getPluginId().getIdString());
    }

    public void testLanguageAndFileType() {
        assertEquals("mortise", MortiseLanguage.INSTANCE.getID());
        assertEquals("mortise", MortiseFileType.INSTANCE.getDefaultExtension());
        assertEquals("Mortise", MortiseFileType.INSTANCE.getName());
    }

    public void testFileTypeIconSize() {
        // 文件树按图标固有尺寸绘制，16px 网格的图标必须是 16x16
        // headless 下平台按 1x1 占位图标返回尺寸，固有尺寸由 tools/check-icon.mjs 覆盖
        if (java.awt.GraphicsEnvironment.isHeadless()) {
            System.out.println("[icon] 跳过：headless 环境拿不到图标固有尺寸");
            return;
        }
        assertEquals("文件类型图标宽度必须是 16", 16, MortiseIcons.FILE.getIconWidth());
        assertEquals("文件类型图标高度必须是 16", 16, MortiseIcons.FILE.getIconHeight());
    }

    public void testLiveTemplatesRegistered() {
        // 片段来自 liveTemplates/Mortise.xml：模板集真被平台加载，分组与数量对得上
        com.intellij.codeInsight.template.impl.TemplateSettings settings =
                com.intellij.codeInsight.template.impl.TemplateSettings.getInstance();
        com.intellij.codeInsight.template.impl.TemplateImpl packageTemplate =
                settings.getTemplate("package", "Mortise");
        assertNotNull("Mortise 的 package 片段未加载", packageTemplate);
        assertTrue("片段正文应为包声明", packageTemplate.getString().startsWith("package "));

        com.intellij.codeInsight.template.impl.TemplateImpl classTemplate =
                settings.getTemplate("class", "Mortise");
        assertNotNull("Mortise 的 class 片段未加载", classTemplate);
        assertTrue("class 片段正文应含类声明", classTemplate.getString().contains("class "));

        int mortiseTemplates = 0;
        for (com.intellij.codeInsight.template.impl.TemplateImpl template : settings.getTemplates()) {
            if ("Mortise".equals(template.getGroupName())) mortiseTemplates++;
        }
        assertTrue("Mortise 片段数应不少于 27，实际 " + mortiseTemplates, mortiseTemplates >= 27);
    }

    public void testTemplateContextIsMortiseOnly() {
        com.mortise.idea.lang.MortiseTemplateContextType context = new com.mortise.idea.lang.MortiseTemplateContextType();
        assertEquals("MORTISE", context.getContextId());
        assertEquals("Mortise", context.getPresentableName());
    }

    public void testIndentOptions() {
        // 缩进默认值：4 空格、不用制表符
        com.intellij.psi.codeStyle.CommonCodeStyleSettings.IndentOptions options =
                com.intellij.psi.codeStyle.CodeStyleSettingsManager.getSettings(getProject())
                        .getIndentOptions(MortiseFileType.INSTANCE);
        assertNotNull("Mortise 文件类型没有缩进配置", options);
        assertEquals("缩进宽度应为 4", 4, options.INDENT_SIZE);
        assertFalse("默认不用制表符", options.USE_TAB_CHARACTER);
        assertEquals("制表宽度应为 4", 4, options.TAB_SIZE);
    }

    public void testSettingsService() {
        MortiseSettings settings = MortiseSettings.getInstance();
        assertNotNull("设置服务未注册", settings);
        assertTrue(settings.isLspEnabled());
        assertNotNull(settings.getState());
    }

    public void testFileTypeRegistered() {
        // 按扩展名反查文件类型注册，不创建文档，headless 与有头环境都成立
        com.intellij.openapi.fileTypes.FileTypeManager manager =
                com.intellij.openapi.fileTypes.FileTypeManager.getInstance();
        for (String extension : MortisePlugin.EXTENSIONS) {
            com.intellij.openapi.fileTypes.FileType type = manager.getFileTypeByExtension(extension);
            assertEquals("扩展名 ." + extension + " 未映射到 Mortise 文件类型",
                    MortiseFileType.INSTANCE, type);
        }
    }
}
