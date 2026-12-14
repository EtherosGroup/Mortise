# Mortise for VS Code

本扩展是 **Mortise 仓库的一部分**（`vscode-mortise/`，与编译器、标准库同仓），以 **Apache-2.0** 授权（全文见仓库根 `LICENSE`、归属声明见 `NOTICE`）。

Mortise 语言支持扩展：语法高亮、编译器诊断、悬停与补全、代码片段。

| 能力 | 内容 |
| --- | --- |
| 高亮 | 注释（`//`、`/* */`、`/** */`）、字符串、字符、数字、注解、关键字（含上下文关键字 `from` / `transform` / `move` / `iteration` / `finally` / `in` / `require`）、基础类型、内置常量、运算符、泛型 |
| 编译器诊断 | 打开或保存时调用 `mortisec check`（未保存内容写同目录临时快照再检查），把词法 / 语法 / 语义错误显示为问题，来源标注 `mortisec` |
| 本地诊断 | 不依赖编译器的轻量规则：跳转之后的不可达语句、括号不平衡，来源标注 `mortise` |
| 悬停 | 40 个关键字 + 7 个上下文关键字（`from`、`transform`、`move`、`iteration`、`finally`、`in`、`require`）+ 16 个基础类型：codicon 图标、中文名、一句话语义、规范出处、可点击的文档链接 |
| 补全 | 同上三类，带与悬停相同的说明；`import <路径>` 语境下补全**命名空间路径**（标准库各层 `mortise.<层>.<库名>`（`mortise.lang.*` / `mortise.util.*` / `mortise.io.*` / `mortise.text.*` / `mortise.time.*` / `mortise.security.*` / `mortise.data.*` / `mortise.net.*`）+ 工作区 `package.namespace`，按前缀过滤、5 秒缓存） |
| 代码片段 | 30 条当前语法片段：类、泛型、复制类型、接口、抽象类、枚举、注解、控制流、转换、按值遍历（move）、迭代协议（iteration）、构造函数 / 析构函数、导入等，输入前缀后从补全列表展开 |
| 行内提示 | 可选：关键字后就地显示中文名；调用点实参前显示**形参名**（`mortise.inlayHints.parameterNames`，默认关；签名来自 `--symbols-json`）；声明签名**右侧**显示「N 处引用」（`mortise.inlayHints.referenceCounts`，默认开 —— 取代原先占一行的代码镜头） |

## 支持的文件

| 扩展名 | 说明 |
| --- | --- |
| `.mortise` | 本仓库与编译器文档使用的主扩展名 |
| `.mor` | 规范示例里使用的短扩展名 |

语言 id `mortise`，TextMate scope 前缀 `source.mortise`。

## 语言服务器（LSP）

### 在 VS Code 内启用（实验性）

扩展默认使用自研的轻量诊断/悬停/补全；把 `mortise.lsp.enabled` 设为 `true` 并**重载窗口**后，
扩展会启动内置 LSP 客户端（`src/lspclient.js` 传输 + `src/lspwiring.js` 适配），把本节的 LSP 能力接进 VS Code（**多根工作区时每个文件夹各起一个 LSP 客户端**，索引/诊断按根隔离；provider 与 `mortise.checkFile` 都走同一套 `createClientRouter`，**按文档 URI 归属分派**——工作区级请求（`workspace/diagnostic`/`workspace/symbol`）合并各根结果，文件操作按 `files[]` 归属分桶；`mortise.checkWorkspace` 也会合并各根报告）：
诊断（push + pull）、悬停、补全、定义/类型定义/实现跳转、引用、重命名、文档符号、文档高亮、签名帮助、
折叠/选择范围、文档链接、代码操作、代码镜头、行内提示、格式化（全文/选区/键入时）、工作区符号、
类型层级、调用层级、**语义高亮（semanticTokens full）**。此时诊断由 LSP 发布（`mortise.checkFile` 走 pull diagnostics），不再使用扩展自研诊断。
`mortise.lsp.trace` 打开时把 LSP 通知写到输出通道。启用后语义高亮也由 LSP 提供（semanticTokens full + delta 增量；TextMate grammar 仍作为回退）。


`src/lsp/server.js` 是一个零依赖的 stdio 语言服务器，复用扩展里的纯 Node 逻辑
（`compiler.js` 的诊断、`lint.js` 的本地规则、`keywords.js` 的悬停/补全内容），
可以给 VS Code 之外的编辑器用：

```
node src/lsp/server.js          # 或 npm run lsp（bin：mortise-lsp）
```

能力（MVP）：

