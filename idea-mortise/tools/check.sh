#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# idea-mortise 全量自检
#
# 分段：
#   1 Java 编译（tools/check-compile.sh）
#   2 静态门禁（plugin.xml 一致性 / 运行时负载 / 文档数字 / 语言表）
#   3 Node 侧端到端（LSP 与 MCP 服务器）
#   4 插件结构校验（verifyPluginStructure）
#   5 IDE 内装载冒烟（真实平台加载插件）
#
# 用法：tools/check.sh [--skip-ide]
set -euo pipefail

here="$(cd "$(dirname "$0")/.." && pwd)"
skip_ide=0
for arg in "$@"; do
  case "$arg" in
    --skip-ide) skip_ide=1 ;;
    *) echo "未知参数：$arg" >&2; exit 2 ;;
  esac
done

cd "$here"

step() {
  printf '\n[%s] %s\n' "$1" "$2"
}

step 1 "Java 编译"
./tools/check-compile.sh

step 2 "静态门禁"
node tools/check-plugin.mjs
node tools/check-runtime.mjs
node tools/check-docs.mjs
node tools/check-icon.mjs
node tools/gen-snippets.mjs --check
[ -f tools/check-lang.mjs ] && node tools/check-lang.mjs
[ -f tools/check-integration.mjs ] && node tools/check-integration.mjs

step 3 "Node 侧端到端"
[ -f tools/check-mcp.mjs ] && node tools/check-mcp.mjs
node tools/check-lsp.mjs

step 4 "插件结构校验"
# Java toolchain：优先 MORTISE_JAVA_HOME，其次 IDE 自带 JBR（含 javac）
idea_home="${MORTISE_IDEA_HOME:-$HOME/.local/share/JetBrains/Toolbox/apps/intellij-idea}"
if [ -n "${MORTISE_JAVA_HOME:-}" ]; then
  export JAVA_HOME="$MORTISE_JAVA_HOME"
elif [ -x "$idea_home/jbr/bin/javac" ]; then
  export JAVA_HOME="$idea_home/jbr"
else
  # 回退：让 gen-config.sh 找一个 ≥25 的系统 JDK（其结果由 gradle 自己读取）
  picked="$(./tools/gen-config.sh --print 2>/dev/null || true)"
  if [ -n "$picked" ]; then export JAVA_HOME="$picked"
  else echo "未找到含 javac 的 JDK 25+：请安装 JDK 25+ 或设置 MORTISE_JAVA_HOME" >&2; exit 2; fi
fi
gradle_bin="${MORTISE_GRADLE_BIN:-$(ls -d "$HOME"/.gradle/wrapper/dists/gradle-9.2.0-all/*/gradle-9.2.0/bin/gradle 2>/dev/null | head -1)}"
if [ -z "$gradle_bin" ] || [ ! -x "$gradle_bin" ]; then
  echo "找不到 Gradle 9.2.0，可设置 MORTISE_GRADLE_BIN" >&2
  exit 2
fi
"$gradle_bin" --console=plain verifyPluginStructure

if [ "$skip_ide" -eq 0 ]; then
  step 5 "IDE 内装载冒烟"
  "$gradle_bin" --console=plain test
fi

printf '\nidea-mortise 自检通过\n'
