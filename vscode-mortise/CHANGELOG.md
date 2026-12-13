# 变更记录（Changelog）

格式参照 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，版本遵循 [SemVer](https://semver.org/lang/zh-CN/)。

## [Unreleased]

### 修复

- LSP 补全：前缀匹配补上驼峰缩写（`IM` → `IntHashMap`），与 IDEA 本地补全同一套规则；
  枚举常量不再以裸名进入补全（规范 §7.4）
- LSP 在大型工程里 OOM：磁盘文件的 `--refs-json` 未带 `--refs-doc-only`，一次调用导出整棵标准库的引用
  （实测约 3.9 MB）；代码镜头与行内引用计数并发 resolve 时同一批文件被每个请求各跑一遍，缓存无上限。
  现在磁盘 refs 只导出目标文件、同文件/同文档的在途请求合并、编译器并发上限 2、缓存上限 256 条；
  41 个代码镜头并发 resolve 的峰值 RSS 从 290 MB 降到 80 MB。

### 新增

- 图标改为**同一份几何参数**生成 `icon.png` + 新 `icon.svg`（`tools/make-icon.py`，纯标准库）；
  修掉「橙色榫头没盖住 M 右下角」的缺陷（方块左缘 88 → 86，`check-package` 加像素级门禁）。

- MCP 工具（11 → 13 个）：`mortise_workspace_check`（工作区诊断汇总）、`mortise_workspace_symbols`
  （工作区符号搜索）、`mortise_hover` / `mortise_definition`（复用 LSP 的悬停与跳转定义，
  1-based 行列入参；同一文件内容未变时不重复同步文档）。
- MCP 提示词（prompts，5 个）：`check-file` / `fix-file` / `workspace-health` / `explain-code` / `format-file`。
- MCP 多根工作区：`--root` 可重复，工具路径边界覆盖所有根；`workspace/diagnostic` 与
  `workspace/symbol` 在路由层合并各根结果。
- MCP 工具统一 `annotations`（只读提示）、`outputSchema` 与 `structuredContent`；`--warnings`
  通过按开关分桶的 LSP 会话真实生效。
- 扩展命令：`mortise.checkWorkspace`（检查整个工作区）、`mortise.restartLsp`（就地重启语言服务器）、
  `mortise.statusMenu`（状态栏点击弹出快捷菜单）。
- 工作区诊断：`mortise.checkWorkspace` 结果写入独立只读诊断集合（问题面板可见，来源 `mortise（工作区）`）；
  保存时只增量刷新该文件条目，关闭最后一个文件/工作区变化时整表清空，删除与重命名剪掉对应条目。
- LSP 客户端：多根工作区每个文件夹各起一个语言服务器，并新增 `createClientRouter`——provider 只注册
  一套、按文档 URI 归属分派（工作区级请求合并、文件操作按 `files[]` 分桶、嵌套根取最长前缀）。
- LSP 协议面：`workspace/diagnostic`（拉取式工作区诊断，50 文件上限 + `previousResultIds` → unchanged）、
  `workspace/willRenameFiles` / `didRenameFiles`（文件操作）与 `workspace.fileOperations` 能力声明。
- 设置 `mortise.lsp.enabled` 切换时提示「需要重载窗口」并提供「立即重载」按钮。
- LSP 补全接入**标准库符号**：新增独立的标准库符号索引（`src/lsp/server.js`，惰性构建 + 内存缓存，
  逐文件 `--symbols-json` 只收顶层声明；当前 56 个文件 / 758 个顶层声明，实测约 120 ms）。此前补全只查
  `workspaceFolders` 且有 200 文件预算（仓库布局下被 compiler/tests 先吃光）⇒ 新工程里输入 `Ma`
  补不到标准库的 `Map`；现在 `Ma` → `Map`、`IntH` → `IntHashMap`，`sortText` 排在当前文档/工作区符号
  之后、同名按 label 去重，配置变更 / 工作区文件变化 / 重命名时失效重建。`check-lsp`（VS Code 与
  IDEA 两侧）各补一条外部 stdlib 场景的回归断言。

### 变更

- 许可证确定为 **Apache-2.0**（`LICENSE` 在仓库根，`NOTICE` 为归属声明），VSIX 自动附带两者；
  `src/` 与 `tools/` 下 33 个 JS/MJS 文件头补齐 `SPDX-License-Identifier: Apache-2.0` 短标识（`check-package` 校验）。
- 自检体系扩展到 **十四段**（新增自检元检查 `check-meta`、MCP 工具 ↔ README 一致性 `check-mcp-docs`、
  工作区诊断扁平化 `check-workspacediag`、工作区检查流程 `check-workspaceflow`）；
  `check-activate` 覆盖默认 / LSP 开关切换 / 多根 LSP 三种模式。

### 修复

- 诊断不再把标准库与工作区库单元预编译成 `.lib` 再传 `--lib`（第 931 轮）。旧实现有三类
  **只在编辑器里出现**的假报错，命令行 `mortisec check <file> --stdlib <dir>` 都复现不出来：
  ① 编辑 `stdlib/.../util/iterable.mortise` 报 `duplicate declaration of class 'Iterable' in namespace
  'iterable'` —— 传进去的 `collection.o` 元数据带 `dep mortise.lang.util.iterable`，编译器
  按 `dep` 传递加载，于是同一批声明既来自源文件又来自库元数据（用户报的就是这条）；
  ② 使用泛型标准库类（`List<s64>` / `HashMap<...>`）报 `cannot instantiate generic class ... from
  library metadata` —— 库元数据只对 **interface** 记 `gparams`，泛型类没记，消费方无法实例化；
  ③ 工作区库单元超过 2 个后整个诊断塌缩成一条 `too many --lib`（`--lib` 上限 32，标准库自己占 30）。
  现在改成与命令行/构建脚本一致的语义：标准库整棵源码走 `--stdlib`（快照替代的原文件自动
  `--stdlib-exclude`），工作区库单元按当前文档的 **import 闭包**作为源码输入（`checkArgsFor` /
  `librarySourceInputs`，只读文本、最多 24 个；一个库单元可**拆在多个文件**里（同一 `library namespace`），
  索引按路径收齐所有分片；索引每次按需重建**不缓存**——实测重建约 3 ms 而一次诊断要跑编译器约 80 ms，
  缓存不省时间，且客户端未打开分片文件时会漏掉分片，产生 `undefined function` 假报错）。
  顺带修好旧实现下"标准库源码改了但编辑器看不见"的问题（源码永远重编，不再有预编译缓存）。
  `check-lsp` 新增三条回归断言：编辑标准库库单元零假报错、`List<s64>` 实例化零假报错、
  拆分库单元（同 namespace 两文件）零假报错。
- 多根工作区下 provider 重复注册（每个根各注册一套 → 同一语言被询问两次，可能拿到另一个根的
  空结果或重复的格式化/代码操作项）。
- MCP `mortise_workspace_check` 的 `warnings` 参数此前未真正生效（现在按开关使用不同 LSP 会话）。
- `activate` 期 TDZ 崩溃、EPIPE 崩溃、`MarkedString[]` 悬停缺代码块、空标题代码操作泄漏等
  （由自检逐轮抓出并修复）。
- 空工作区（或找不到编译器）时，第一次补全请求会崩在 `index.byName`：`buildWorkspaceIndex()` 的
  async 函数在没有任何 `await` 时**同步**跑完，`workspaceIndex.building` 已被置回 `null`，外面读到的
  就是 `null`（报 `Cannot read properties of null (reading 'byName')`，整个语言服务器进程退出）。
  现在两个索引构建都先挂起一次再返回 promise；新建工程 / 文档尚未落盘（工作区为空）时 `Ma` 也能稳定
  补出 `Map`。
- 成员补全在**接收者类型解析不出**时回落全局：`s32 w = 0; w.` 返回 562 项（标准库组 500 + 关键字组 62），
  选中即写错代码。现在光标确实处在成员访问位置（行内 `接收者.`）且成员解析失败时返回空列表，
  不再混入关键字与全局/标准库符号；可解析的成员补全（`w.` / `this.` / 链式 / `arr[0].`）行为不变。

## [0.2.0] - 2026-11-19

### 新增

- 语言服务器（`src/lsp/server.js`）：40 个 LSP 方法、81 项端到端自检——诊断（push/pull）、悬停、补全、
  定义/类型定义/实现跳转、引用、重命名、文档符号/高亮、签名帮助、折叠/选择范围、文档链接、
  代码操作（拼写建议/未使用 import 清理/整理 import 等）、代码镜头、行内提示、格式化（全文/选区/键入时）、
  工作区符号、类型层级、调用层级、语义高亮。
- 内置 LSP 客户端（实验性设置 `mortise.lsp.enabled`）：23 类 VS Code provider，含 semanticTokens。
- MCP 服务器（`src/mcp/server.mjs`）：9 个工具（version/check/build/run/format/symbols/deps/refs/tokens）
  + 41 个只读资源 + `mortise://workspace/{+path}` 工作区文件模板。
- 状态栏（编译器两态）与命令 `mortise.copyMcpConfig` / `mortise.showOutput`。
- 语法高亮、代码片段、本地轻量诊断、编译器真实诊断、设置 12 项。

### 变更

- VSIX 打包 payload 含 MCP 服务器与 LSP 客户端（`src/mcp/*.mjs`、`src/lspclient.js` 等），
  安装后可直接用扩展目录里的入口跑 MCP 服务器。
