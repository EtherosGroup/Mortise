# Mortise for JetBrains IDEs

本插件是 **Mortise 仓库的一部分**（`idea-mortise/`，与编译器、标准库、VS Code 扩展同仓），以 **Apache-2.0** 授权（全文见仓库根 `LICENSE`、归属声明见 `NOTICE`）。

Mortise 语言支持：文件类型与语法高亮、编译器语义诊断、LSP 语言服务器接入、格式化、MCP 服务器与内置 MCP 工具。

| 能力 | 内容 |
| --- | --- |
| 文件类型 | `.mortise` / `.mor`，语言 id `mortise`，独立图标 |
| 语法高亮 | 注释（`//`、`/* */`、`/** */`）、字符串、字符、数字、注解、关键字（含上下文关键字 `finally` / `in`）、基础类型、内置常量、运算符、泛型、**数组字面量 `new T[]{...}` 与升序填充糖 `{1,,9}`**（花括号按普通 token 高亮，词法不粘连）；颜色可在 设置 → 编辑器 → 配色方案 → Mortise 调整 |
| 编译器诊断 | `mortisec --check --diagnostics-json`，错误与警告进编辑器标注；来源 `mortisec`。LSP 开启时诊断由语言服务器发布、注解器自动让位（不重复起进程、不叠加波浪线） |
| LSP | 随插件分发的零依赖 Node 语言服务器：诊断（push + pull）、悬停、补全、定义 / 类型定义 / 实现跳转、引用、重命名、文档符号、文档高亮、签名帮助、折叠、选择范围、文档链接、代码操作、代码镜头、行内提示、格式化（全文 / 选区 / 键入时）、工作区符号、类型层级、调用层级、语义高亮 |
| 补全与提示 | LSP 未启用时回退到本地词表补全；行内提示可显示关键字中文名与调用点形参名 |
| 状态可见 | 状态栏 tooltip 显示 LSP 实际状态（运行中 / 启动中 / 已停止 / 意外退出）；服务器意外退出时状态栏切 `Mortise ⚠ LSP` 并弹带「重启语言服务器」的通知 |
| 运行时解包 | 随插件分发的 Node 运行时（LSP / MCP / 格式化）解包到系统缓存；缓存目录名带**负载内容指纹**（内容变了自动重新解包，不只是看插件版本号） |
| 输出面板 | 底部「Mortise」工具窗口：项目打开时的工具链探测结论、格式化结果、错误信息；带复制全部 / 清空 / 重新探测 |
| 新建文件 | 右键 → 新建 → Mortise File（带 package 骨架）/ Mortise Program（带 main 骨架） |
| 运行程序 | Run Configuration「Mortise 程序」：右键或运行按钮直接编译成 ELF 并执行；可配程序参数、工作目录、`-g` / `--bounds-check` / `--check-leaks` / `--nil-check` / `--warnings` / `--no-gc` / `--no-icf` / 堆大小 |
| 回车缩进 | `{` 之后回车自动多缩一层、`case` / `default` 正文再深一层；整行空白时才纠正，已有内容不动 |
| 代码片段 | **28 组 / 46 个** Live Template：package、import、main、类、泛型类、复制类型、接口、抽象类、枚举、注解、函数、构造 / 析构、`from` / `transform`、控制流、`new` 数组、**数组字面量 `new T[]{...}`**、指针 / 引用形参；与 VS Code 扩展**同一份片段来源**（`vscode-mortise/snippets/mortise.json`，`tools/gen-snippets.mjs --check` 双向校验） |
| 动作与状态栏 | 检查当前文件 / 检查工作区 / 重启语言服务器 / 复制 MCP 配置 / 显示工具链信息；状态栏显示工具链是否就绪 |
| MCP | 随插件分发 Node MCP 服务器（stdio JSON-RPC 2.0），并向 IDE 内置 MCP 服务器贡献 Mortise 工具 |

## 环境要求

