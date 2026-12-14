# Changelog

本文件记录 `idea-mortise`（JetBrains IDEA 插件）的可见变更。格式按 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)。

## [未发布] - 2026-12-15

### 新增

- **编译器内建命名空间接入**：`sys::` / `memory::` 的函数不在符号索引与标准库里，
  以前在编辑器里既补不出来也看不到文档（LSP 关闭时完全没有）。新增
  `com.mortise.idea.lang.MortiseBuiltins`（memory 3 项 + sys 39 项：宿主 I/O、原子操作、线程 / 协程、
  futex），接到补全（`sys::` / `memory::` 成员与命名空间本体）、快速文档（限定成员给签名，命名空间给成员概览）、
  参数提示（`sys::write(` 给签名并高亮当前实参）。语言服务器的 `BUILTIN_NS_FUNCS` 同步补齐到同一份词表；
  `MortiseBuiltinsTableTest` 逐项核对 Java 词表与 LSP 词表、并用 `mortisec --check` 确认编译器仍然认识每一项（带一条负例）
- **`require` 上下文关键字**：泛型声明的 `<T require A & B>` 里，`require` 以前按普通标识符着色，
  词表、补全与文档里也没有它。现在进 `MortiseKeywords` 的上下文关键字组（词表 6 → 7），
  `MortiseContextualWords` 在类型声明的泛型参数表里着色，作变量 / 字段 / 方法名时保持标识符样式；
  `vscode-mortise` 的 `keywords.js`、tmLanguage grammar 与两份自检脚本同步（grammar 侧只用前瞻，
  不改保留字表）
- **工具链信息带编译器版本**：`mortisec --version` 的 `mortisec <版本> / abi / commit / target` 合成一行
  显示在工具链弹窗与「Mortise」面板（`CompilerRunner.version`，后台线程执行，EDT 上直接跳过）；
  取不到时显示「未知」

### 修复

- **`MortiseKeywords` 的保留字计数**：注释写 42 个，实际与规范 §2.3 一致为 40 个
- **`check-lang.mjs` 的泛型样例**：`GENERIC_LT` / `GENERIC_GT` / `TYPE_ARGUMENT` 样例还在用旧的
  `<T extends X>` 写法，改成 `<T require X>`；另加一条静态检查：词表里的每个上下文关键字都必须出现在
  `MortiseContextualWords` 里
- **成员补全只在刚敲完分隔符时触发**：`obj.fie` / `sys::wr` 这类已输入一段成员名的位置被
  `isQualifiedPosition` 判成普通位置，落到全局符号补全（看不到成员）。现在先跳过已输入的标识符再看分隔符；
  `import pkg.ns::Ma` 仍优先走 import 补全（import 分支移到成员分支之前）
- **单测在没有显示环境时无法运行**：GTK L&F 初始化失败会让所有打开编辑器的用例报错；
  `tasks.test` 新增 `-PtestHeadless=true` 开关（默认 `false`，行为不变），图标尺寸用例在 headless 下跳过
  （固有尺寸由 `tools/check-icon.mjs` 覆盖），容器 / CI 可跑全部用例

## [0.2.0] - 2026-12-13

### 修复

- **上下文关键字被当成保留字着色**：`from` / `transform` / `move` / `iteration` 退出保留字表后，词法器仍按关键字输出，导致 `s32 from = 1;` 这类**标识符用法**也被染成关键字色。现在词法器按编译器语义一律输出标识符，新增 `MortiseContextualWords` 判定声明位置、`MortiseContextualKeywordAnnotator` 只在 `from <类型> <变量> {` / `transform <类型> {` / `iteration <类型> [;|{]` / `foreach (... in move ...)` / `finally {` 等位置叠加关键字颜色；`from` 等作变量/字段/方法名时保持普通标识符样式。
- **插件升级后仍跑旧 Node 运行时**：`RuntimeInstaller` 原来按**插件版本号**缓存解压结果
  （`mortise-runtime/0.1.0`），只要 `.complete` 标记在就跳过解包 ⇒ 开发期版本号常年不变，
  改了运行时源码（LSP/MCP）后 IDEA 一直用旧副本。现在缓存目录名带**负载内容指纹**
  （manifest 每个文件名字+字节的 SHA-256，取前 12 位十六进制），内容一变就换目录并重新解包；
  同时清理同一版本号下的旧指纹目录。新增 `RuntimeInstallerTest` 锁定该行为。
