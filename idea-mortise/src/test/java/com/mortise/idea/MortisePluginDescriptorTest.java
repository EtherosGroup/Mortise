/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea;

import com.intellij.testFramework.fixtures.BasePlatformTestCase;
import org.w3c.dom.Document;
import org.w3c.dom.Element;
import org.w3c.dom.NodeList;

import javax.xml.parsers.DocumentBuilderFactory;
import java.io.InputStream;
import java.util.LinkedHashSet;
import java.util.Set;

// plugin.xml 里声明的插件类必须都能从插件 classloader 加载
//
// 打包漏类、改类名忘改描述符、jar 损坏都会在这里暴露，而不是等 IDEA 启动时报 ClassNotFoundException
public final class MortisePluginDescriptorTest extends BasePlatformTestCase {

    public void testAllPluginClassesLoad() throws Exception {
        Set<String> classes = new LinkedHashSet<>();
        try (InputStream stream = getClass().getClassLoader().getResourceAsStream("META-INF/plugin.xml")) {
            assertNotNull("找不到 META-INF/plugin.xml", stream);
            DocumentBuilderFactory factory = DocumentBuilderFactory.newInstance();
            factory.setFeature("http://apache.org/xml/features/disallow-doctype-decl", true);
            Document document = factory.newDocumentBuilder().parse(stream);
            NodeList elements = document.getElementsByTagName("*");
            for (int i = 0; i < elements.getLength(); i++) {
                Element element = (Element) elements.item(i);
                for (String attribute : new String[]{"implementation", "implementationClass", "class",
                        "serviceImplementation", "factoryClass"}) {
                    String value = element.getAttribute(attribute);
                    if (!value.isEmpty() && value.startsWith("com.mortise.")) classes.add(value);
                }
            }
        }
        assertTrue("plugin.xml 里应解析到插件类，实际 " + classes.size(), classes.size() >= 20);
        for (String name : classes) {
            try {
                Class.forName(name, false, getClass().getClassLoader());
            } catch (Throwable failure) {
                fail("plugin.xml 声明的类加载失败：" + name + " -> " + failure);
            }
        }
    }
}