| 依赖 | 要求 | 说明 |
| --- | --- | --- |
| IDE | 2026.2 及以上 | 使用 IntelliJ Platform Gradle Plugin 2.20.1 构建，`since-build=262` |
| Node.js | 18 及以上 | LSP 与 MCP 服务器运行时。留空依次取 `$MORTISE_NODE` → `PATH` → 常见安装位置 → nvm / volta / fnm / asdf（取最新版本）；IDE 从桌面启动时不继承 shell PATH，版本管理器装法靠这一步兜住 |
| mortisec | 本仓库编译器 | 路径依次取：设置项 → `$MORTISE_COMPILER` → `PATH` → `<工作区>/compiler/build/mortisec` |
| 标准库 | 本仓库 `stdlib/mortise/lang` | 设置项可填仓库根（含 `stdlib/`）、`stdlib/`、`stdlib/mortise` 或 `stdlib/mortise/lang` 任一层；留空依次取 `$MORTISE_STDLIB` → 工作区根 → `mortisec` 上两级 → 从 `mortisec` 目录逐级向上 |

三者任一缺失时插件仍可加载：只在编辑器顶部提示一次、状态栏显示 `Mortise ⚠`，LSP 不启动。

## 构建与安装

```
cd idea-mortise
./tools/gen-classpath.sh      # 一次性：生成本地 IDEA 的编译 classpath
./tools/gen-config.sh         # 一次性：登记 Java toolchain（见下）
./tools/check.sh              # 全量自检（编译 / 静态门禁 / Node 端到端 / 结构校验 / IDE 冒烟）
./tools/build.sh              # 产物 build/distributions/idea-mortise-<version>.zip
```

**Java toolchain**（`./gradlew` 直接报 `Cannot find a Java installation … matching {languageVersion=25}` 时看这里）

插件要求 **Java 25 字节码**（IDEA 2026.2 起 `since-build=262`）。这条报错几乎都不是「没装 Java」，而是：

| 常见情况 | 为什么不行 |
| --- | --- |
| 发行版 `openjdk-25` 包 | 多是 **JRE**（没有 `javac`），Gradle 要的是 JDK |
| IDEA 自带 JBR | 虽是 25 且有 `javac`，但它是 `-nomod` 变体（无 `jmods/`），Gradle 启发式判成 JRE（`./gradlew javaToolchains` 里 `Is JDK: false`） |
| 只装了更高版本（如 27） | 默认值写死 25，不会自动降级 |

Gradle 只在**启动早期**读 `org.gradle.java.installations.paths`——写在 `build.gradle.kts` / `settings.gradle.kts` 里再用 `System.setProperty` **太晚，实测无效**。所以：

```
./tools/gen-config.sh          # 探测一个 javac ≥ 25 的 JDK，写入 ~/.gradle/gradle.properties
./tools/gen-config.sh --print  # 只看会选哪个
```

或手动三选一：

```
./gradlew buildPlugin -Porg.gradle.java.installations.paths=/path/to/jdk-25   # 单次
JAVA_HOME=/path/to/jdk-25 ./gradlew buildPlugin                               # 单次
# 或把 org.gradle.java.installations.paths=/path/to/jdk-25 写进 ~/.gradle/gradle.properties（永久）
```

用更高版本 JDK 也可以（`-PjavaToolchainVersion=27`）：`build.gradle.kts` 把编译目标固定为 `release = 25`，字节码仍是 25。
`tools/build.sh` 与 `tools/check.sh` 已内置上述回退（优先 `MORTISE_JAVA_HOME`，其次 IDE 的 `jbr`，再次系统 JDK ≥ 25）。

安装：`设置 → 插件 → ⚙ → 从磁盘安装插件…`，选择 `build/distributions/idea-mortise-0.1.0.zip`，重启 IDE。

开发调试：IDEA 打开 `idea-mortise/` 直接 `runIde`（Gradle 任务），或用 `./tools/build.sh` 后从磁盘安装。
本机没有 Toolbox 布局的 IDEA 时，用 `-PintellijPlatformPath=<IDEA 目录>` 或 `MORTISE_IDEA_HOME` 指定。

## 设置

设置入口：`设置 → 工具 → Mortise`。