- **`./gradlew` 报 `Cannot find a Java installation … {languageVersion=25}`**：新增
  `tools/gen-config.sh` 把一个 `javac ≥ 25` 的 JDK 登记到 `~/.gradle/gradle.properties`
  （Gradle 只在启动早期读该属性，写在构建脚本里无效）；`build.sh` / `check.sh` 内置
  `MORTISE_JAVA_HOME` → IDE `jbr` → 系统 JDK 的回退；字节码目标固定 `release = 25`，
  因此用更高版本 JDK（如 27）也能构建。
- **补全同名重复**：LSP 运行中本地补全只保留服务器缺的局部变量与形参，声明级符号、关键字、类型与成员交给服务器；
  服务器条目被选中时由 `MortiseLspCompletionSupport` 补 `import`。服务端补上驼峰缩写匹配（`IM` → `IntHashMap`），
  枚举常量不再进裸名补全
- **声明扫描行号偏移**：`MortiseSourceScanner.lineOf` 对非行首偏移用 `-found` 取插入点，方法 / 字段 / 局部变量
  的行号多算 1（类声明因为偏移正好在行首不受影响）；改为 `-found - 1`，并加行号回归测试
- 格式化器把 `new T[]{...}` 的花括号当成代码块 → 拆行并在 `}` 后插分号，产出**语法错误**的代码（LSP 侧修复，插件复用同一份 `format.js`）
- **语言服务器在真实工程里 OOM 退出**：磁盘文件的 `--refs-json` 没带 `--refs-doc-only`，一次调用把整棵标准库的引用
  （实测约 3.9 MB）都带回来；代码镜头与行内引用计数并发 resolve 时，同一批文件被每个请求各跑一遍，缓存无上限，
  Node 堆涨到 4 GB 后退出。现在磁盘 refs 只导出目标文件、在途请求合并、编译器并发上限 2、缓存上限 256 条；
  41 个代码镜头并发 resolve 的峰值 RSS 从 290 MB 降到 80 MB，耗时从 20.9 s 降到 8.5 s，二次 resolve 命中缓存（2 ms）
- **语言服务器意外退出后不恢复**：新增 `MortiseLspRestartPolicy`，按 0.5 / 1 / 2 秒退避自动重启，
  5 分钟窗口内最多 3 次，稳定运行 60 秒后清空计数；`MortiseLspListener` 在自动重启与达到上限时分别写日志与通知

### 新增

- **插件动态卸载时 NPE**：`MortiseSymbolIndex.dispose` 在类加载器卸载阶段再取 `MortiseSettings` 会得到 null，
  日志里出现 `NullPointerException`；现在卸载阶段只做尽力清理，不重新拉起设置服务
- **字符串 / 注释里不再自动补括号**：平台的通用括号补全在字面量里也会插入闭合符；新增 typed handler
  在字符/注释位置延后删除平台补的 `)` / `]` / `}`，代码区保持平台默认行为
- **平台 New Project 向导接入**：注册 `directoryProjectGenerator`，向导里选择 Mortise 即可生成
  `src/main.mortise` 骨架并加入模块内容根；Tools 菜单的独立创建动作保留
- **新建 Mortise 项目骨架**：`Tools → 新建 Mortise 项目…` 选择目录生成 `src/main.mortise`
  （package / stdio import / main），已存在时不覆盖
- **设置页「自动填入」**：一次把检测到的 mortisec / 标准库 / Node 路径写进输入框，找不到时给提示
- **设置页工具链校验**：路径字段填了非空值时在 Apply 前校验文件 / 目录是否存在，错误直接提示；
  新增「检测工具链」按钮显示实际定位结果
