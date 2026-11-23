# Changelog

本文件记录 `idea-mortise`（JetBrains IDEA 插件）的可见变更。格式按 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)。

## [Unreleased]

### 修复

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
- 格式化器把 `new T[]{...}` 的花括号当成代码块 → 拆行并在 `}` 后插分号，产出**语法错误**的代码（LSP 侧修复，插件复用同一份 `format.js`）

### 新增

- 文件类型 `.mortise` / `.mor`，语言 id `mortise`，独立图标
- 支持编译器新语法 **数组字面量 `new T[]{...}`** 与 **升序填充糖 `{1,,9}`**（第 901/902 轮）：
  高亮 / 词法不粘连、LSP 格式化不把字面量花括号当代码块拆行、新增片段 `newarrlit`
- 语法高亮：注释、字符串、字符、数字、注解、关键字（含 `finally` / `in`）、基础类型、内置常量、运算符、泛型
- 颜色设置页与 Default / Darcula 两套配色
- 注释器、括号匹配、折叠（花括号、`case` 分支、块注释、`import` 块）、引号处理
- 关键字 / 上下文关键字 / 基础类型补全（LSP 关闭时的回退路径）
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
- 自检：Java 编译、plugin.xml 一致性、运行时负载闭包、词表一致性、诊断解析、MCP 端到端、LSP 端到端、文档数字、图标、片段一致性、`verifyPluginStructure`、IDE 内装载冒烟（70 项测试：装载 8 / 编辑器 17 / MCP 3 / 运行配置 9 / 入口标记与模板 4 / 格式化 3 / 输出面板 6 / LSP 状态 8 / 工具链定位 12）