| 设置 | 默认 | 说明 |
| --- | --- | --- |
| `mortise.compilerPath` | 空 | `mortisec` 绝对路径；空则自动查找 |
| `mortise.stdlibPath` | 空 | 标准库目录（含 `*.mortise` 的那一层）；空则自动查找 |
| `mortise.nodePath` | 空 | Node 可执行文件；空则用 `PATH` 里的 `node` |
| `mortise.extraArgs` | 空 | 追加给 `mortisec` 的参数（如 `--libdir build/libs`） |
| `mortise.lspEnabled` | `true` | 启用 LSP 语言服务器；关闭后只剩本地词表补全与编译器诊断 |
| `mortise.compilerDiagnostics` | `true` | 用 `mortisec --check` 产生编辑器诊断 |
| `mortise.warnings` | `false` | 编译器警告（`--warnings`）也作为诊断展示 |
| `mortise.keywordInlayHints` | `false` | 关键字后显示中文名（行内提示） |
| `mortise.parameterInlayHints` | `false` | 调用点实参前显示形参名（行内提示） |
| `mortise.formatLineWidth` | `0` | 格式化折行宽度；`0` 不折行 |
| `mortise.alignCaseValues` | `false` | 格式化时同一 `switch` 内的 `case` 值右对齐 |

## 命令

| 命令 id | 标题 | 作用 |
| --- | --- | --- |
| `Mortise.CheckFile` | 用编译器检查当前文件 | 对当前文件跑 `mortisec --check`，含未保存内容 |
| `Mortise.CheckWorkspace` | 检查工作区 Mortise 文件 | 遍历工作区源文件批量检查，汇总错误与警告 |
| `Mortise.RestartLsp` | 重启语言服务器 | 停止并重新拉起 LSP 客户端 |
| `Mortise.CopyMcpConfig` | 复制 MCP 客户端配置 | 生成外部客户端可用的 MCP 配置 JSON 并复制 |
| `Mortise.FormatFile` | 用 Mortise 格式化器格式化当前文件 | 与语言服务器同一份格式化器；LSP 关闭时也能用（`Ctrl+Alt+L`） |
| `Mortise.OpenSettings` | 打开 Mortise 设置 | 打开 设置 → 工具 → Mortise |
| `Mortise.ShowToolchain` | 显示工具链信息 | 弹窗显示 mortisec / 标准库 / Node / 运行时定位结果 |

命令 7 个，均挂在 `Tools` 菜单下。插件支持 2 个扩展名：`.mortise` 与 `.mor`。

## LSP

插件内置的是与 VS Code 扩展**同一个**零依赖 Node 语言服务器（`vscode-mortise/src/lsp/server.js`），
构建期复制进插件 `mortise-runtime/src/lsp/`，运行期解包到 IDE 系统缓存目录后启动。

初始化参数与 VS Code 侧 `initializationOptions` 同形：

```json
{
  "compilerPath": "/path/to/mortisec",
  "stdlibDir": "/path/to/stdlib/mortise/lang",
  "args": ["--libdir", "build/libs"],
  "inlayHints": { "keywordNames": false, "parameterNames": false },
  "formatting": { "lineWidth": 0, "alignCaseValues": false }
}
```

设置页改动后自动下发 `workspace/didChangeConfiguration` 给运行中的语言服务器（配置形状与本节的 `initializationOptions` 同形），
不必重载窗口；只有 `mortise.lspEnabled` 开关本身仍需重启语言服务器（`Mortise.RestartLsp`）。

## MCP

两条路径：

### 1 向 IDE 内置 MCP 服务器贡献工具

IDEA 2026.2 自带 MCP 服务器（Settings → Tools → MCP Server）。本插件注册
`mcpServer.mcpToolsProvider`，把 Mortise 工具直接暴露给已连接的 AI 客户端，
工具实现走本机 `mortisec`，与 IDE 里打开的工程共用同一套工具链定位。

### 2 随插件分发的 Node MCP 服务器

与 VS Code 扩展同一份零依赖服务器（`vscode-mortise/src/mcp/server.mjs`），
对外部客户端（Claude Desktop / Cursor / Cline / Continue 等）提供完整能力面：
13 个工具、41 个只读资源 + 工作区文件模板、5 个 prompts、进度通知、请求取消、日志协议、资源订阅。
配置由 `Mortise.CopyMcpConfig` 生成，形如：