- **本地重命名（Shift+F6）**：LSP 不在时注册 `renameHandler`，按当前文件同名标识符改名；
  局部变量 / 形参按函数体范围，字段 / 方法 / 类型按整个文件；库单元顶层符号拒绝本地重命名，
  避免改坏其它文件的 import 引用；LSP 运行中让位给语言服务器
- **LSP 关闭时的 import 补全**：`import mortise.util.` 补命名空间路径（选中后自动补 `::`），
  `import mortise.util.map::Ma` 补单元成员；路径来自工程库单元与标准库的 unitPath
- **LSP 关闭时的成员补全**：`w.` / `this.` / `a.b.` 从变量/字段类型解析成员，
  当前文件与工程/标准库类型都支持；LSP 运行中仍由服务器提供
- **转到类（Ctrl+N）**：LSP 不在时只列打开文档的顶层类型、工程库单元与标准库类型；LSP 运行中让位
- **查找引用（Ctrl+Alt+F7）**：LSP 不在时注册 `findUsagesHandlerFactory`，在当前文件里收集同名标识符；
  局部变量 / 形参按所在函数体作用域过滤，字段 / 方法 / 类型按整个文件；库单元顶层符号扩展到工程内所有
  Mortise 文件
- **转到符号（Ctrl+Alt+Shift+N）**：LSP 不在时搜索打开文档的顶层类型 / 函数、工程库单元与标准库，
  选中后打开文件并跳到声明行；LSP 运行中让位给语言服务器
- **缺失符号一键 import**：LSP 不在时，编译器 `unknown type` / `undefined function` 诊断附带「导入 unit::Name」
  Alt+Enter 修复；从工程 / 标准库索引找可 import 的类型或函数，同单元不重复插入
- **import 路径跳转**：`import mortise.util.map::Map` 上 Ctrl+B 直接打开单元文件；带成员时跳到该成员声明
- **跳转声明（Ctrl+B / Ctrl+Click）**：LSP 不在时按当前文件、工程库单元与标准库索引解析同名声明，
  支持类型、字段、方法与局部变量；只返回源码里能定位到的 PSI 元素，找不到时让平台继续尝试其它 handler
- **结构视图（大纲 / 面包屑）**：LSP 运行时委托平台注册的 LSP structure view factory；LSP 不在时用本地扫描生成
  类型、字段、方法、构造器、顶层函数与枚举常量，点击条目跳到声明行
- **原生「重新格式化代码」与保存时格式化**：注册 `AsyncDocumentFormattingService`，LSP 关闭或不可用时接管
  IDE 的 `Ctrl+Alt+L` 与保存动作（全文 / 选区按行，CRLF 保持）；插件动作不再覆盖 `Ctrl+Alt+L`
- **参数提示（Ctrl+P）**：LSP 关闭或不可用时，按当前调用（含嵌套调用）从当前文件 / 工程 / 标准库的声明里取签名，
  显示完整签名并按顶层逗号计算当前实参序号；LSP 运行中由服务器签名帮助接管
- **未使用局部变量 inspection**：LSP 关闭时标出只出现一次的局部变量，提供删除整行修复；形参不标
- **未使用 import inspection**：LSP 关闭时把未使用的成员导入标成未使用符号，提供 Alt+Enter 删除修复；
  通配/路径导入不标，避免误删
- **优化导入删除未使用成员**：LSP 关闭时先删除没有被正文引用的 `import path::Member`，再排序去重；
  通配导入与路径导入保守保留，避免误删
- **原生优化导入（Ctrl+Alt+O）**：LSP 关闭或不可用时，文件头 `import` 按文本排序并去重，注释 / 字符串里的
  import 不参与，CRLF 保持；LSP 运行中由语言服务器的 `source.organizeImports` 处理，本地实现让位
