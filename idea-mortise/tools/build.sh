#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# 构建插件 ZIP：build/distributions/idea-mortise-<version>.zip
set -euo pipefail

here="$(cd "$(dirname "$0")/.." && pwd)"
idea="${MORTISE_IDEA_HOME:-$HOME/.local/share/JetBrains/Toolbox/apps/intellij-idea}"
gradle_bin="${MORTISE_GRADLE_BIN:-$(ls -d "$HOME"/.gradle/wrapper/dists/gradle-9.2.0-all/*/gradle-9.2.0/bin/gradle 2>/dev/null | head -1)}"
if [ -z "$gradle_bin" ] || [ ! -x "$gradle_bin" ]; then
  echo "找不到 Gradle 9.2.0，可设置 MORTISE_GRADLE_BIN" >&2
  exit 2
fi
# Java toolchain：优先 IDE 自带 JBR（含 javac）；系统 JDK 25+ 也行
# 找不到可用的 JDK 时给出可操作提示，而不是抛 Gradle 的 toolchain 报错
if [ ! -x "$idea/jbr/bin/javac" ] && [ -z "${MORTISE_JAVA_HOME:-}" ]; then
  if ! "$here/tools/gen-config.sh" --print >/dev/null 2>&1; then
    echo "未找到含 javac 的 JDK 25+：请安装 JDK 25+，或设置 MORTISE_JAVA_HOME / MORTISE_IDEA_HOME" >&2
    exit 2
  fi
fi
JAVA_HOME="${MORTISE_JAVA_HOME:-$idea/jbr}" "$gradle_bin" -p "$here" --console=plain buildPlugin "$@"