```json
{
  "mcpServers": {
    "mortise": {
      "command": "node",
      "args": [
        "<IDE 系统目录>/mortise-runtime/<版本>/src/mcp/server.mjs",
        "--root", "/path/to/project",
        "--compiler", "/path/to/mortisec"
      ]
    }
  }
}
```

内置通道的端口默认 64342，被占用时 IDE 会顺延 —— 界面里显示的实际端口以运行期值为准，不要按默认值硬编码。
`Mortise.CopyMcpConfig` 复制时会一并带上内置服务器的开关与当前端口。

工具清单与服务端行为以 [`vscode-mortise/README.md`](../vscode-mortise/README.md#mcp-服务器) 为准，
两个编辑器共用同一份实现，不各写一套。

## 自检

| 命令 | 查什么 |
| --- | --- |
| `./tools/check-compile.sh` | 只编 Java 源码（秒级，用于并行开发） |
| `node tools/check-plugin.mjs` | plugin.xml 引用的类都存在、action id 不重复、depends 模块名合法、MCP 配置只注册已用扩展点 |
| `node tools/check-runtime.mjs` | 运行时清单条目都存在、覆盖 LSP/MCP 的 require 闭包、每个 JS 过 `node --check` |
| `node tools/check-lang.mjs` | 关键字 / 上下文关键字 / 基础类型与规范双向一致、词法覆盖、折叠与括号匹配 |
| `node tools/check-integration.mjs` | 诊断 JSON 解析边界、工具链定位顺序、MCP 配置 JSON、运行时清单 |
| `node tools/check-mcp.mjs` | 真实拉起 Node MCP 服务器跑 initialize → tools/list → tools/call，并与 Java 侧工具名比对 |
| `node tools/check-docs.mjs` | 本文的命令 / 设置 / 数字与实现一致 |
| `node tools/gen-snippets.mjs --check` | 代码片段与 `vscode-mortise/snippets/mortise.json` 一致（改任何一侧都要重新生成） |
| `node tools/check-icon.mjs` | 图标固有尺寸（文件类型 16×16 / 插件 40×40）、用 IDEA 自带 jsvg 渲染后 M 与榫头两色真实出现、16px 三根竖笔都在、四角透明 |
| `./tools/check.sh` | 以上全部 + `verifyPluginStructure` + IDE 内装载冒烟（`--skip-ide` 跳过最后一段） |

冒烟测试（`./tools/check.sh` 最后一段）在真实 IntelliJ 平台里加载插件，验证插件注册、语言与文件类型、
设置服务可用。抓的是 plugin.xml 写错、扩展点实现类缺失、服务注册失败这类只在运行期暴露的问题。

## 与 VS Code 扩展的关系

`vscode-mortise/` 与 `idea-mortise/` 共用：语言服务器、MCP 服务器、格式化器、关键字词表、标准库定位逻辑。
两份编辑器插件不复制这些实现，构建期从 `vscode-mortise/src` 取文件（清单见 `runtime/manifest.txt`，
由 `tools/check-runtime.mjs` 守住 require 闭包）。改动这些共享实现只需改一次。

## 已知限制

- LSP 能力面受限于 IDE 的 LSP 客户端实现；VS Code 侧独有的 provider（如行内提示的 codicon 图标）在 IDE 里表现不同
- 编辑器诊断列号按 UTF-16 换算，编译器输出对非 ASCII 行可能按字节计数时列号会偏
- 格式化行为以语言服务器为准，与 IDE 自带的 `Ctrl+Alt+L` 同一入口
- 插件不解析完整 PSI：语法树按词法 token 组织，语义能力全部来自 LSP 与 `mortisec`
- 标准库与外部 `.lib` 的跨文件引用可见性取决于编译器参数；需要时在 `mortise.extraArgs` 里补 `--libdir`

## 文档导航

| 位置 | 内容 |
| --- | --- |
| [`mortise-spec.md`](../mortise-spec.md) | 语言规范 |
| [`docs/`](../docs/README.md) | 用户文档 |
| [`compiler/`](../compiler/) | 编译器与测试 |
| [`vscode-mortise/`](../vscode-mortise/README.md) | VS Code 扩展（LSP 与 MCP 服务器的来源） |