- **import 路径文档**：`import mortise.util.map` 上 Ctrl+Q 显示单元路径与顶层成员概览
- **快速文档（Ctrl+Q / Ctrl+鼠标悬停）**：LSP 关闭或未运行时，关键字 / 基础类型 / 上下文关键字显示中文名、
  语义；当前文件的类、接口、枚举、方法、字段、局部变量显示种类、签名、容器、单元与行号。
  LSP 真正运行（客户端状态 Running）时让位给服务器，避免两份文档叠加；启动中或崩溃后仍可用本地文档
- **本地符号补全（标准库 + 工程 + 当前文件作用域）**：输入 `Ma` 能搜到标准库 `Map`、`IM` 驼峰命中 `IntHashMap`。
  新增 `com.mortise.idea.symbols`：`MortiseSourceScanner` 用词法器按编译器声明规则提取类型 / 函数 / 字段 / 方法 /
  构造器 / 枚举常量 / 形参 / 局部变量（带作用域偏移），`MortiseSymbolIndex` 按工程缓存工程库单元与标准库
  （打开中的文档优先，未保存编辑可见；按文件修改戳增量重扫；PSI 变化与设置变更时失效），
  `MortiseSymbolCompletion` 做大小写不敏感 + 驼峰匹配、权限过滤（`public` / 同 package / 同 namespace / `self`）、
  按距光标远近排序（局部变量 → 外层类成员 → 本文档 → 工程 → 标准库）、单次上限 600 条，
  `MortiseImportInsertHandler` 在选中跨单元类型/函数时自动补 `import pkg.ns::Name;`（已有精确/通配 import、
  同单元时不重复插入；注释/字符串里的 `import` 不算已导入）。补全候选只含可裸名引用的声明：枚举常量需
  `Type.Const` 限定访问，构造器与类型同名，二者都不进裸名列表。LSP 关闭时这条路径完整可用，
  LSP 开启时两者叠加。
- 扫描器边角：初始化式里的数组字面量花括号不再让语句扫描提前结束（此前后续方法被当成顶层函数、自动 import
  会插入不存在的成员）；局部变量按作用域链记录（函数体 + 逐层嵌套块），块外不再提示块内变量；驼峰匹配收紧为
  「大写跳驼峰、小写连续」，`Ma` 不再命中 `MutexGuard` / `mkdirAll` 这类跨词子序列。
- 符号索引预热：项目打开时后台扫一遍工程与标准库，第一次补全不再付首次构建时间（`MortiseStartupActivity`）
- 随插件分发的语言服务器同步接入标准库符号：`textDocument/completion` 新增独立的标准库顶层声明索引
  （不占工作区索引的 200 文件预算，`sortText` 组 4 排在当前文档/工作区之后，三类失效通知后重建），
  LSP 开启时与本地补全叠加；成员补全在接收者类型解析不出时不再回落全局（`s32 w = 0; w.` 从 562 项降为 0 项）；
  同时修「空工作区首次补全 `buildWorkspaceIndex` 返回 null 崩溃」的既有缺陷
- `MortiseScannerParityTest`：逐文件比较扫描器与编译器 `--symbols-json` 的顶层声明（名称 / 种类 / 枚举常量），
  防止手写扫描规则随语言演进漂移；实测标准库 56 个文件 + `examples` 13 个文件（69 个）一致
- `MortiseRealStdlibTest`：用仓库里真实标准库（56 个公开类型）验证 `Ma` → `Map`、`IM` → `IntHashMap`、
  `Ar` → `ArrayList`，并验证工程库单元与真实标准库同时可见；标准库布局或工具链定位变化会直接失败
- 文件类型 `.mortise` / `.mor`，语言 id `mortise`，独立图标
- 支持编译器新语法 **数组字面量 `new T[]{...}`** 与 **升序填充糖 `{1,,9}`**（第 901/902 轮）：
  高亮 / 词法不粘连、LSP 格式化不把字面量花括号当代码块拆行、新增片段 `newarrlit`
