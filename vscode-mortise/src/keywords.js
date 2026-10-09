/*
 * 关键字表：中文名、图标、补全类别、一句话语义、规范出处
 *
 * 词表与规范 §2.3 一一对应（tools/check-extension.mjs 会把两边逐字比对）
 * icon 用 VS Code codicon id，悬停与补全里以 $(id) 显示
 */

const KEYWORDS = [
    { id: "package",    name: "包声明",     icon: "package",            kind: "module",      doc: "声明本编译单元的包路径",                  spec: "§4" },
    { id: "import",     name: "导入",       icon: "cloud-download",     kind: "module",      doc: "从库或本工程导入符号",                    spec: "§4.2" },
    { id: "namespace",  name: "命名空间",   icon: "symbol-namespace",   kind: "module",      doc: "声明命名空间前缀",                        spec: "§4" },
    { id: "library",    name: "库单元",     icon: "library",            kind: "module",      doc: "声明本单元是库（无 main）",               spec: "§15.4" },
    { id: "class",      name: "类",         icon: "symbol-class",       kind: "class",       doc: "声明类",                                  spec: "§7" },
    { id: "copy",       name: "复制类型",   icon: "copy",               kind: "class",       doc: "copy class：赋值即复制值语义",            spec: "§10.4" },
    { id: "interface",  name: "接口",       icon: "symbol-interface",   kind: "interface",   doc: "声明接口（只有签名）",                    spec: "§7.5" },
    { id: "extends",    name: "继承",       icon: "arrow-up",           kind: "class",       doc: "继承基类",                                spec: "§7.4" },
    { id: "implements", name: "实现接口",   icon: "symbol-interface",   kind: "interface",   doc: "声明实现一个或多个接口",                  spec: "§7.5" },
    { id: "override",   name: "覆写",       icon: "arrow-both",         kind: "method",      doc: "覆写基类或接口的方法",                    spec: "§7.5" },
    { id: "enum",       name: "枚举",       icon: "symbol-enum",        kind: "enum",        doc: "声明枚举类",                              spec: "§7.4" },
    { id: "abstract",   name: "抽象",       icon: "symbol-struct",      kind: "class",       doc: "抽象类 / 抽象方法（无实现）",             spec: "§7.1" },
    { id: "annotation", name: "注解声明",   icon: "tag",                kind: "class",       doc: "声明注解类型",                            spec: "§15.1" },
    { id: "transform",  name: "转换为",     icon: "arrow-swap",         kind: "operator",    doc: "本类 → 其它类型的转换",                   spec: "§7.11" },
    { id: "from",       name: "来源转换",   icon: "arrow-right",        kind: "operator",    doc: "其它类型 → 本类的转换",                   spec: "§7.11" },
    { id: "construct",  name: "构造",       icon: "symbol-constructor", kind: "constructor", doc: "转换体里给出构造结果",                    spec: "§7.11" },
    { id: "new",        name: "新建",       icon: "add",                kind: "constructor", doc: "在堆上创建对象或数组",                    spec: "§7.8" },
    { id: "self",       name: "文件内可见", icon: "eye",                kind: "modifier",    doc: "权限：仅本文件可见",                      spec: "§6.2" },
    { id: "public",     name: "公开",       icon: "globe",              kind: "modifier",    doc: "权限：所有单元可见",                      spec: "§6.2" },
    { id: "private",    name: "私有",       icon: "lock",               kind: "modifier",    doc: "权限：仅本类内可见",                      spec: "§6.2" },
    { id: "final",      name: "不可变",     icon: "lock",               kind: "modifier",    doc: "不可变绑定；T& 上的只读借用",             spec: "§3.7" },
    { id: "super",      name: "基类",       icon: "arrow-up",           kind: "class",       doc: "访问基类成员 / 调用基类构造",             spec: "§7.9" },
    { id: "throw",      name: "抛出",       icon: "warning",            kind: "keyword",     doc: "抛出异常",                                spec: "§12" },
    { id: "try",        name: "尝试",       icon: "beaker",             kind: "keyword",     doc: "异常保护区（可带 finally）",              spec: "§12" },
    { id: "catch",      name: "捕获",       icon: "target",             kind: "keyword",     doc: "捕获异常（类型匹配或 catch (...)）",      spec: "§12" },
    { id: "if",         name: "如果",       icon: "question",           kind: "keyword",     doc: "条件分支",                                spec: "§11" },
    { id: "else",       name: "否则",       icon: "question",           kind: "keyword",     doc: "条件分支的另一支",                        spec: "§11" },
    { id: "for",        name: "循环",       icon: "sync",               kind: "keyword",     doc: "三段式循环",                              spec: "§11" },
    { id: "while",      name: "当",         icon: "sync",               kind: "keyword",     doc: "条件循环",                                spec: "§11" },
    { id: "foreach",    name: "遍历",       icon: "list-ordered",       kind: "keyword",     doc: "遍历数组",                                spec: "§11" },
    { id: "switch",     name: "分支",       icon: "list-selection",     kind: "keyword",     doc: "多分支选择",                              spec: "§11" },
    { id: "case",       name: "分支项",     icon: "symbol-enum-member", kind: "keyword",     doc: "switch 的一个分支",                       spec: "§11" },
    { id: "default",    name: "默认分支",   icon: "star",               kind: "keyword",     doc: "switch 的默认分支",                       spec: "§11" },
    { id: "break",      name: "跳出",       icon: "debug-stop",         kind: "keyword",     doc: "跳出循环 / switch",                       spec: "§11" },
    { id: "continue",   name: "继续",       icon: "debug-continue",     kind: "keyword",     doc: "进入下一轮循环",                          spec: "§11" },
    { id: "return",     name: "返回",       icon: "debug-step-out",     kind: "keyword",     doc: "从函数返回",                              spec: "§6" },
    { id: "void",       name: "无返回",     icon: "circle-slash",       kind: "type",        doc: "无返回值",                                spec: "§3.1" },
    { id: "true",       name: "真",         icon: "symbol-boolean",     kind: "constant",    doc: "布尔真",                                  spec: "§2.4" },
    { id: "false",      name: "假",         icon: "symbol-boolean",     kind: "constant",    doc: "布尔假",                                  spec: "§2.4" },
    { id: "null",       name: "空",         icon: "circle-slash",       kind: "constant",    doc: "空对象 / 空指针",                         spec: "§2.4" },
    { id: "this",       name: "当前实例",   icon: "symbol-variable",    kind: "variable",    doc: "当前对象",                                spec: "§7.3" },
];

const BY_ID = new Map(KEYWORDS.map((k) => [k.id, k]));

function keywordOf(word) {
    return BY_ID.get(word) ?? null;
}

module.exports = { KEYWORDS, keywordOf };
