/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.run;

import com.intellij.execution.RunManager;
import com.intellij.execution.configurations.ConfigurationTypeUtil;
import com.intellij.openapi.project.Project;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

/**
 * 运行配置：类型可解析、字段可持久化、编译参数与程序参数组装正确
 *
 * 编译与执行本身由 check-mcp / check-lsp 覆盖；这里守的是 IDE 侧配置逻辑
 */
public final class MortiseRunConfigurationTest extends BasePlatformTestCase {

    public void testConfigurationTypeRegistered() {
        MortiseRunConfigurationType type =
                ConfigurationTypeUtil.findConfigurationType(MortiseRunConfigurationType.class);
        assertNotNull("运行配置类型未注册", type);
        assertEquals(MortiseRunConfigurationType.ID, type.getId());
        assertEquals("Mortise 程序", type.getDisplayName());
        assertTrue("应有一个工厂", type.getConfigurationFactories().length >= 1);
    }

    public void testTemplateConfigurationCreates() {
        Project project = getProject();
        RunManager runManager = RunManager.getInstance(project);
        MortiseRunConfiguration configuration = (MortiseRunConfiguration) runManager
                .createConfiguration("demo", MortiseRunConfigurationType.factory()).getConfiguration();
        assertNotNull(configuration);
        assertEquals(project, configuration.getProject());
        assertNotNull("缺设置页", configuration.getConfigurationEditor());
    }

    public void testMainFileResolutionRelativeToProject() {
        Path projectRoot = projectRoot();
        MortiseRunConfiguration configuration = newConfiguration();
        configuration.getOptions().setMainFile("src/main/demo.mor");
        Path resolved = configuration.resolveMainFile(configuration.getOptions().getMainFile());
        assertNotNull(resolved);
        assertTrue("相对路径应按项目根解析：" + resolved, resolved.startsWith(projectRoot));
        assertTrue(resolved.endsWith("demo.mor"));

        Path absolute = projectRoot.resolve("abs.mor");
        configuration.getOptions().setMainFile(absolute.toString());
        assertEquals(absolute, configuration.resolveMainFile(absolute.toString()));
    }

    public void testCompilerArgumentsFromOptions() {
        MortiseRunConfiguration configuration = newConfiguration();
        MortiseRunConfigurationOptions options = configuration.getOptions();
        assertTrue("默认应包含 --elf", configuration.compilerArguments().contains("--elf"));
        assertFalse("默认不带 -g", configuration.compilerArguments().contains("-g"));

        options.setDebug(true);
        options.setBoundsCheck(true);
        options.setCheckLeaks(true);
        options.setNilCheck(true);
        options.setWarnings(true);
        options.setNoGc(true);
        options.setNoIcf(true);
        options.setHeapSize("2097152");
        List<String> args = configuration.compilerArguments();
        assertTrue(args.contains("--elf"));
        assertTrue(args.contains("-g"));
        assertTrue(args.contains("--bounds-check"));
        assertTrue(args.contains("--check-leaks"));
        assertTrue(args.contains("--nil-check"));
        assertTrue(args.contains("--warnings"));
        assertTrue(args.contains("--no-gc"));
        assertTrue(args.contains("--no-icf"));
        int heapIndex = args.indexOf("--heap-size");
        assertTrue("应带堆大小", heapIndex >= 0);
        assertEquals("2097152", args.get(heapIndex + 1));
    }

    public void testProgramArgumentSplitting() {
        assertEquals(List.of(), MortiseRunConfiguration.splitArguments(""));
        assertEquals(List.of("a", "b"), MortiseRunConfiguration.splitArguments(" a  b "));
        assertEquals(List.of("a b", "c"), MortiseRunConfiguration.splitArguments("\"a b\" c"));
        assertEquals(List.of("a b", "c"), MortiseRunConfiguration.splitArguments("'a b' c"));
        assertEquals(List.of("a", "b c"), MortiseRunConfiguration.splitArguments("a \"b c\""));
        assertEquals(List.of("--flag=1"), MortiseRunConfiguration.splitArguments("--flag=1"));
    }

    public void testOptionsPersistThroughExternalization() throws Exception {
        MortiseRunConfiguration configuration = newConfiguration();
        MortiseRunConfigurationOptions options = configuration.getOptions();
        options.setMainFile("demo/app.mor");
        options.setProgramArgs("--verbose \"a b\"");
        options.setWorkingDirectory("build/run");
        options.setHeapSize("524288");
        options.setDebug(true);
        options.setBoundsCheck(true);
        options.setCheckLeaks(true);
        options.setNilCheck(true);
        options.setWarnings(true);
        options.setNoGc(true);
        options.setNoIcf(true);

        org.jdom.Element element = new org.jdom.Element("configuration");
        configuration.writeExternal(element);
        String xml = new org.jdom.output.XMLOutputter().outputString(element);

        MortiseRunConfiguration restored = newConfiguration();
        restored.readExternal(element);
        MortiseRunConfigurationOptions read = restored.getOptions();
        assertEquals("demo/app.mor", read.getMainFile());
        assertEquals("--verbose \"a b\"", read.getProgramArgs());
        assertEquals("build/run", read.getWorkingDirectory());
        assertEquals("524288", read.getHeapSize());
        assertTrue("debug 应持久化：" + xml, read.isDebug());
        assertTrue(read.isBoundsCheck());
        assertTrue(read.isCheckLeaks());
        assertTrue(read.isNilCheck());
        assertTrue(read.isWarnings());
        assertTrue(read.isNoGc());
        assertTrue(read.isNoIcf());
    }

    public void testSuggestedNameFromMainFile() {
        MortiseRunConfiguration configuration = newConfiguration();
        configuration.getOptions().setMainFile("a/b/hello.mor");
        assertEquals("hello", configuration.suggestedName());
        configuration.getOptions().setMainFile("a/b/tool.mortise");
        assertEquals("tool", configuration.suggestedName());
    }

    public void testCheckConfigurationRejectsMissingMainFile() {
        MortiseRunConfiguration configuration = newConfiguration();
        configuration.getOptions().setMainFile("");
        try {
            configuration.checkConfiguration();
            fail("未指定入口文件时应报错");
        } catch (com.intellij.execution.configurations.RuntimeConfigurationException expected) {
            assertTrue("错误信息应提示选入口文件：" + expected.getMessage(),
                    expected.getMessage().contains("入口文件"));
        }
    }

    public void testCheckConfigurationRejectsMissingFile() {
        MortiseRunConfiguration configuration = newConfiguration();
        configuration.getOptions().setMainFile("does/not/exist.mor");
        try {
            configuration.checkConfiguration();
            fail("入口文件不存在时应报错");
        } catch (com.intellij.execution.configurations.RuntimeConfigurationException expected) {
            assertTrue("错误信息应提示文件不存在：" + expected.getMessage(),
                    expected.getMessage().contains("不存在"));
        }
    }

    private MortiseRunConfiguration newConfiguration() {
        return (MortiseRunConfiguration) MortiseRunConfigurationType.factory()
                .createTemplateConfiguration(getProject());
    }

    private Path projectRoot() {
        String basePath = getProject().getBasePath();
        if (basePath != null) return Path.of(basePath);
        try {
            return Files.createTempDirectory("mortise-run-test");
        } catch (Exception e) {
            throw new IllegalStateException(e);
        }
    }
}
