#!/bin/sh
# 演示：泛型跨库实例化的「现状」与「缺口」。配套说明见 README.md
# 用法：./run.sh            （临时产物保留在打印出来的目录里）
#       ./run.sh --clean    （结束后清理临时目录）
set -u
here=$(cd "$(dirname "$0")" && pwd)
BIN=${BIN:-$here/../build/mortisec}
OUT=$(mktemp -d)
keep=1; [ "${1:-}" = "--clean" ] && keep=0
cleanup() { [ "$keep" = 1 ] || rm -rf "$OUT"; }
trap cleanup EXIT INT TERM
hr() { printf '\n============================================================\n'; }
step() { hr; printf '%s\n' "$*"; hr; }

step "0) 编译器：$BIN"
[ -x "$BIN" ] || { echo "  找不到编译器；先在 compiler/ 下执行 make"; exit 1; }

step "1) 编译库单元（库内只用到 Holder<s32> 这一个实例）"
"$BIN" --obj "$here/lib_holder.mortise" -o "$OUT/lib_holder.o" \
  && echo "  OK 库编译成功" || { echo "  FAIL 库编译失败"; exit 1; }

step "2) 元数据里实际有哪些泛型实例 —— 这就是「库预编译的实例集合」"
readelf -p .mortise "$OUT/lib_holder.o" 2>/dev/null \
  | grep -oE 'Holder\$[A-Za-z0-9_$]+' | sort -u | sed 's/^/  /'
echo "  ↑ 只有 s32 的实例，没有 u64（库从没用过 u64）"

step "3) 应用 A：使用库已预编译的 Holder<s32> —— 期望成功并 exit 5"
if "$BIN" --obj --lib "$OUT/lib_holder.o" "$here/app_ok.mortise" -o "$OUT/app_ok.o"; then
  if ld -e _start -o "$OUT/app_ok.elf" "$OUT/app_ok.o" "$OUT/lib_holder.o" 2>/dev/null; then
    chmod +x "$OUT/app_ok.elf"; "$OUT/app_ok.elf"; got=$?
    [ "$got" = 5 ] && echo "  OK 运行 exit=$got（符合预期）" || echo "  FAIL 运行 exit=$got（期望 5）"
  else echo "  FAIL 链接失败"; fi
else echo "  FAIL 编译失败"; fi

step "4) 应用 B：使用库从没提过的 Holder<u64> —— 缺口就在这里"
if "$BIN" --obj --lib "$OUT/lib_holder.o" "$here/app_gap.mortise" -o "$OUT/app_gap.o" 2>"$OUT/gap.err"; then
  echo "  WARN 竟然成功了 —— 请复核（预期应被拒绝）"
else
  echo "  OK 如预期被拒绝，错误原文："
  sed 's/^/    /' "$OUT/gap.err"
fi

step "5) 提议的语法形态 instance Holder<u64>; —— 当前解析器不认识"
if "$BIN" --check "$here/proposed_instance_syntax.mor" >"$OUT/prop.out" 2>&1; then
  echo "  WARN 竟然通过了"
else
  echo "  OK 如预期被拒绝（证明该特性尚未实现）："
  sed 's/^/    /' "$OUT/prop.out" | head -3
fi

hr
printf '结论：\n'
printf '  · 库已预编译的实例（Holder<s32>）⇒ 应用可直接使用\n'
printf '  · 库没提过的实例（Holder<u64>）⇒ 应用无法使用 ⇒ 缺口\n'
printf '  · 现有兜底：把库源码一起当输入（source-priority），或让库自己用一次该实例\n'
hr
[ "$keep" = 0 ] && echo "（--clean：临时目录已清理）" || echo "（临时产物保留在 $OUT）"