| 能力 | 内容 |
| --- | --- |
| 诊断 | `textDocument/publishDiagnostics`（push）：本地 lint + `mortisec check` 合并；防抖 300ms，过期版本丢弃；`didChange` 修复后诊断自动清空。另实现 LSP 3.17 **拉模式** `textDocument/diagnostic`（返回 `{kind:"full", items}`；push/pull 共用同一份计算，供支持 pull 模型的客户端使用） |
| 文件操作 | `workspace/willRenameFiles`（恒返回 `null`：Mortise 的 import 走 package/namespace，重命名源文件不需要改 import）+ `workspace/didRenameFiles`（旧 URI 文档迁移到新 URI、清空旧 URI 诊断、失效工作区索引/文档链接/引用缓存）；VS Code 侧的创建/删除/重命名事件也转发（`didCreateFiles`/`didDeleteFiles`） |
| 工作区诊断 | `workspace/diagnostic`：对工作区源文件（上限 50 个）逐个计算 lint + 编译器诊断，返回 full 报告集合（带 `resultId`）；支持 `previousResultIds`——文本未变的文件回 `unchanged`，改动文件回 `full`（VS Code 暂无对应 provider API，扩展内通过 `requestWorkspaceDiagnostics` 复用） |
| 悬停 | `textDocument/hover`：关键字/上下文关键字/基础类型返回规范信息；声明级符号返回签名/容器/声明位置；**局部变量/形参/字段用法**用 `--refs-json` 的静态类型显示「变量 + 类型」；**泛型类型参数**显示「类型参数」；编译器内建命名空间函数（`memory::alloc` / `sys::write` 等）显示签名与说明 |
| 补全 | `textDocument/completion`：关键字 + 上下文关键字 + 基础类型 + **当前文档声明符号** + **工作区符号索引**（类/接口/枚举/函数/方法/字段/枚举常量，带 kind/detail）+ **标准库顶层声明索引**（随附 `stdlib/mortise` 的类/接口/枚举/函数/枚举常量；惰性构建 + 内存缓存，`sortText` 排在工程符号之后，新工程里输入 `Ma` 也能补出 `Map`）；按光标前标识符做大小写不敏感前缀 + 驼峰缩写匹配（`IM` → `IntHashMap`），枚举常量不进裸名补全；**成员补全** `recv.` / `this.`，接收者支持标识符链与下标（`a.b.` / `arr[i].` / `a.b[0].`；接收者类型来自 `--refs-json`，成员来自 `--symbols-json`，含父类一层；`.` 已注册为触发字符）；**命名空间内建补全** `memory::` / `sys::`（只列该命名空间的函数）；**`import` 命名空间路径**（stdlib 动态扫描 + 工作区 `package.namespace`，kind=Module） |
| 语义高亮 | `textDocument/semanticTokens/full` + `textDocument/semanticTokens/full/delta`（5 元组对齐的增量编辑，未变化返回 null）：基于 `mortisec --tokens-json` 的词法 token + 当前文档符号表 + `--refs-json` 引用种类，区分关键字/类型/类/接口/枚举/函数/方法/字段/枚举常量/变量/数字/字符串/运算符；泛型类型参数使用处标为 `type` |
| 行内提示 | `textDocument/inlayHint`：关键字后就地显示中文名（`initializationOptions.inlayHints.keywordNames`）；调用点实参前显示**形参名**（`inlayHints.parameterNames`，签名来自 `--symbols-json`；与 VS Code 扩展同款，均默认关） |
| 格式化 | `textDocument/formatting` + `textDocument/rangeFormatting`（选区按行格式化，同一套规则、按行起始花括号深度补缩进）+ `textDocument/onTypeFormatting`（回车自动缩进：按块深度，`case`/`default` 体多一层；键入 `}` 回外层）：缩进 + 行内空白规范化 + **语句重排**（一行多语句/块拆成多行）+ `switch/case` 标签与体缩进 + 二元运算符空格 + 可选**长实参列表/长二元表达式/控制条件（`if`/`while`/`switch`/`catch`/`foreach` 括号内条件）与 `for` 子句折行**（`formatting.lineWidth`）+ 可选**同一 `switch` 内 `case` 值列右对齐**（`formatting.alignCaseValues`，默认关）；`tabSize` / `insertSpaces`；字符串、字符与注释内容原样保留，其中的花括号不参与缩进 |
| 文档高亮 | `textDocument/documentHighlight`：光标下符号在当前文档里的声明与使用（语义引用优先，回退词法近似） |
| 签名帮助 | `textDocument/signatureHelp`：在调用括号内显示被调方签名与当前参数序号（函数/方法名解析不到的跨文件符号走工作区索引） |
| 工作区符号 | `workspace/symbol`：按名字子串搜索工作区符号索引（类/接口/枚举/函数/方法/字段/枚举常量），返回定义位置 |
| 折叠范围 | `textDocument/foldingRange`：花括号配对（词法 token，字符串/注释里的括号不计入）+ `switch` 的 `case`/`default` 分支 + 多行块注释（`kind: "comment"`）+ 文件头连续 `import` 块（`kind: "imports"`） |
| 选择范围 | `textDocument/selectionRange`：标识符 → 行 → 折叠块 → 整文档 的逐层扩大选择 |
| 快速修复 | `textDocument/codeAction`：① 未定义标识符/函数/类型的**拼写建议**（本文档 + 工作区符号里编辑距离 ≤2 的名字）；② **删除未使用的 import**（需开启 `--warnings` 诊断），并可一次**删除工作区全部未使用的 import**（跨文件 `WorkspaceEdit`；当前文件带未使用 import 诊断时提供；扫描上限 40 个文件，只读不写源文件）；③ **未使用局部变量/形参/泛型类型参数/枚举常量重命名为 `_name`**（下划线前缀豁免警告）；④ **删除未使用私有字段/私有方法**（字段仅单行声明且无引用；方法有花括号体且名字全文只出现一次时提供），同一诊断也提供**重命名为 `_name`**；⑤ **删除不可达语句**（本地 lint 诊断，仅单行且括号平衡的语句）；⑥ **枚举 switch 未覆盖全部常量时插入 `default`**（`--warnings` 诊断）；⑦ **删除不可达/重复的 catch**（`--warnings` 诊断，保留前面的 `}`）；⑧ **隐式窄化常量越界时插入显式转换 `(T)`**、⑨ **case 隐式贯穿时在下一个 case 前插入 `break;`**（均为 `--warnings` 诊断）；⑩ **整理 import（`source.organizeImports`：文件头 import 段按文本排序 + 去重，已在有序/无重复时不提供）**；**编译器拼写建议 `(did you mean 'X'?)` → 一键替换为建议名**（类型/函数/变量/类成员/枚举常量/注解参数/注解名；`import` 的命名空间名建议同样一键替换，多段完整路径建议不替换） |
| 调用层级 | `textDocument/prepareCallHierarchy` + `callHierarchy/incomingCalls` / `outgoingCalls`：基于 `--refs-json` 的 calls 数据（caller 函数 → callee 声明，含调用点范围），跨工作区文件解析调用者 |
| 文档链接 | `textDocument/documentLink`：`import a.b.ns[::member];` 若能定位到工作区中声明同名 `package`/`namespace` 的源文件，返回指向该文件的链接 |
| 类型层级 | `textDocument/prepareTypeHierarchy` + `typeHierarchy/supertypes` / `subtypes`：基类/接口与实现类双向导航（`--symbols-json` 的 `parent` / `implements`） |
| 实现跳转 | `textDocument/implementation`：基类/接口 → `extends` / `implements` 的类声明（`--symbols-json` 的 `parent` / `implements` 字段反向索引） |
| 类型定义 | `textDocument/typeDefinition`：光标处变量/形参/字段的静态类型（`--refs-json` 的 `type` 字段）→ 类/接口/枚举声明 |
| 代码镜头 | `textDocument/codeLens` + `codeLens/resolve`：顶层类/接口/枚举/函数显示「N 处引用」（统计当前文档 + 工作区源文件）；点击经 `mortise.showReferences` 命令打开引用列表（VS Code 走 `editor.action.showReferences`） |
| 大纲 | `textDocument/documentSymbol`：类/接口/枚举/注解 + 字段/方法/构造/析构/transform/from/override + 顶层函数 + 枚举常量（来自编译器 `--symbols-json`） |
| 跳转定义 | `textDocument/definition`：当前文档内的声明；当前文档没有时**查工作区符号索引**跨文件跳转（工作区 `.mortise`/`.mor` 文件，限 200 个 / 深度 4 / 200KB，跳过 `build`/`node_modules`/`dist` 等目录） |
| 符号悬停 | 光标在声明的标识符上（类/函数/字段/方法等）时显示 `kind · 容器`、签名与声明位置 |
| 引用 | `textDocument/references`：语义引用（`--refs-json`）按声明身份跨工作区文件收集（注释/字符串不计、同名不同作用域不混淆）；无法解析时回退工作区索引/词法 |
| 重命名 | `textDocument/rename` + `prepareRename`：返回跨文件 `WorkspaceEdit`；优先按声明身份精确编辑（含声明处；支持局部变量/形参/字段/**泛型类型参数**），声明位于随附 stdlib 时只改当前文档、不修改仓库标准库；`prepareRename` 只对**可重命名符号**返回精确 range（光标在引用上且声明可定位到源码、或本地声明级符号、或局部变量/形参/类型参数的声明处），关键字/数字/未解析名/外部 `.lib` 无源码符号返回 `null`（客户端显示不可重命名） |
| 文档同步 | Full 同步（`textDocumentSync: 1`）：`didOpen` / `didChange` / `didSave` / `didClose` |

`initialize` 的 `initializationOptions` 支持：

```json
{
  "compilerPath": "/path/to/mortisec",
  "args": ["--lib", "build/mylib.lib"],
  "libdirs": ["/path/to/private-libs"],
  "syslibdirs": ["/sys/lib"],
  "inlayHints": { "keywordNames": true, "parameterNames": true },
  "formatting": { "lineWidth": 0, "alignCaseValues": false }
}
```

- `args`：原样追加给每次 `mortisec check`（库/开关等）；
- `libdirs` / `syslibdirs`：追加 `--libdir` / `--syslibdir`（import 解析、元数据加载走编译器；系统库目录里的 `.o`/`.lib` 可直接被 import）；
- `inlayHints.keywordNames`：关键字后的中文名行内提示（默认关）；
- `inlayHints.parameterNames`：调用点实参前的形参名行内提示（默认关；文档需能被编译器解析出符号）；
- `inlayHints.referenceCounts`：声明签名**右侧**显示「N 处引用」（默认开）。开启时不再发代码镜头，
  避免同一信息在行上方与行尾各出现一次；关掉即回退到代码镜头；
- `formatting.lineWidth`：>0 时格式化把超过该宽度的**实参列表**按顶层逗号折行、**长二元表达式**在运算符前折行（续行缩进 +1）、**控制条件**（`if`/`while`/`switch`/`catch`/`foreach` 括号内）在顶层二元运算符前折行、**`for` 子句**在顶层 `;` 后折行（续行按「是否以运算符开头」缩进 +1/+2 级）；默认 0 = 不折行；含行注释的行不拆；
- `formatting.alignCaseValues`：`true` 时格式化把同一 `switch` 内 `case` 标签的值右对齐成列（`case   1:` / `case  10:`，列宽按该 switch 内最长的值），`default:` 不参与；默认 `false`（保持原样）。

**运行时配置**：客户端发送 `workspace/didChangeConfiguration`（`settings` 放在 `mortise` 对象下或直接放根对象）可更新
`compilerPath` / `args` / `libdirs` / `syslibdirs` / `inlayHints` / `formatting`，无需重启服务器；变更后清空库对象、工作区索引与语义引用缓存，
并对已打开文档重跑诊断。

若客户端配置了文件监视并上报 `workspace/didChangeWatchedFiles`，新建/删除/修改工作区文件也会触发同样的缓存失效与重建
（新建文件的符号无需重启即可被 `workspace/symbol`、定义跳转与诊断索引到）。

不传 `compilerPath` 时按扩展同一套顺序查找：PATH → 工作区的 `compiler/build/mortisec`
（`workspaceFolders` 由客户端传入）。

Neovim 配置示例（0.10+）：

```lua
vim.lsp.start({
  name = "mortise",
  cmd = { "node", "/path/to/repo/vscode-mortise/src/lsp/server.js" },
  root_dir = vim.fs.dirname(vim.fs.find({ "mortise-spec.md" }, { upward = true })[1]),
  init_options = { compilerPath = "/path/to/repo/compiler/build/mortisec" },
})
```

Helix（`languages.toml`）：

```toml
[language-server.mortise-lsp]
command = "node"
args = ["/path/to/repo/vscode-mortise/src/lsp/server.js"]

[[language]]
name = "mortise"
scope = "source.mortise"
file-types = ["mortise", "mor"]
language-servers = ["mortise-lsp"]
```

限制（MVP）：

- 编译范围 = 当前文件（未保存内容写成同目录快照）+ **随附标准库整棵源码**（`--stdlib`）+
  当前文件 import 闭包里的**工作区库单元源码**（按 `package`/`library namespace` 索引，一个库单元
  拆在多个文件里时全收；最多 24 个，每次按需重建索引、不缓存，见 `checkArgsFor` / `librarySourceIndex`）。随附 stdlib 走源码而不是预编译 `.lib`（第 931 轮）：元数据不带泛型参数表
  （`List<s64>` 会报 "cannot instantiate generic class ... from library metadata"）、且 `.lib` 的 `dep` 行
  会被消费方**传递加载**（编辑标准库库单元源码时报
  `duplicate declaration of class 'Iterable' in namespace 'iterable'`）—— 两类都只是编辑器里的假报错；
  普通源文件（非库单元）之间不互相并入，因此**跨普通源的符号解析仍是单文件语义**；
- 编译器诊断**不带文件名**（`sema error: line N col M` 只报行列），所以当 import 闭包里的**工作区库单元自身有错**
  时，那几条诊断会按行号落在**当前文档**上；旧实现（预编译 `.lib`）在这种情况下报的是
  `cannot resolve import`，同样不是真错 —— 两种都不理想，但前者至少能看到库里的真实错误文本；
- 列号按 UTF-16 换算，但编译器输出里的列对非 ASCII 行可能按字节/码点计数，中文出现在错误位置之前时列号可能偏差；
- `documentSymbol` 只作用于当前文档（符号来自 `mortisec --symbols-json` 的单文件快照）；
  `definition` / `references` / `rename` 会额外查工作区符号索引（只解析语法、按文件缓存；`didChange` 后失效重建，
  定义未命中时还会重建一次以覆盖运行期新建的工作区文件）；
- `definition` / `references` / `rename` 优先使用编译器语义引用（`mortisec --refs-json`）：**当前文档内**能区分同名局部变量/字段/方法，
  不会被词法近似误伤；声明落在外部 `.lib`（如随附 stdlib 的导入符号）时没有源码位置，回退到工作区索引/词法扫描；
- 精确引用/重命名会为每个候选工作区文件跑一次 `--refs-json`（上限 80 个文件，只扫描文本里出现该标识符的文件）；
  声明位于随附 stdlib 的符号只允许改当前文档，避免批量重命名改动仓库标准库；
- 无法解析（语义错误、外部 `.lib` 无源码位置）时回退工作区索引/词法路径，此时仍是近似；
- 语义高亮的注释由语法高亮负责（词法 token 不含注释）；token 长度/列按 UTF-16 计算，非 ASCII 行的列号可能偏差；
- 格式化会规整缩进与部分行内空白（括号内侧、`,`/`;`、控制关键字与 `(`、`{` 前），并把**一行里的多条语句/块拆成多行**（`for` 头部括号内不拆）；
  运算符空格：`= == != <= >= && || + - / % < >` 规范为两侧一个空格（一元 `+/-` 按前一个操作数/关键字识别）；
`*` / `&` / `!` / `~` 保持原样（类型后缀/解引用/一元），`<` / `>` 在后一个词首字母大写时按**泛型实参**处理不做拆分；
仍不做的：折行只在**实参列表 / 二元表达式 / 控制条件（含 `for` 子句）**处断行，不拆长字符串、泛型实参、无顶层断点的长单操作数与 `} else if` 行；跨行块注释的续行只按当前代码深度缩进（不保留注释内部对齐）；空行数量保留；`//` 行注释前空白压成一个；
`formatting.alignCaseValues` 只对齐**单行** `case 标签行` 的值列（`default:` 不参与；同一 switch 内按最长值补空格，用空格不用制表符）；
- 签名帮助按「光标前最近的未配对 `(`」判断调用；被调名在本文档/工作区符号索引里找不到时不返回（不猜）；
- 折叠范围由花括号配对 + `case` 分支 + 多行块注释 + 文件头 `import` 块产生（单行块注释/单行 case 分支不折叠；注释不嵌套按规范）；选择范围基于折叠块与行，不做 AST 级选择；
- 快速修复覆盖：拼写建议、删除未使用 import（本文件；以及一次跨文件删除**工作区全部**未使用 import——当前文件带未使用 import 诊断时提供，只读扫描工作区，上限 40 个文件）、未使用局部变量/形参/泛型类型参数/枚举常量重命名、删除未使用私有字段/私有方法（以上需 `args: ["--warnings"]` 产生警告诊断，两类删除带安全条件）、删除不可达语句（本地 lint）、插入 `default`（枚举 switch 覆盖检查）、删除不可达 catch（catch 覆盖检查）、插入显式窄化转换（窄化越界检查）、case 贯穿插入 `break;`（贯穿检查）；其它诊断暂无自动修复；
- 编译器**警告**（`--warnings`）会作为 severity=Warning 的诊断展示；默认不带 `--warnings`；
- 调用层级依赖语义引用的 calls：仅外部 `.lib`（无源码位置）的调用边可能缺失；跨库调用边以库源码作为额外输入时可用；
- 文档链接只覆盖**工作区**里能声明该 `package`/`namespace` 的源文件；随附 stdlib 与系统库不在工作区索引里 → 不生成链接；
- 代码镜头的引用计数只含工作区源文件（外部 `.lib` 的引用不计）；点击跳转需客户端支持 `mortise.showReferences` 命令（随扩展注册；其它客户端可忽略命令参数）；
- 工作区索引只覆盖工作区目录下的源文件，跨仓库/系统库（`/sys/lib`）里的声明不在索引中。

自检：

```
node tools/check-lsp.mjs
```

## MCP 服务器

除 LSP 外，本扩展还随附一个**零依赖 MCP（Model Context Protocol）服务器** `src/mcp/server.mjs`：
用 stdio + JSON-RPC 2.0（每行一条消息）把 Mortise 工具链暴露给 AI 客户端，让模型能直接
检查 / 编译 / 运行程序、格式化源码、读取符号与文档。

### 启动

```bash
# 直接在终端里跑（会等 MCP 客户端发消息；--help 看用法）
node src/mcp/server.mjs --root <仓库根目录> --compiler <仓库>/compiler/build/mortisec
```

`--root` 是工具路径的安全边界，**可重复传入**（多根工作区，每个根都是合法边界；默认 `$MORTISE_ROOT`，其次当前目录）；`--compiler` 默认按
`$MORTISE_COMPILER` → `PATH` → `<root>/compiler/build/mortisec` 查找。找不到编译器时服务器仍能启动
（`initialize` / `tools/list` / `resources` 可用），调用编译类工具时返回可操作的错误提示。

MCP 服务器**随 VSIX 一起分发**（payload 含 `src/mcp/*.mjs` 与 `src/lspclient.js`）：安装扩展后也可直接用
扩展目录里的入口 `~/.vscode/extensions/mortise.mortise-language-<版本>/src/mcp/server.mjs`
（`--compiler` 仍指向本机的 `mortisec`）。
扩展也提供命令 `Mortise: 复制 MCP 客户端配置`（`mortise.copyMcpConfig`）：按当前工作区与找到的编译器
路径生成同样的配置 JSON 并写入剪贴板

MCP 客户端配置（路径按本机替换；`mortise.copyMcpConfig` 会直接生成这段 JSON 到剪贴板）：

```json
{
  "mcpServers": {
    "mortise": {
      "command": "node",
      "args": [
        "/path/to/mortise/vscode-mortise/src/mcp/server.mjs",
        "--root", "/path/to/mortise",
        "--compiler", "/path/to/mortise/compiler/build/mortisec"
      ]
    }
  }
}
```

各客户端放哪里：

| 客户端 | 配置文件 | 备注 |
| --- | --- | --- |
| Claude Desktop | `claude_desktop_config.json`（macOS：`~/Library/Application Support/Claude/`；Windows：`%APPDATA%\Claude\`） | 顶层 `mcpServers`，改完需完全退出重启 |
| Cursor | 设置 → MCP → `mcp.json`（或项目内 `.cursor/mcp.json`） | 与上面结构一致 |
| Cline / Roo Code（VS Code 扩展） | 扩展设置里的 MCP Servers 面板（JSON 模式同一结构） | 支持 `resources` 与 `prompts` 面板 |
| Continue | `config.json` 的 `mcpServers` 段 | 结构一致 |
| 自写客户端 | 直接 `spawn` 上面 `args`（stdio JSON-RPC，逐行分隔） | 见下一节「协议细节」 |

多根工作区：重复传入 `--root`（`"--root", "/path/a", "--root", "/path/b"`）

排查：服务器启动失败时手动执行上面的命令（`--help` 用法、`--version` 版本）；
`MORTISE_MCP_DEBUG=1` 让 stderr 打印调试日志（协议日志走 `logging/setLevel`）

### 工具

| 工具 | 说明 | 主要参数 |
| --- | --- | --- |
| `mortise_version` | 编译器版本 / 路径 / 工作区根 / 运行环境 | — |
| `mortise_check` | 语义类型检查，返回 JSON 诊断 | `path` 或 `text`、`warnings`（默认 true）、`stdlib` |
| `mortise_build` | 编译成 Linux x86_64 ELF | `entry`、`out`（工作区内）、`debug` / `noGc` / `noIcf` / `boundsCheck` / `heapSize` |
| `mortise_run` | 编译到临时 ELF 后执行，返回退出码/stdout/stderr | `entry`、`args`、`stdin`、`timeoutMs`（默认 5000，上限 30000） |
| `mortise_format` | 用扩展内置格式化器格式化源码（同 LSP） | `text`、`options.{tabSize,insertSpaces,lineWidth,alignCaseValues}` |
| `mortise_symbols` | 声明级符号 JSON（`--symbols-json`） | `path` |
| `mortise_refs` | 语义引用/调用 JSON（`--refs-json`）：引用/声明位置 + caller→callee | `path`、`docOnly`（默认 true）、`stdlib` |
| `mortise_hover` | 某位置的悬停信息（关键字/类型/符号签名/局部变量类型），返回 markdown（复用 LSP hover；同一文件内容未变时不重复同步） | `path`、`line`（1-based）、`col`（1-based） |
| `mortise_definition` | 某位置的声明跳转（跨文件），返回每个命中位置的 URI 与 1-based 行列（复用 LSP definition） | `path`、`line`（1-based）、`col`（1-based） |
| `mortise_workspace_symbols` | 工作区符号搜索（复用 LSP workspace 索引）：按名字子串，带定义位置 | `query`、`limit`（默认 100） |
| `mortise_workspace_check` | 工作区诊断（复用 `workspace/diagnostic`）：每文件诊断（1-based 行列、severity 文本）+ 汇总（与 VS Code 侧共用同一扁平化逻辑） | `limit`（默认 50）、`warnings`（**真实生效**：true 用带 `--warnings` 的 LSP 会话，false 只报错误） |
| `mortise_deps` | 依赖 JSON（`--deps-json`） | `path`、`stdlib` |
| `mortise_tokens` | 词法 token JSON（`--tokens-json`） | `path` |

每个工具带 MCP `annotations`（只读/幂等提示）与 **`outputSchema`**（结构化输出契约）；返回对象的工具同时给 `structuredContent`（与文本等价的 JSON 对象，`check-mcp` 会按 schema 校验）。

### 进度

支持 MCP 进度：`tools/call` 的 `params._meta.progressToken` 非空时，长任务（`mortise_run` 编译/运行两阶段、
`mortise_workspace_check` 收集阶段）会推 `notifications/progress`（`{progressToken, progress, total?, message?}`）；
**不给 token 就不推送**。

### 取消

支持 `notifications/cancelled {requestId}`：服务器为每个请求准备 `AbortController`，取消时对
正在跑的 `mortisec` / 程序子进程发 **SIGKILL**，请求以 **`-32800`（RequestCancelled）** 收尾，
并推一条 `notice` 日志；取消后服务器照常可用。适合 `mortise_run` 里跑飞的程序。

### 日志

支持 MCP 日志协议：`logging/setLevel` 设置最低级别（`debug`/`info`/`notice`/`warning`/`error`/`critical`/`alert`/`emergency`，未知级别 → `-32602`），服务器通过 `notifications/message` 推送结构化日志（`logger: "mortise-mcp"`）——每次 `tools/call` 成功记 `debug`、失败记 `warning`（含耗时），设置级别本身记 `notice`。

### 提示词（prompts）

`prompts/list` 暴露 5 个内置工作流提示：`check-file`（检查单个文件）、`fix-file`（循环修复到干净）、
`workspace-health`（工作区体检 + 优先修复清单）、`explain-code`（结构/数据流解释）、`format-file`
（格式化差异）。每个提示都带 `arguments`（如 `path` / `limit`），`prompts/get` 会把参数填进提示正文。

### 资源（只读）

静态资源 41 个（`mortise://docs/*`、`mortise://spec`、`mortise://stdlib/*`、`mortise://examples/*` 等）+
工作区文件模板 `mortise://workspace/{+path}`。

**订阅**：`capabilities.resources.subscribe = true`；`resources/subscribe`（只在**已知资源**或工作区文件模板
解析出的工作区内文件上允许，其它 → `-32602`）后，服务器每 `MORTISE_MCP_WATCH_MS`（默认 1000ms，≥200）
检查一次文件指纹（mtime + size），变化时推 `notifications/resources/updated`；`resources/unsubscribe` 后停止。


`resources/list` 暴露仓库文档与标准库：`mortise://docs/*`（`docs/` 全部 Markdown）、`mortise://intro`、
`mortise://spec`、`mortise://stdlib/api`（标准库 API 总览）、`mortise://stdlib/source/<相对路径>`（标准库全部库源码，路径相对 `stdlib/mortise`，如 `mortise://stdlib/source/util/list`）；
另提供**模板资源** `mortise://workspace/{+path}`：只读读取 `--root` 工作区内任意文本文件（≤2 MiB，越界拒绝）。

### 安全与限制

- **路径边界**：所有文件参数都必须落在某个 `--root` 工作区内（可传多个），越界直接拒绝（`/etc/passwd` 这类会被拒）。
- **不经过 shell**：编译器调用一律 argv 直传；参数只来自白名单化的布尔/数值/路径选项。
- **协议通道隔离**：stdout 只写 JSON-RPC；日志走 stderr（`MORTISE_MCP_DEBUG=1` 打开详细日志）；
  `mortise_run` 的程序 stdin 与服务端协议 stdin 隔离，不会污染协议流。
- **平台**：编译产物是 Linux x86_64 ELF（与编译器 `--elf` 一致）；MCP 服务器本身是纯 Node，可在任意平台跑。
- **超时/输出上限**：编译 15 s、运行默认 5 s（可调到 30 s）；输出截断上限 256 KiB（stdout）/ 64 KiB（stderr）。

### 发布前检查

- **图标**：`icon.png`（128×128 RGBA，VSIX 用）与 `icon.svg`（矢量源）由 `tools/make-icon.py` **同一份几何参数**生成——深色圆角底 + 青色 M + 右下橙色「榫头」小方块（方块左上压住 M 右竖笔末端，`check-package` 用像素判定锁定「不露青边」）；改图标只需改脚本常量后重跑。
- **许可证**：`package.json` 为 `Apache-2.0`，仓库根 `LICENSE`（Apache-2.0 全文）+ `NOTICE`（归属声明）；**所有 `src/` 与 `tools/` 下的 JS/MJS 文件头都有 `SPDX-License-Identifier: Apache-2.0` 短标识**（`check-package` 逐个校验）；打包时 `LICENSE`/`NOTICE` 自动附在 VSIX 里（`extension/LICENSE`、`extension/NOTICE`）。
- `npm run check:package`：校验 Marketplace 元数据——许可证（SPDX + 全文 + NOTICE）、**CHANGELOG `[Unreleased]` 点名的工具/命令/设置必须真实存在**、图标 128×128 PNG、`galleryBanner`、
  `CHANGELOG.md` 的 `[Unreleased]` 与当前版本段、README 关键章节，以及 VSIX payload
  （icon / CHANGELOG / MCP 服务器 / LSP 客户端）。
- `repository` / `bugs` / `homepage`：**暂留空**（用户已确认后续提供），`check:package` 只以 `!` 提示、不判失败。
- 本地打包：`npm run build`（不联网）；上架：`npx @vscode/vsce publish`（需要 publisher 账号与
  Personal Access Token，本仓库未配置；CI 示例可按需添加）。

### MCP 自检

```bash
cd vscode-mortise
node tools/check-mcp.mjs    # 真实拉起服务器，跑完 initialize → tools/resources → 退出共 16 组检查
node tools/check-mcp-docs.mjs   # 工具清单 ↔ 本文工具表一致性（不需要编译器）
```

（完整门禁见文末「[自检](#自检)」小节。）

## 设置

| 设置 | 默认 | 说明 |
| --- | --- | --- |
| `mortise.diagnostics.enabled` | `true` | 本地轻量语法规则诊断：跳转之后的不可达语句、括号不平衡（不依赖编译器） |
| `mortise.diagnostics.severity` | `warning` | 本地诊断级别：`warning` / `error` / `off`（off 关闭） |
| `mortise.diagnostics.compiler` | `true` | 打开或保存时调用 `mortisec check`，把编译器诊断显示为问题；未保存内容用同目录临时快照检查 |
| `mortise.diagnostics.compilerOnType` | `false` | 输入时也运行编译器检查（默认只在打开与保存时） |
| `mortise.compiler.path` | `""` | `mortisec` 可执行文件路径；留空则依次查找 PATH 与 `<工作区>/compiler/build/mortisec` |
| `mortise.compiler.args` | `[]` | 传给 `mortisec` 的额外参数（如 `--lib build/mylib.lib`） |
| `mortise.stdlib.path` | `""` | 标准库目录（`stdlib/mortise`，分层布局；填仓库根、`stdlib`、`mortise` 任一层都能归一到这一层，迁移前的旧设置（`…/mortise/lang`）也向上归一）。留空时依次查找：`$MORTISE_STDLIB` → 每个工作区根下的 `stdlib/mortise` → `mortisec` 上两级（仓库布局）→ **从 `mortisec` 目录逐级向上**（覆盖 `/opt/x/bin`、`x/build` 这类布局）→ **PATH 中其它 `mortisec` 旁** → 扩展目录上两级 → 扩展目录内；判定靠**递归**找 `.mortise`（根下只有层目录）；找不到会写进输出通道提示；**修改后会自动重启语言服务器**（不必重载窗口） |
| `mortise.inlayHints.keywordNames` | `false` | 在每个关键字后就地显示中文名（行内提示） |
| `mortise.inlayHints.parameterNames` | `false` | 在调用点每个实参前显示形参名（行内提示；需要能找到编译器） |
| `mortise.inlayHints.referenceCounts` | `true` | 在声明（类/接口/枚举/函数/方法）签名的**右侧**显示「N 处引用」（行内提示）。开启时不再发代码镜头，避免同一信息在行上方与行尾各出现一次；关掉即回退到代码镜头 |
| `mortise.formatting.lineWidth` | `0` | 格式化折行宽度：>0 时把长实参列表按顶层逗号折行、长二元表达式/控制条件在顶层运算符前折行、`for` 子句在 `;` 后折行；0 = 不折行（LSP `formatting.lineWidth` 同义） |
| `mortise.formatting.alignCaseValues` | `false` | 格式化时把同一 `switch` 内 `case` 标签的值右对齐成列（如 `case   1:` / `case  10:`；LSP `formatting.alignCaseValues` 同义） |
| `mortise.lsp.enabled` | `false` | **实验性**：启用内置 LSP 客户端（`src/lspclient.js` + `src/lspwiring.js`），诊断/悬停/补全/跳转/引用/重命名/格式化/代码操作/代码镜头/行内提示/类型层级/调用层级/语义高亮改由 `src/lsp/server.js` 提供；**切换后需重载窗口**（会弹提示 + 「立即重载」按钮） |
| `mortise.lsp.trace` | `false` | LSP 客户端把收到的通知方法名写到「Mortise」输出通道（调试用） |

## 命令与状态栏

| 命令 id | 命令面板标题 | 作用 |
| --- | --- | --- |
| `mortise.checkFile` | Mortise: 用编译器检查当前文件 | 立即用 `mortisec check` 检查当前文件（含未保存内容），刷新诊断并弹结果 |
| `mortise.checkWorkspace` | Mortise: 检查整个工作区 | 对工作区源文件跑一次诊断（LSP 模式走 `workspace/diagnostic`，默认模式逐文件 `mortisec check`；上限 50 文件）：结果**写入独立的只读诊断集合**（问题面板可见，来源 `mortise（工作区）`）并弹汇总；之后**保存文件只增量刷新该文件条目**（修好即消失、再出错即恢复）；关闭文件即移除条目，**关闭最后一个 Mortise 文件或工作区文件夹变化时整表清空**，删除/重命名文件会剪掉对应条目（含旧 URI） |
| `mortise.showOutput` | Mortise: 打开输出通道 | 打开「Mortise」输出面板（检查耗时、编译器路径、MCP 配置等日志） |
| `mortise.statusMenu` | Mortise: 状态栏菜单 | **点击状态栏 `Mortise`** 弹出快捷菜单（打开输出/检查文件/检查工作区/重启语言服务器〔仅 LSP 模式〕/复制 MCP 配置） |
| `mortise.restartLsp` | Mortise: 重启语言服务器 | 关闭并重新拉起 LSP 客户端（provider 先 dispose 再重注册），**不需要重载窗口**；LSP 未启用时提示先开启设置 |
| `mortise.copyMcpConfig` | Mortise: 复制 MCP 客户端配置 | 生成 `mcpServers.mortise` 配置 JSON（服务器入口 + `--root` + `--compiler`）到剪贴板 |
| `mortise.openDoc` / `mortise.showReferences` | —（内部命令） | 悬停里的文档链接、代码镜头「N 处引用」点击时调用 |

状态栏左侧显示 **Mortise**（找到 `mortisec`）或 **Mortise ⚠**（未找到）；悬停显示编译器路径与设置提示，
点击打开输出通道。修改 `mortise.compiler.path` 等设置后自动刷新。

## 诊断

### 本地轻量规则

| 规则 | 判定 | 级别 |
| --- | --- | --- |
| 跳转之后有语句（`unreachable-after-jump`） | 跳转（`return` / `break` / `continue` / `throw`）是该行第一个标记且同行有 `;`；下一非空行与它同层、不以 `}` 开头 → 报「不会执行」 | `warning` |
| 不报的合法写法 | 上一非空行是没有花括号的控制头（`if (c)` 换行接 `return`）、`if (c) return 1; return 2;` 同行、嵌套块里的 `return`、注释与字符串里的关键字 | — |
| 括号不平衡（`unbalanced-brackets`） | 花括号 / 圆括号提前闭合或未闭合 | `error` |

本地规则随输入实时刷新，不依赖 `mortisec`。

### 编译器诊断

- 触发时机：打开 `mortise` 文件、保存时各跑一次；勾选 `mortise.diagnostics.compilerOnType` 时，输入停止 800 ms 后再跑一次（默认关）。手动命令 `mortise.checkFile` 随时可跑。
- 未保存修改：**不跳过**。文档有未保存内容时，先把编辑器内容写到同目录临时快照 `.mortise-check-<主文件名>-<序号>.mortise`，用快照跑 `mortisec check`，跑完立即删除（删除失败只记输出通道），诊断的行列仍映射回编辑器；保存后改用磁盘文件。目录不可写导致快照写失败时跳过本次检查并写输出通道，不弹窗。
- 查找 `mortisec`：`mortise.compiler.path`（非空且文件存在）→ `PATH` → 每个工作区的 `<工作区>/compiler/build/mortisec`。都找不到时不弹窗，只在输出通道 `Mortise` 里提示一次；改了 `mortise.compiler.path` 后会重新提示。
- 额外参数：`mortise.compiler.args` 原样追加在文件路径之后，实际命令形如 `mortisec check <file> --lib build/mylib.lib`。import 了 `.lib` 库或标准库、编译器需要库元数据时用它传 `--lib` / `--libdir`。
- 显示内容：词法 / 语法 / 语义错误，来源为 `mortisec`；没有行列的命令行级错误（如库找不到）显示为文件级问题；`semantic check passed` / `semantic check failed` 汇总行与 warning 行不显示。
- 超时：单次检查 10 秒，超时或启动失败显示为文件级问题。
- 手动检查：命令面板 → `Mortise: 用编译器检查当前文件`（命令 id `mortise.checkFile`）。立即检查当前文件（含未保存内容，走临时快照）并刷新本地诊断，成功弹「编译器检查通过」或「N 条编译器诊断」；不受 `mortise.diagnostics.compiler` 关闭影响。
- 输出通道：输出面板（`Ctrl+Shift+U`）选择 `Mortise`，里面记录每次检查的文件、通过 / 失败、诊断条数、耗时与所用的 `mortisec` 路径。

## 安装

开发调试（改 grammar 即时看效果）

```
code vscode-mortise
# VS Code 里按 F5 → 新窗口打开 samples/showcase.mortise
```

本地打包安装（不需要网络）

```
cd vscode-mortise
python3 tools/build-vsix.py                       # 产物 dist/mortise-language-0.2.0.vsix
code --install-extension dist/mortise-language-0.2.0.vsix --force
# 重载窗口：Ctrl+Shift+P → Developer: Reload Window
code --list-extensions | grep mortise             # 应输出 mortise.mortise-language
```

插件的扩展目录入口必须是**真实目录**：VS Code 的扩展扫描会跳过指向目录的符号链接，并在
`~/.vscode/extensions/.obsolete` 里把它标成已移除，结果 `extensions.json` 不收录、语言不生效。

手工安装（不用 VSIX）

```
mkdir -p ~/.vscode/extensions/mortise.mortise-language-0.2.0
cp -r package.json language-configuration.json syntaxes snippets src README.md \
      ~/.vscode/extensions/mortise.mortise-language-0.2.0/
```

打包 VSIX 也可以用 vsce（需要网络）

```
npx @vscode/vsce package
```

## 自检

```
cd vscode-mortise
npm run check           # 自检元检查 + 文档数字 + grammar + extension + 激活冒烟 + 工作区诊断(纯函数+流程) + 打包元数据 + MCP 文档 + LSP 文档/转换/适配层/客户端 + LSP 端到端 + MCP 端到端
npm run check:corpus    # 同上，再加编译器真实用例当语料
npm run check:activate  # fake vscode 真跑 activate/deactivate（抓激活期异常）
npm run check:stdlib    # 标准库定位顺序自检（设置/env/工作区根/编译器/扩展目录/未命中文案）
npm run check:workspacediag # 工作区诊断扁平化纯函数单测
npm run check:workspaceflow # 工作区检查 → 问题面板 → 保存增量 → 集合生命周期的端到端自检
npm run check:meta      # 自检体系自身的元检查（工具↔脚本↔聚合链↔README 是否接齐）
npm run check:package   # 打包/发布元数据（icon/CHANGELOG/README 章节/VSIX payload）
npm run check:vsix      # 解开 dist/*.vsix，验证包内 MCP/LSP 服务器能跑、扩展能 activate
npm run check:lspconvert # LSP 响应 → 描述对象转换单测
npm run check:lspwiring # LSP → VS Code 适配层单测（fake vscode）
npm run check:lspclient # LSP 客户端传输自检（真实 LSP 服务器，无需 VS Code）
npm run check:mcp-docs  # MCP 工具清单 ↔ README 工具表一致性（不需要编译器）
npm run check:doc-numbers # 文档里的数字（工具数/组数/方法数）↔ 实现实算值
npm run check:mcp       # 只跑 MCP 服务器端到端自检
npm run check:engine    # 用 VS Code 自带 textmate + oniguruma 真跑 grammar（可加 -- --corpus）
npm run build           # 打包 VSIX（只要 payload 清单用 python3 tools/build-vsix.py --dry-run）
```

| 命令 | 查什么 |
| --- | --- |
| `npm run check`（`node tools/check-meta.mjs && node tools/check-grammar.mjs && node tools/check-extension.mjs && node tools/check-activate.mjs && node tools/check-stdlib-detect.mjs && node tools/check-workspacediag.mjs && node tools/check-workspaceflow.mjs && node tools/check-package.mjs && node tools/check-vsix.mjs && node tools/check-mcp-docs.mjs && node tools/check-doc-numbers.mjs && node tools/check-lsp-docs.mjs && node tools/check-lspconvert.mjs && node tools/check-lspwiring.mjs && node tools/check-lspclient.mjs && node tools/check-lsp.mjs && node tools/check-mcp.mjs`） | 词表与顺序、正则写法、清单一致性；关键字 / 基础类型与规范双向一致、上下文关键字与保留字表不相交、docs 映射、codicon 图标真实存在、诊断规则单测、悬停 / 补全数据、**设置项与代码一致（13 项）**、**命令表与 `COMMANDS` 双向一致**、snippets 结构、**import 补全命名空间表与仓库 stdlib 一致**；**LSP 能力与 README 双向一致**（dispatch/capabilities ↔ README 方法名，允许后缀简写；当前 **44 个 LSP 方法**）；**自检元检查 1 组**（工具↔脚本↔聚合链↔README 是否接齐）、**激活冒烟**（默认模式含 **restartLsp 未启用提示** 与 **状态栏菜单** / LSP 开关切换提示重载 / **多根 LSP 模式含 restartLsp 重启与含重启项的状态栏菜单**）、**标准库定位 3 组**、**工作区诊断扁平化 4 组**、**工作区检查流程 6 组**（命令→集合→保存增量→关闭移除→集合生命周期→惰性）、**打包元数据 1 组**、**打包产物 4 组**（解包/包内 MCP/包内 LSP/包内扩展 activate）、**MCP 工具 ↔ README 一致性 1 组**（名称/必填参数/schema 字段）、**文档数字 ↔ 实现 1 组**（工具数/prompts/组数/LSP 方法数）、**LSP 端到端 81 项**、**LSP 转换 6 组**、**LSP 适配层 8 组**（含多根路由：归属分派/工作区合并/文件操作分桶/嵌套根/update）、**LSP 客户端传输 7 组**与 **MCP 端到端 23 组**（含多根工作区、资源订阅、prompts、日志、**进度**、**请求取消**、LSP 查询与文档同步缓存） |
| `npm run check:corpus`（两者加 `--corpus`） | 在上面基础上把编译器真实用例当语料：着色不误判、本地诊断误报不超预算；`check-grammar` 还会在有编译器时实跑样例（keywords 过 `parse`、showcase 过 `check`） |
| `npm run check:engine`（`node tools/check-with-vscode-engine.mjs`） | 用 VS Code 安装目录里的 textmate + oniguruma 真跑整份 grammar，抓只在真引擎下暴露的正则问题；`--corpus` 可加语料 |
| `npm run build`（`python3 tools/build-vsix.py`） | 从 package.json 推导 payload 并打包 `dist/mortise-language-0.2.0.vsix`；`python3 tools/build-vsix.py --dry-run` 只打印 payload 清单 |

## 已知缺陷

字符类里的裸 `[` 在 JS 正则里是字面量、在 Oniguruma 里非法。一条非法正则会让**整份 grammar 编译失败**，
症状是「全文件都不着色」（括号颜色来自编辑器内置的括号配对，易被误读为 grammar 生效）。
`check-with-vscode-engine.mjs` 覆盖只在真引擎下暴露的正则问题。

改 grammar 后重载窗口：`Ctrl+Shift+P` → `Developer: Reload Window`；语法高亮不随文件保存热更新。

## 样例

| 文件 | 用途 |
| --- | --- |
| `samples/keywords.mortise` | 词法覆盖样例：规范 §2.3 的 40 个关键字、§3.1 的 17 个基础类型各至少出现一次，用于核对着色（通过 `mortisec parse`，不保证过语义检查） |
| `samples/showcase.mortise` | 自包含语法回归样例：泛型、copy class、接口 / override、抽象类、enum、变参、foreach、try/catch/finally、`?:`、new 数组、指针 / 引用、注解；`mortisec check` 通过，`--elf` 构建后 `chmod +x` 运行退出码 0 |

## 范围与限制

- 扩展只做语法高亮、本地轻量诊断、悬停、补全与代码片段，**不做语义分析**：类型、作用域、所有权等语义以编译器为准。
- 错误提示来自 `mortisec`：扩展只负责调用与展示，诊断文本与行号以编译器输出为准。
- `from` / `transform` / `move` / `iteration` / `finally` / `in` / `require` 是**上下文关键字**：不在保留字表里，只在语法形态明确的位置按关键字识别（from/transform/iteration 仅在类成员声明形态、require 仅在泛型参数表里、move 仅在 foreach 的 `in` 之后、finally/in 由 parser 按文本匹配）；grammar 只在声明形态高亮，与它们同名的变量/字段/方法仍然合法。
- 着色对应规范章节：§2.1 注释、§2.2 标识符、§2.3 关键字、§2.4 字面量、§3.1 基础类型、§15.3 `uptr` / `sptr`。

## 文档导航

| 位置 | 内容 |
| --- | --- |
| [`mortise-spec.md`](../mortise-spec.md) | 语言规范，文档与实现冲突时以规范为准 |
| [`docs/README.md`](../docs/README.md) | 用户文档入口 |
| [01 语言概览](../docs/01-语言概览.md) | 语言定位、快速开始、与 C++/Java 的差异 |
| [02 词法与类型](../docs/02-词法与类型.md) | 注释、关键字、字面量、基础类型、数组、指针与引用 |
| [03 声明、作用域与表达式](../docs/03-声明、作用域与表达式.md) | 顶层声明、变量与 `final`、函数、运算符 |
| [04 语句与控制流](../docs/04-语句与控制流.md) | `if` / `for` / `while` / `foreach` / `switch` / `try` / `catch` |
| [05 类、接口与泛型](../docs/05-类、接口与泛型.md) | 类、构造与析构、继承、接口、泛型、枚举、`copy class`、注解 |
| [06 所有权、内存与生命周期](../docs/06-所有权、内存与生命周期.md) | 所有权与移动、借用、堆与数组、裸指针 |
| [07 模块、库与工具链](../docs/07-模块、库与工具链.md) | 编译单元与模块、`.lib`、`mortise` 子命令、构建与测试 |
| [08 内置注解与标准库](../docs/08-内置注解与标准库.md) | 内置注解、语言级内置能力、标准库边界 |

悬停与补全里的「语言文档」链接调用 `mortise.openDoc` 命令，按 `docs/` 章节与标题打开对应文件；需要把本仓库作为工作区打开。

## 核对 scope

VS Code 里 `Ctrl+Shift+P` → `Developer: Inspect Editor Tokens and Scopes`，点击任意词可看它命中的 scope 与颜色主题来源。
