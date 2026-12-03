/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.mcp;

import kotlinx.serialization.json.Json;
import kotlinx.serialization.json.JsonElement;
import kotlinx.serialization.json.JsonObject;
import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;

// 工具清单：名称、标题、说明、入参 schema、出参 schema、只读提示
//
// 与 vscode-mortise/src/mcp/tools.mjs 的 TOOL_DEFS 同构，字段语义一致
final class MortiseMcpToolSpec {

    private final String name;
    private final String title;
    private final String description;
    private final JsonObject inputSchema;
    private final @Nullable JsonObject outputSchema;
    private final boolean readOnly;
    private final boolean idempotent;

    private MortiseMcpToolSpec(@NotNull String name,
                               @NotNull String title,
                               @NotNull String description,
                               @NotNull JsonObject inputSchema,
                               @Nullable JsonObject outputSchema,
                               boolean readOnly,
                               boolean idempotent) {
        this.name = name;
        this.title = title;
        this.description = description;
        this.inputSchema = inputSchema;
        this.outputSchema = outputSchema;
        this.readOnly = readOnly;
        this.idempotent = idempotent;
    }

    @NotNull String name() {
        return name;
    }

    @NotNull String title() {
        return title;
    }

    @NotNull String description() {
        return description;
    }

    @NotNull JsonObject inputSchema() {
        return inputSchema;
    }

    @Nullable JsonObject outputSchema() {
        return outputSchema;
    }

    boolean readOnly() {
        return readOnly;
    }

    boolean idempotent() {
        return idempotent;
    }

    // ---------- 工具表 ----------

