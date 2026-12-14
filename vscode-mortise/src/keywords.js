/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 关键字与基础类型表：中文名、图标、补全类别、语义、规范出处、文档映射
 *
 * 关键字与规范 §2.3 对应；上下文关键字是语法需要但 §2.3 保留字表未收的词
 * 基础类型与规范 §3.1 对应（tools/check-extension.mjs 逐字比对）
 * icon 用 VS Code codicon id，悬停与补全里以 $(id) 显示
 * docs.file 相对仓库 docs/ 目录，docs.heading 是文件里的标题文本
 */

const KEYWORDS = [
    { id: "package",    name: "包声明",     icon: "package",            kind: "module",      doc: "声明本编译单元的包路径",                  spec: "§4",    docs: { file: "03-声明、作用域与表达式.md", heading: "3.1.2 `package`" } },
    { id: "import",     name: "导入",       icon: "cloud-download",     kind: "module",      doc: "从库或本工程导入符号",                    spec: "§4.2",  docs: { file: "03-声明、作用域与表达式.md", heading: "3.1.3 `import`" } },
    { id: "namespace",  name: "命名空间",   icon: "symbol-namespace",   kind: "module",      doc: "声明命名空间前缀",                        spec: "§4",    docs: { file: "03-声明、作用域与表达式.md", heading: "3.1.4 `namespace`" } },
    { id: "library",    name: "库单元",     icon: "library",            kind: "module",      doc: "声明本单元是库（无 main）",               spec: "§15.4", docs: { file: "07-模块、库与工具链.md", heading: "1.1 文件级属性" } },
    { id: "instance",   name: "显式实例化", icon: "symbol-module",      kind: "module",      doc: "库单元显式补充一个泛型实例化",            spec: "§9.3",  docs: { file: "05-类、接口与泛型.md", heading: "5.10 泛型" } },
    { id: "class",      name: "类",         icon: "symbol-class",       kind: "class",       doc: "声明类",                                  spec: "§7",    docs: { file: "05-类、接口与泛型.md", heading: "5.1 类种类与声明" } },
    { id: "copy",       name: "复制类型",   icon: "copy",               kind: "class",       doc: "copy class：赋值即复制值语义",            spec: "§10.4", docs: { file: "05-类、接口与泛型.md", heading: "5.12 复制类型 `copy class`" } },
    { id: "interface",  name: "接口",       icon: "symbol-interface",   kind: "interface",   doc: "声明接口（只有签名）",                    spec: "§7.5",  docs: { file: "05-类、接口与泛型.md", heading: "5.9 接口" } },
    { id: "extends",    name: "继承",       icon: "arrow-up",           kind: "class",       doc: "继承基类",                                spec: "§7.4",  docs: { file: "05-类、接口与泛型.md", heading: "5.7 继承与覆盖" } },
    { id: "implements", name: "实现接口",   icon: "symbol-interface",   kind: "interface",   doc: "声明实现一个或多个接口",                  spec: "§7.5",  docs: { file: "05-类、接口与泛型.md", heading: "5.9 接口" } },
    { id: "override",   name: "覆写",       icon: "arrow-both",         kind: "method",      doc: "覆写基类或接口的方法",                    spec: "§7.5",  docs: { file: "05-类、接口与泛型.md", heading: "5.7 继承与覆盖" } },
    { id: "enum",       name: "枚举",       icon: "symbol-enum",        kind: "enum",        doc: "声明枚举类",                              spec: "§7.4",  docs: { file: "05-类、接口与泛型.md", heading: "5.11 枚举" } },
    { id: "abstract",   name: "抽象",       icon: "symbol-struct",      kind: "class",       doc: "抽象类 / 抽象方法（无实现）",             spec: "§7.1",  docs: { file: "05-类、接口与泛型.md", heading: "5.8 抽象类" } },
    { id: "annotation", name: "注解声明",   icon: "tag",                kind: "class",       doc: "声明注解类型",                            spec: "§15.1", docs: { file: "05-类、接口与泛型.md", heading: "5.13 注解声明与使用" } },
    { id: "construct",  name: "构造",       icon: "symbol-constructor", kind: "constructor", doc: "转换体里给出构造结果",                    spec: "§7.11", docs: { file: "02-词法与类型.md", heading: "7.2 用户定义转换 `transform` / `from`" } },
    { id: "new",        name: "新建",       icon: "add",                kind: "constructor", doc: "在堆上创建对象或数组",                    spec: "§7.8",  docs: { file: "03-声明、作用域与表达式.md", heading: "3.6.2 对象创建：`new`" } },
    { id: "self",       name: "文件内可见", icon: "eye",                kind: "modifier",    doc: "权限：仅本文件可见",                      spec: "§6.2",  docs: { file: "03-声明、作用域与表达式.md", heading: "3.1.6 顶层声明的访问修饰符" } },
    { id: "public",     name: "公开",       icon: "globe",              kind: "modifier",    doc: "权限：所有单元可见",                      spec: "§6.2",  docs: { file: "03-声明、作用域与表达式.md", heading: "3.1.6 顶层声明的访问修饰符" } },
    { id: "private",    name: "私有",       icon: "lock",               kind: "modifier",    doc: "权限：仅本类内可见",                      spec: "§6.2",  docs: { file: "03-声明、作用域与表达式.md", heading: "3.1.6 顶层声明的访问修饰符" } },
    { id: "final",      name: "不可变",     icon: "lock",               kind: "modifier",    doc: "不可变绑定；T& 上的只读借用",             spec: "§3.7",  docs: { file: "02-词法与类型.md", heading: "6. 变量与不可变性" } },
    { id: "super",      name: "基类",       icon: "arrow-up",           kind: "class",       doc: "访问基类成员 / 调用基类构造",             spec: "§7.9",  docs: { file: "05-类、接口与泛型.md", heading: "5.5 构造函数" } },
    { id: "throw",      name: "抛出",       icon: "warning",            kind: "keyword",     doc: "抛出异常",                                spec: "§12",   docs: { file: "04-语句与控制流.md", heading: "4.7.1 `throw`" } },
    { id: "try",        name: "尝试",       icon: "beaker",             kind: "keyword",     doc: "异常保护区（可带 finally）",              spec: "§12",   docs: { file: "04-语句与控制流.md", heading: "4.7.2 `try` / `catch` 与匹配规则" } },
    { id: "catch",      name: "捕获",       icon: "target",             kind: "keyword",     doc: "捕获异常（类型匹配或 catch (...)）",      spec: "§12",   docs: { file: "04-语句与控制流.md", heading: "4.7.2 `try` / `catch` 与匹配规则" } },
    { id: "if",         name: "如果",       icon: "question",           kind: "keyword",     doc: "条件分支",                                spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.2 `if` / `else`" } },
    { id: "else",       name: "否则",       icon: "question",           kind: "keyword",     doc: "条件分支的另一支",                        spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.2 `if` / `else`" } },
    { id: "for",        name: "循环",       icon: "sync",               kind: "keyword",     doc: "三段式循环",                              spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.3.2 `for`" } },
    { id: "while",      name: "当",         icon: "sync",               kind: "keyword",     doc: "条件循环",                                spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.3.1 `while`" } },
    { id: "foreach",    name: "遍历",       icon: "list-ordered",       kind: "keyword",     doc: "遍历数组",                                spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.3.3 `foreach`" } },
    { id: "switch",     name: "分支",       icon: "list-selection",     kind: "keyword",     doc: "多分支选择",                              spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.4 `switch` / `case` / `default`" } },
    { id: "case",       name: "分支项",     icon: "symbol-enum-member", kind: "keyword",     doc: "switch 的一个分支",                       spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.4 `switch` / `case` / `default`" } },
    { id: "default",    name: "默认分支",   icon: "star",               kind: "keyword",     doc: "switch 的默认分支",                       spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.4 `switch` / `case` / `default`" } },
    { id: "break",      name: "跳出",       icon: "debug-stop",         kind: "keyword",     doc: "跳出循环 / switch",                       spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.5.1 `break`" } },
    { id: "continue",   name: "继续",       icon: "debug-continue",     kind: "keyword",     doc: "进入下一轮循环",                          spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.5.2 `continue`" } },
    { id: "return",     name: "返回",       icon: "debug-step-out",     kind: "keyword",     doc: "从函数返回",                              spec: "§6",    docs: { file: "04-语句与控制流.md", heading: "4.5.3 `return`" } },
    { id: "void",       name: "无返回",     icon: "circle-slash",       kind: "type",        doc: "无返回值",                                spec: "§3.1",  docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "true",       name: "真",         icon: "symbol-boolean",     kind: "constant",    doc: "布尔真",                                  spec: "§2.4",  docs: { file: "02-词法与类型.md", heading: "2.4.5 布尔与空" } },
    { id: "false",      name: "假",         icon: "symbol-boolean",     kind: "constant",    doc: "布尔假",                                  spec: "§2.4",  docs: { file: "02-词法与类型.md", heading: "2.4.5 布尔与空" } },
    { id: "null",       name: "空",         icon: "circle-slash",       kind: "constant",    doc: "空对象 / 空指针",                         spec: "§2.4",  docs: { file: "02-词法与类型.md", heading: "2.4.5 布尔与空" } },
    { id: "this",       name: "当前实例",   icon: "symbol-variable",    kind: "variable",    doc: "当前对象",                                spec: "§7.3",  docs: { file: "05-类、接口与泛型.md", heading: "5.3 实例成员访问" } },
];

/* 上下文关键字（规范 §2.3）：只在语法形态明确的位置是关键字
 * from / transform 在类成员声明位置（from <类型> <变量> { / transform <类型> {）
 * iteration 在类成员声明位置（iteration <类型> ; 或 {）；move 在 foreach 的 in 之后的 place 前
 * require 在类型声明的泛型参数表里、类型参数名之后；finally / in 由 parser 按文本匹配 */
const CONTEXTUAL_KEYWORDS = [
    { id: "from",      name: "来源转换",   icon: "arrow-right",     kind: "keyword", doc: "其它类型 → 本类的转换（仅声明位置）",   spec: "§7.11", docs: { file: "02-词法与类型.md", heading: "7.2 用户定义转换 `transform` / `from`" } },
    { id: "transform", name: "转换为",     icon: "arrow-swap",      kind: "keyword", doc: "本类 → 其它类型的转换（仅声明位置）",   spec: "§7.11", docs: { file: "02-词法与类型.md", heading: "7.2 用户定义转换 `transform` / `from`" } },
    { id: "move",      name: "按值遍历",   icon: "arrow-right",     kind: "keyword", doc: "foreach 里按值消费数组（循环后源失效）", spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.3.3 `foreach`" } },
    { id: "iteration", name: "迭代协议",   icon: "debug-stackframe-dot", kind: "keyword", doc: "声明本类可被 foreach 遍历（返回 T[]，仅声明位置）", spec: "§7.12", docs: { file: "02-词法与类型.md", heading: "4.2.2 迭代协议 `iteration`（第 904 轮）" } },
    { id: "require",   name: "泛型约束",   icon: "symbol-parameter", kind: "keyword", doc: "泛型类型参数的上界要求（仅类型参数表）",   spec: "§9.2",  docs: { file: "05-类、接口与泛型.md", heading: "5.10 泛型" } },
    { id: "finally",   name: "异常收尾",   icon: "debug-step-over", kind: "keyword", doc: "无论是否抛出都执行",                     spec: "§12",   docs: { file: "04-语句与控制流.md", heading: "4.7.4 `finally`" } },
    { id: "in",        name: "遍历中",     icon: "arrow-right",     kind: "keyword", doc: "foreach 的集合分隔",                     spec: "§11",   docs: { file: "04-语句与控制流.md", heading: "4.3.3 `foreach`" } },
];

/* 规范 §3.1 的 16 个非 void 基础类型；void 在关键字表里 */
const TYPES = [
    { id: "bool",  name: "布尔",           width: "1",      doc: "布尔值（true / false）",                               icon: "symbol-boolean", spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "char",  name: "字符",           width: "8",      doc: "字符 / 字节（ASCII）",                                 icon: "symbol-string",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "u8",    name: "无符号 8 位",    width: "8",      doc: "无符号整数",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "u16",   name: "无符号 16 位",   width: "16",     doc: "无符号整数",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "u32",   name: "无符号 32 位",   width: "32",     doc: "无符号整数",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "u64",   name: "无符号 64 位",   width: "64",     doc: "无符号整数",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "s8",    name: "有符号 8 位",    width: "8",      doc: "有符号整数",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "s16",   name: "有符号 16 位",   width: "16",     doc: "有符号整数",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "s32",   name: "有符号 32 位",   width: "32",     doc: "有符号整数",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "s64",   name: "有符号 64 位",   width: "64",     doc: "有符号整数",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "f32",   name: "单精度浮点",     width: "32",     doc: "单精度浮点",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "f64",   name: "双精度浮点",     width: "64",     doc: "双精度浮点",                                           icon: "symbol-number",  spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.1 类型表" } },
    { id: "usize", name: "无符号指针宽整数", width: "指针宽", doc: "无符号容量 / 索引（x86_64 下等价 u64）",              icon: "symbol-ruler",   spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.2 `usize` / `ssize`" } },
    { id: "ssize", name: "有符号指针宽整数", width: "指针宽", doc: "有符号容量（x86_64 下等价 s64）",                     icon: "symbol-ruler",   spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.2 `usize` / `ssize`" } },
    { id: "uptr",  name: "无符号指针宽整数", width: "指针宽", doc: "无符号指针宽整数（与 usize 同宽）",                    icon: "symbol-ruler",   spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.3 `uptr` / `sptr`" } },
    { id: "sptr",  name: "有符号指针宽整数", width: "指针宽", doc: "有符号指针宽整数（与 ssize 同宽）",                    icon: "symbol-ruler",   spec: "§3.1", docs: { file: "02-词法与类型.md", heading: "3.3 `uptr` / `sptr`" } },
];

const BY_ID = new Map(KEYWORDS.map((k) => [k.id, k]));
const CONTEXTUAL_BY_ID = new Map(CONTEXTUAL_KEYWORDS.map((k) => [k.id, k]));
const TYPE_BY_ID = new Map(TYPES.map((t) => [t.id, t]));

function keywordOf(word) {
    return BY_ID.get(word) ?? null;
}

function contextualOf(word) {
    return CONTEXTUAL_BY_ID.get(word) ?? null;
}

function typeOf(word) {
    return TYPE_BY_ID.get(word) ?? null;
}

// 文档链接：command:mortise.openDoc?<encodeURIComponent(JSON.stringify(args))>
// openDoc 接受 JSON 数组与对象两种形态
function docLinkUri(docs) {
    const target = [{ file: docs.file, heading: docs.heading }];
    return `command:mortise.openDoc?${encodeURIComponent(JSON.stringify(target))}`;
}

// 悬停正文：codicon + id + 中文名 + 语义 + 规范出处 + 文档链接
function hoverMarkdown(entry) {
    return {
        value: [
            `$(${entry.icon}) **\`${entry.id}\`** —— ${entry.name}`,
            "",
            entry.doc,
            "",
            `规范 ${entry.spec}　·　[语言文档](${docLinkUri(entry.docs)})`,
        ].join("\n"),
        supportThemeIcons: true,
        isTrusted: true,
    };
}

module.exports = { KEYWORDS, CONTEXTUAL_KEYWORDS, TYPES, keywordOf, contextualOf, typeOf, docLinkUri, hoverMarkdown };
