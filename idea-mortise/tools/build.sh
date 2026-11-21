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
JAVA_HOME="$idea/jbr" "$gradle_bin" -p "$here" --console=plain buildPlugin "$@"
