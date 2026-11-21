# 变更记录（Changelog）

格式参照 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，版本遵循 [SemVer](https://semver.org/lang/zh-CN/)。

## [Unreleased]

### 新增

- MCP 提示词（prompts）：`check-file` / `fix-file` / `workspace-health` / `explain-code` / `format-file`。
- MCP 多根工作区：`--root` 可重复，工具路径边界覆盖所有根。

### 变更

- 许可证确定为 **Apache-2.0**（`LICENSE` 在仓库根，`NOTICE` 为归属声明），VSIX 自动附带两者；
  `src/` 与 `tools/` 下 33 个 JS/MJS 文件头补齐 `SPDX-License-Identifier: Apache-2.0` 短标识（`check-package` 校验）。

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
