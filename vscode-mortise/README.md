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

本地安装（标准路径，不需要 vsce 与网络）

```
cd vscode-mortise
python3 tools/build-vsix.py                       # 产物 dist/mortise-language-0.1.0.vsix
code --install-extension dist/mortise-language-0.1.0.vsix --force
# 重载窗口：Ctrl+Shift+P → Developer: Reload Window
code --list-extensions | grep mortise             # 应输出 mortise.mortise-language
```

插件的扩展目录入口必须是**真实目录**：VS Code 的扩展扫描会跳过指向目录的符号链接，并在
`~/.vscode/extensions/.obsolete` 里把它标成已移除，结果 `extensions.json` 不收录、语言不生效。

手工安装（不用 VSIX）

```
mkdir -p ~/.vscode/extensions/mortise.mortise-language-0.1.0
cp -r package.json language-configuration.json syntaxes README.md \
      ~/.vscode/extensions/mortise.mortise-language-0.1.0/
```

打包 VSIX 用仓库自带脚本（也支持 vsce）

```
npx @vscode/vsce package          # 需要网络
```

## 自检

```
cd vscode-mortise
node tools/check-grammar.mjs                  # 词表/顺序/lint/语料（纯 JS 模拟）
node tools/check-with-vscode-engine.mjs       # 用 VS Code 自带 textmate+oniguruma 真跑（可加 --corpus）
```

检查项

| 项 | 内容 |
| --- | --- |
| 词表一致性 | grammar 里的关键字 / 基础类型与规范 §2.3、§3.1 双向比对，多一个少一个都报错 |
| 归属 | 按 grammar 的 pattern 顺序粗扫描样例，确认词、字面量、注解落到预期 scope |
| 顺序回归 | 注释 / 字符串 / 字符里的关键字不得被高亮成关键字 |
| 样例覆盖 | 样例必须覆盖规范词表里的每个词 |
| 清单 | package.json、language-configuration.json、grammar 三者互相引用一致 |

## 已知坑

字符类里的裸 `[` 在 JS 正则里是字面量、在 Oniguruma 里非法。一条非法正则会让**整份 grammar 编译失败**，
症状是「全文件都不着色」（括号颜色来自编辑器内置的括号配对，会让人误以为 grammar 生效了）。
`check-with-vscode-engine.mjs` 就是为这类只在真引擎下暴露的问题准备的。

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
