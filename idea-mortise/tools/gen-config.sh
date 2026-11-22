#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# 把「含 javac 的 JDK 25+」登记进用户级 Gradle 配置，让 `./gradlew` 在任何 shell 里都能用
#
# 背景：插件要求 Java 25 字节码（since-build=262），但
#   · 发行版的 openjdk-25 包多为 **JRE**（无 javac）；
#   · IDEA 自带 JBR 是 `-nomod` 变体（无 jmods），Gradle 启发式判成 JRE（Is JDK: false）
# Gradle 只在**启动早期**读 `org.gradle.java.installations.paths`，写在构建脚本里太晚，
# 所以只能落到 gradle.properties（项目级或用户级）。本脚本写**用户级**
# `~/.gradle/gradle.properties`，不改仓库、对所有项目生效
#
# 用法：tools/gen-config.sh            # 探测并写入 ~/.gradle/gradle.properties
#       tools/gen-config.sh --print    # 只打印会写入的 JDK 路径
#       tools/gen-config.sh --dry-run  # 打印将要写入的内容，不落盘
set -euo pipefail

here="$(cd "$(dirname "$0")/.." && pwd)"
user_props="${GRADLE_USER_HOME:-$HOME/.gradle}/gradle.properties"
key="org.gradle.java.installations.paths"

has_javac() { [ -x "$1/bin/javac" ]; }

# 1) 显式覆盖
pick=""
for c in "${MORTISE_JAVA_HOME:-}" "${MORTISE_IDEA_HOME:-}/jbr" \
         "$HOME/.local/share/JetBrains/Toolbox/apps/intellij-idea/jbr"; do
  [ -n "$c" ] && has_javac "$c" && { pick="$c"; break; }
done

# 2) 系统 / 用户 JDK 里挑「javac 主版本 ≥ 25」的最小者
if [ -z "$pick" ]; then
  best_major=999999
  for root in /usr/lib/jvm "${HOME}/.jdks"; do
    [ -d "$root" ] || continue
    for d in "$root"/*/; do
      d="${d%/}"
      has_javac "$d" || continue
      major="$("$d/bin/javac" -version 2>&1 | sed -n 's/^javac \([0-9]*\).*/\1/p')"
      [ -n "$major" ] || continue
      [ "$major" -ge 25 ] || continue
      if [ "$major" -lt "$best_major" ]; then best_major="$major"; pick="$d"; fi
    done
  done
fi

if [ -z "$pick" ]; then
  echo "未找到 javac 主版本 ≥ 25 的 JDK。" >&2
  echo "请安装 JDK 25+（例如 https://adoptium.net），或设置 MORTISE_JAVA_HOME=<JDK 目录> 后重跑。" >&2
  exit 2
fi

if [ "${1:-}" = "--print" ]; then echo "$pick"; exit 0; fi

line="$key=$pick"
if [ -f "$user_props" ] && grep -q "^$key=" "$user_props"; then
  # 已有该键：替换
  tmp="$(mktemp)"
  sed "s|^$key=.*|$line|" "$user_props" > "$tmp"
  if [ "${1:-}" = "--dry-run" ]; then
    echo "将把 $user_props 中的 $key 改为：$pick"; rm -f "$tmp"; exit 0
  fi
  mv "$tmp" "$user_props"
  echo "已更新 $user_props：$line"
else
  if [ "${1:-}" = "--dry-run" ]; then
    echo "将向 $user_props 追加：$line"; exit 0
  fi
  mkdir -p "$(dirname "$user_props")"
  printf '\n# Mortise idea-mortise：Java toolchain（由 tools/gen-config.sh 写入）\n%s\n' "$line" >> "$user_props"
  echo "已写入 $user_props：$line"
fi
