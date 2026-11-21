#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# 只编译 Java 源码（不跑 Gradle 构建），用于并行开发时的快速语法/类型检查
set -euo pipefail

here="$(cd "$(dirname "$0")/.." && pwd)"
idea="${MORTISE_IDEA_HOME:-$HOME/.local/share/JetBrains/Toolbox/apps/intellij-idea}"
javac="$idea/jbr/bin/javac"
classpath_file="$here/build/compile-classpath.txt"

if [ ! -f "$classpath_file" ]; then
  echo "缺少 $classpath_file：先跑 tools/gen-classpath.sh" >&2
  exit 2
fi

out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
find "$here/src/main/java" -name '*.java' > "$out/sources.txt"
"$javac" -proc:none -encoding UTF-8 -nowarn \
  -d "$out/classes" \
  -cp "$(cat "$classpath_file")" \
  @"$out/sources.txt"
echo "compile ok"
