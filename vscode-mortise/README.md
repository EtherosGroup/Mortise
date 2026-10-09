# Mortise for VS Code

Mortise 语言的高亮扩展：注释、字符串、字符、数字、注解、关键字、基础类型、常量、运算符

## 支持的文件

| 扩展名 | 说明 |
| --- | --- |
| `.mortise` | 本仓库与编译器文档使用的主扩展名 |
| `.mor` | 规范示例里使用的短扩展名 |

语言 id `mortise`，TextMate scope 前缀 `source.mortise`

## 安装

开发调试（改 grammar 即时看效果）

```
code vscode-mortise
# VS Code 里按 F5 → 新窗口打开 samples/showcase.mortise
```

本地安装（不用打包）

```
ln -s "$PWD/vscode-mortise" ~/.vscode/extensions/mortise.mortise-language-0.1.0
# 重载窗口：Ctrl+Shift+P → Developer: Reload Window
```

打包成 VSIX（需要网络拉 vsce）

```
cd vscode-mortise && npx @vscode/vsce package
code --install-extension mortise-language-0.1.0.vsix
```

## 自检

```
cd vscode-mortise && node tools/check-grammar.mjs
```

检查项

| 项 | 内容 |
| --- | --- |
| 词表一致性 | grammar 里的关键字 / 基础类型与规范 §2.3、§3.1 双向比对，多一个少一个都报错 |
| 归属 | 按 grammar 的 pattern 顺序粗扫描样例，确认词、字面量、注解落到预期 scope |
| 顺序回归 | 注释 / 字符串 / 字符里的关键字不得被高亮成关键字 |
| 样例覆盖 | 样例必须覆盖规范词表里的每个词 |
| 清单 | package.json、language-configuration.json、grammar 三者互相引用一致 |

## 样例

| 文件 | 用途 |
| --- | --- |
| `samples/keywords.mortise` | 规范词表全覆盖，用于核对着色（不保证可编译：`package`/`import`/`library` 在真实单元里互斥） |
| `samples/showcase.mortise` | 实测可编译可运行（`mortisec --check` 通过，运行退出码 0），用于整体观感 |

## 范围

- 只做语法着色：无语义分析、无补全、无跳转、无诊断
- 语义检查与错误提示由编译器提供：`mortisec --check <file>`
- 着色对应规范章节：§2.1 注释、§2.2 标识符、§2.3 关键字、§2.4 字面量、§3.1 基础类型、§15.3 `uptr` / `sptr`

## 核对 scope

VS Code 里 `Ctrl+Shift+P` → `Developer: Inspect Editor Tokens and Scopes`，点击任意词可看它命中的 scope 与颜色主题来源
