#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# 把构建产物原子替换到 IDEA 插件目录
#
# 运行中的 IDEA 会懒加载类；直接覆盖 jar 可能让类加载器读到半个文件（ZipException / ClassNotFoundException）
# 这里先写临时文件再 mv，替换是原子的；仍需要重启 IDEA 才能让插件类加载器重新读取
set -euo pipefail

here="$(cd "$(dirname "$0")/.." && pwd)"
zip="${1:-$(ls -t "$here"/build/distributions/idea-mortise-*.zip 2>/dev/null | head -1)}"
plugin_dir="${MORTISE_IDEA_PLUGIN_DIR:-$HOME/.local/share/JetBrains/IntelliJIdea2026.2/idea-mortise/lib}"

if [ ! -f "$zip" ]; then
  echo "找不到插件包：$zip" >&2
  exit 2
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
unzip -q "$zip" -d "$tmp"
jar="$(find "$tmp" -name 'idea-mortise-*.jar' -print -quit)"
if [ -z "$jar" ] || [ ! -f "$jar" ]; then
  echo "插件包里没有 idea-mortise-*.jar：$zip" >&2
  exit 2
fi
if ! unzip -t "$jar" >/dev/null 2>&1; then
  echo "插件 jar 校验失败：$jar" >&2
  exit 2
fi

mkdir -p "$plugin_dir"
dest="$plugin_dir/$(basename "$jar")"
if [ -f "$dest" ]; then
  cp -p "$dest" "/tmp/$(basename "$dest").bak-$(date +%Y%m%d-%H%M%S)"
fi

staged="$plugin_dir/.$(basename "$jar").$$"
cp "$jar" "$staged"
mv -f "$staged" "$dest"
sha256sum "$dest"

if pgrep -f 'intellij-idea/bin/idea' >/dev/null 2>&1; then
  echo "IDEA 正在运行：jar 已原子替换，重启 IDEA 后生效"
else
  echo "已安装：$dest"
fi