- 语法高亮：注释、字符串、字符、数字、注解、关键字（含 `finally` / `in`）、基础类型、内置常量、运算符、泛型
- 颜色设置页与 Default / Darcula 两套配色
- 注释器、括号匹配、折叠（花括号、`case` 分支、块注释、`import` 块）、引号处理
- 关键字 / 上下文关键字 / 基础类型补全（与上面的符号补全同一条本地路径，LSP 关闭时也完整可用）
- 编译器诊断：`mortisec --check --diagnostics-json`，支持未保存内容快照
- LSP 语言服务器接入：随插件分发零依赖 Node 服务器，诊断 / 悬停 / 补全 / 定义 / 引用 / 重命名 / 格式化 / 代码操作 / 行内提示 / 语义高亮
- 设置页：编译器路径、标准库路径、Node 路径、额外参数、LSP 开关、诊断开关、警告开关、行内提示、格式化选项
- 状态栏组件：工具链就绪状态，点击弹快捷菜单
- 命令：检查当前文件、检查工作区、重启语言服务器、复制 MCP 配置、显示工具链信息
- 编辑器顶部提示：找不到 `mortisec` / Node / 标准库时提示一次
- MCP：随插件分发 Node MCP 服务器，并向 IDE 内置 MCP 服务器贡献 Mortise 工具
- 运行程序：Run Configuration「Mortise 程序」（编译成 ELF 后执行），支持程序参数、工作目录、
  `-g` / `--bounds-check` / `--check-leaks` / `--nil-check` / `--warnings` / `--no-gc` / `--no-icf` / 堆大小；
  在编辑器或文件树右键即可运行当前文件
- Node 自动探测补版本管理器：nvm / volta / fnm / asdf（按版本号取最新），
  修「IDEA 从桌面启动时 PATH 里没有 nvm，导致判为找不到 Node、LSP 不启动」
- 设置页三个路径字段加提示：标准库可填三层里任意一层、Node 留空时的查找顺序
- 语言服务器状态可见：状态栏 tooltip 显示运行中 / 启动中 / 已停止 / 意外退出，意外退出时状态栏切警示态并弹重启通知；客户端按项目过滤（避免 A 项目崩溃影响 B 项目）
- 工具链报告补内置 MCP 状态行（开关 / 端口 / 是否运行）
- 输出面板：底部「Mortise」工具窗口，记录工具链探测、格式化与错误；带复制全部 / 清空 / 重新探测
- 格式化入口：命令「用 Mortise 格式化器格式化当前文件」（`Ctrl+Alt+L`），与语言服务器同一份格式化器，
  LSP 关闭时也能用；运行产物默认写到 IDE 系统目录，不污染源码树
- 入口标记：`main` 函数旁的行号 ▶ 标记，点击即运行（调用处的 `main()` 不会误标）
- 文件模板：新建 Mortise File（package 骨架）/ Mortise Program（main 骨架）
- 代码片段：27 组 / 44 个 Live Template，与 VS Code 扩展同一份片段来源（`tools/gen-snippets.mjs` 生成，`--check` 守一致性）
- 缩进默认值：4 空格、不用制表符（可在 设置 → 编辑器 → 代码样式 → Mortise 调整）
- 图标：文件类型 16×16、插件 40×40，各带深色变体；`tools/check-icon.mjs` 用 IDEA 自带 jsvg 真渲染做像素级断言
- 自检：Java 编译、plugin.xml 一致性、运行时负载闭包、词表一致性、诊断解析、MCP 端到端、LSP 端到端、文档数字、图标、片段一致性、`verifyPluginStructure`、IDE 内装载冒烟（207 项测试：装载 9 / 编辑器 84 / MCP 3 / 运行配置 9 / 入口标记与模板 4 / 格式化 7 / 输出面板 6 / LSP 状态 14 / 工具链 21 / 符号补全 45 / 文档 5 —— 扫描 9 / 索引 4 / 候选 14 / 自动 import 9 / 真实标准库 5 / 编译器对照 1）
