/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

import com.intellij.openapi.editor.Document;
import com.intellij.testFramework.PlatformTestUtil;
import com.intellij.testFramework.fixtures.BasePlatformTestCase;

// 字符串 / 注释里不自动闭合括号；代码区保持平台默认的自动补全
public final class MortiseTypedHandlerTest extends BasePlatformTestCase {

    public void testCodeStillAutoCloses() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "class Foo <caret>\n");
        myFixture.type("{");
        PlatformTestUtil.dispatchAllInvocationEventsInIdeEventQueue();
        Document document = myFixture.getDocument(myFixture.getFile());
        assertTrue("代码区应补出 {}：\n" + document.getText(), document.getText().contains("{}"));
        assertEquals("光标应停在 } 前", document.getText().indexOf('}'), myFixture.getCaretOffset());
    }

    public void testNoAutoCloseInString() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() {\n    String s = \"<caret>\";\n}\n");
        myFixture.type("(");
        PlatformTestUtil.dispatchAllInvocationEventsInIdeEventQueue();
        String text = myFixture.getDocument(myFixture.getFile()).getText();
        assertTrue("字符串里应保留单独的 (：" + text, text.contains("String s = \"(\";"));
        assertFalse("字符串里不应出现 ()：" + text, text.contains("\"()\""));
    }

    public void testNoAutoCloseInComment() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() {\n    // <caret>\n}\n");
        myFixture.type("(");
        PlatformTestUtil.dispatchAllInvocationEventsInIdeEventQueue();
        String text = myFixture.getDocument(myFixture.getFile()).getText();
        assertTrue("注释里应保留单独的 (：" + text, text.contains("// ("));
        assertFalse("注释里不应出现 ()：" + text, text.contains("// ()"));
    }

    public void testExistingClosingIsNotRemoved() {
        myFixture.configureByText(MortiseFileType.INSTANCE, "s32 main() {\n    String s = \"<caret>)\";\n}\n");
        myFixture.type("(");
        PlatformTestUtil.dispatchAllInvocationEventsInIdeEventQueue();
        String text = myFixture.getDocument(myFixture.getFile()).getText();
        assertTrue("用户原有的 ) 应保留且不重复：" + text, text.contains("String s = \"()\";"));
    }

}