    // 全部工具定义，顺序即 tools/list 顺序
    static MortiseMcpToolSpec[] all() {
        return new MortiseMcpToolSpec[]{
                new MortiseMcpToolSpec(MortiseMcpToolNames.VERSION, "编译器版本",
                        "mortisec 版本、可执行文件路径、工作区根目录与运行环境",
                        schema("""
                                {"type":"object","properties":{},"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"ok":{"type":"boolean"},"compiler":{"type":"string"},"root":{"type":"string"},"output":{"type":"string"},"node":{"type":"string"},"platform":{"type":"string"}},"required":["ok","compiler","root","output"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.CHECK, "语义检查",
                        "语义与类型检查（mortisec check），返回 JSON 诊断（1-based 行号）；path 与 text 二选一",
                        schema("""
                                {"type":"object","properties":{
                                  "path":{"type":"string","description":"工作区内的 .mortise/.mor 文件（与 text 二选一）"},
                                  "text":{"type":"string","description":"要检查的源码文本（优先于 path）"},
                                  "warnings":{"type":"boolean","description":"是否带 --warnings 检查语言警告（默认 true）"},
                                  "stdlib":{"type":"string","description":"自定义标准库目录（工作区内；默认自动探测 <root>/stdlib/mortise）"}},
                                 "additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"ok":{"type":"boolean"},"exitCode":{"type":"integer"},"diagnosticCount":{"type":"integer"},"diagnostics":{"type":"array","items":{}},"warningsAsErrors":{"type":"boolean"},"stderr":{"type":"string"},"stderrTruncated":{"type":"boolean"},"durationMs":{"type":"integer"}},"required":["ok","exitCode","diagnostics","diagnosticCount"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.BUILD, "编译为 ELF",
                        "入口文件编译为 Linux x86_64 ELF（--elf）；默认输出到临时目录，out 指定工作区内的产物路径",
                        schema("""
                                {"type":"object","properties":{
                                  "entry":{"type":"string","description":"入口 .mortise/.mor（工作区内）"},
                                  "out":{"type":"string","description":"输出 .elf 路径（工作区内）；省略则写到临时目录"},
                                  "warnings":{"type":"boolean","description":"是否带 --warnings"},
                                  "debug":{"type":"boolean","description":"-g：产出调试行号"},
                                  "noGc":{"type":"boolean","description":"--no-gc：保留全部函数/类/方法/字段"},
                                  "noIcf":{"type":"boolean","description":"--no-icf：关闭函数体去重"},
                                  "boundsCheck":{"type":"boolean","description":"--bounds-check：数组越界检查"},
                                  "heapSize":{"type":"integer","description":"运行时堆字节数（64 KiB–1 GiB；默认 1 MiB）"},
                                  "stdlib":{"type":"string","description":"自定义标准库目录"}},
                                 "required":["entry"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"ok":{"type":"boolean"},"exitCode":{"type":"integer"},"outputPath":{"type":["string","null"]},"sizeBytes":{"type":"integer"},"stdout":{"type":"string"},"stderr":{"type":"string"},"durationMs":{"type":"integer"}},"required":["ok","exitCode","outputPath","sizeBytes"],"additionalProperties":true}"""),
                        false, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.RUN, "编译并运行",
                        "编译并运行入口文件；编译到临时 ELF 后执行，args/stdin/超时可控，返回退出码、stdout、stderr",
                        schema("""
                                {"type":"object","properties":{
                                  "entry":{"type":"string","description":"入口 .mortise/.mor（工作区内）"},
                                  "args":{"type":"array","items":{"type":"string"},"description":"传给程序的命令行参数（argv[1..]）"},
                                  "stdin":{"type":"string","description":"写入程序 stdin 的文本"},
                                  "timeoutMs":{"type":"integer","description":"运行超时毫秒（100..30000，默认 5000）"},
                                  "warnings":{"type":"boolean","description":"编译时带 --warnings"},
                                  "debug":{"type":"boolean","description":"-g"},
                                  "noGc":{"type":"boolean","description":"--no-gc"},
                                  "noIcf":{"type":"boolean","description":"--no-icf"},
                                  "boundsCheck":{"type":"boolean","description":"--bounds-check"},
                                  "heapSize":{"type":"integer","description":"运行时堆字节数"},
                                  "stdlib":{"type":"string","description":"自定义标准库目录"}},
                                 "required":["entry"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"ok":{"type":"boolean"},"phase":{"type":"string"},"exitCode":{"type":"integer"},"signal":{"type":["string","null"]},"timedOut":{"type":"boolean"},"stdout":{"type":"string"},"stdoutTruncated":{"type":"boolean"},"stderr":{"type":"string"},"stderrTruncated":{"type":"boolean"},"durationMs":{"type":"integer"}},"required":["ok"],"additionalProperties":true}"""),
                        false, false),
                new MortiseMcpToolSpec(MortiseMcpToolNames.FORMAT, "格式化源码",
                        "随插件分发的格式化器格式化 Mortise 源码（缩进、空白、语句重排、可选折行与 case 对齐），返回格式化后全文",
                        schema("""
                                {"type":"object","properties":{
                                  "text":{"type":"string","description":"要格式化的源码文本"},
                                  "options":{"type":"object","description":"格式化选项（同 LSP formatting.*）",
                                    "properties":{"tabSize":{"type":"integer","description":"缩进宽度（默认 4）"},"insertSpaces":{"type":"boolean","description":"false 用 Tab（默认 true）"},"lineWidth":{"type":"integer","description":">0 时按宽度折行（默认 0 = 不折）"},"alignCaseValues":{"type":"boolean","description":"switch case 值列右对齐（默认 false）"}},
                                    "additionalProperties":false}},
                                 "required":["text"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"ok":{"type":"boolean"},"changed":{"type":"boolean"},"text":{"type":"string"},"options":{"type":"object","additionalProperties":true}},"required":["ok","changed","text","options"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.SYMBOLS, "声明符号",
                        "声明级符号 JSON（--symbols-json）：函数、类、字段、方法，含位置与 detail",
                        schema("""
                                {"type":"object","properties":{"path":{"type":"string","description":"工作区内 .mortise/.mor"}},"required":["path"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"format":{"type":"string"},"files":{"type":"array","items":{"type":"string"}},"symbols":{"type":"array","items":{}}},"required":["format","symbols"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.DEPS, "依赖信息",
                        "依赖 JSON（--deps-json）：输入文件、已加载库、自动并入的标准库源码",
                        schema("""
                                {"type":"object","properties":{
                                  "path":{"type":"string","description":"工作区内 .mortise/.mor"},
                                  "stdlib":{"type":"string","description":"自定义标准库目录"}},
                                 "required":["path"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"format":{"type":"string"},"files":{"type":"array","items":{"type":"string"}}},"required":["format"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.REFS, "引用与调用",
                        "语义引用与调用 JSON（--refs-json）：引用位置、声明位置与 caller→callee 关系",
                        schema("""
                                {"type":"object","properties":{
                                  "path":{"type":"string","description":"工作区内 .mortise/.mor"},
                                  "docOnly":{"type":"boolean","description":"只导出该文档（第一个输入）的引用；默认 true（额外输入仅用于声明定位）"},
                                  "stdlib":{"type":"string","description":"自定义标准库目录"}},
                                 "required":["path"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"format":{"type":"string"},"files":{"type":"array","items":{"type":"string"}},"refs":{"type":"array","items":{}},"calls":{"type":"array","items":{}}},"required":["format"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.HOVER, "悬停信息",
                        "某位置的悬停信息（关键字、类型、符号签名、局部变量类型），markdown 文本",
                        schema("""
                                {"type":"object","properties":{
                                  "path":{"type":"string","description":"工作区内 .mortise/.mor"},
                                  "line":{"type":"integer","description":"行号（1-based，默认 1）"},
                                  "col":{"type":"integer","description":"列号（1-based，默认 1）"}},
                                 "required":["path"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"found":{"type":"boolean"},"markdown":{"type":"string"}},"required":["found","markdown"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.DEFINITION, "跳转定义",
                        "某位置的声明（跨文件），返回 file/line/col 列表",
                        schema("""
                                {"type":"object","properties":{
                                  "path":{"type":"string","description":"工作区内 .mortise/.mor"},
                                  "line":{"type":"integer","description":"行号（1-based，默认 1）"},
                                  "col":{"type":"integer","description":"列号（1-based，默认 1）"}},
                                 "required":["path"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"count":{"type":"integer"},"locations":{"type":"array","items":{}}},"required":["count","locations"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.WORKSPACE_CHECK, "工作区诊断",
                        "整个工作区的诊断：逐文件诊断（1-based 行列、severity）与总数",
                        schema("""
                                {"type":"object","properties":{
                                  "limit":{"type":"integer","description":"最多检查的文件数（1..200，默认 50）"},
                                  "warnings":{"type":"boolean","description":"是否包含 warning（服务端能力决定，默认 true）"}},
                                 "additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"ok":{"type":"boolean"},"fileCount":{"type":"integer"},"diagnosticCount":{"type":"integer"},"filesWithDiagnostics":{"type":"integer"},"truncated":{"type":"boolean"},"warnings":{"type":"boolean"},"files":{"type":"array","items":{}}},"required":["ok","fileCount","diagnosticCount","filesWithDiagnostics","files"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.WORKSPACE_SYMBOLS, "工作区符号搜索",
                        "工作区声明级符号搜索（类、接口、枚举、函数、方法、字段、枚举常量），按名字子串匹配，带定义位置",
                        schema("""
                                {"type":"object","properties":{
                                  "query":{"type":"string","description":"名字子串（空字符串 = 列出前 N 个）"},
                                  "limit":{"type":"integer","description":"最多返回条数（1..500，默认 100）"}},
                                 "additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"count":{"type":"integer"},"truncated":{"type":"boolean"},"symbols":{"type":"array","items":{}}},"required":["count","truncated","symbols"],"additionalProperties":true}"""),
                        true, true),
                new MortiseMcpToolSpec(MortiseMcpToolNames.TOKENS, "词法 token",
                        "词法 token JSON（--tokens-json），语法高亮与编辑器集成用；只做词法",
                        schema("""
                                {"type":"object","properties":{"path":{"type":"string","description":"工作区内 .mortise/.mor"}},"required":["path"],"additionalProperties":false}"""),
                        schema("""
                                {"type":"object","properties":{"format":{"type":"string"},"files":{"type":"array","items":{"type":"string"}},"tokens":{"type":"array","items":{}}},"required":["format","tokens"],"additionalProperties":true}"""),
                        true, true),
        };
    }

    static @Nullable JsonObject schema(@NotNull String json) {
        JsonElement element = Json.Default.parseToJsonElement(json.trim());
        return element instanceof JsonObject object ? object : null;
    }
}
