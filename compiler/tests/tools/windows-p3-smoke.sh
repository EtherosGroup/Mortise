#!/usr/bin/env bash
# Windows P3 冒烟：堆（alloc/realloc/free、--heap-size、--check-leaks）、时间、argv、环境变量
# 对拍方式：同一份 .mortise 分别产宿主 ELF 与 PE32+，Linux 与 Windows 各跑一次，比对 stdout / 退出码 / 诊断
# 用法：tests/tools/windows-p3-smoke.sh [--bin build/mortisec] [--vm winvm] [--outdir build/windows-p3] [--keep]
# 前置：已 make；ssh/scp 可连上 $VM（默认 shell PowerShell，见 windows-vm-access 技能）
# 退出码：0 全部通过 / 1 有失败 / 2 用法或环境错误
# 复跑：cd compiler && tests/tools/windows-p3-smoke.sh
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
COMPILER=$(cd "$HERE/../.." && pwd)
BIN=$COMPILER/build/mortisec
VM=winvm
OUT=$COMPILER/build/windows-p3
KEEP=0
while [ $# -gt 0 ]; do
  case "$1" in
    --bin) BIN=${2:?}; shift 2 ;;
    --vm) VM=${2:?}; shift 2 ;;
    --outdir) OUT=${2:?}; shift 2 ;;
    --keep) KEEP=1; shift ;;
    -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
[ -x "$BIN" ] || { echo "SKIP(windows-p3): 缺少可执行编译器 $BIN（先 make）" >&2; exit 2; }
STDLIB=$(cd "$COMPILER/../stdlib/mortise" && pwd)
FIX=$COMPILER/tests/windows
SSH=(ssh -F "$HOME/.ssh/config" "$VM")
SCP=(scp -F "$HOME/.ssh/config")
mkdir -p "$OUT" || exit 2

fail=0
ok() { echo "PASS(windows-p3): $*"; }
bad() { echo "FAIL(windows-p3): $*"; fail=1; }

"${SSH[@]}" 'Write-Output ok' >/dev/null 2>&1   || { echo "SKIP(windows-p3): 无法通过 ssh 连接 $VM（~/.ssh/config 的 Host $VM）" >&2; exit 2; }

# ---- 构建：宿主 ELF 与 Windows PE 各一份 ----
build() { # build <标签> <产物> <参数...>
  local tag=$1 out=$2
  shift 2
  "$BIN" --elf "$@" -o "$out" 2>"$OUT/build.log" && return 0
  bad "编译失败（$tag，见 $OUT/build.log）"
  return 1
}
build host-elf  "$OUT/p3.elf"   --stdlib "$STDLIB" "$FIX/p3_heap_time_env.mortise" || exit 1
build win-pe    "$OUT/p3.exe"   --target windows --stdlib "$STDLIB" "$FIX/p3_heap_time_env.mortise" || exit 1
build host-cap  "$OUT/cap.elf"  --stdlib "$STDLIB" --heap-size 65536 "$FIX/p3_heap_cap.mortise" || exit 1
build win-cap   "$OUT/cap.exe"  --target windows --stdlib "$STDLIB" --heap-size 65536 "$FIX/p3_heap_cap.mortise" || exit 1
build host-leak "$OUT/leak.elf" --stdlib "$STDLIB" --check-leaks "$FIX/p3_leak.mortise" || exit 1
build win-leak  "$OUT/leak.exe" --target windows --stdlib "$STDLIB" --check-leaks "$FIX/p3_leak.mortise" || exit 1
ok "构建宿主 ELF 与 PE32+（堆/时间/argv/环境、堆上限、泄漏检测）"

# ---- 宿主侧基准 ----
P3ENV=ok42 "$OUT/p3.elf" alpha "beta gamma" >"$OUT/host.stdout" 2>"$OUT/host.stderr"
host_rc=$?
"$OUT/cap.elf" >"$OUT/cap.host.out" 2>&1
cap_host_rc=$?
"$OUT/leak.elf" >"$OUT/leak.host.out" 2>&1
leak_host_rc=$?

# ---- 远端脚本：参数、环境变量、退出码逐项带标记输出 ----
cat >"$OUT/p3smoke.ps1" <<'PS'
$ErrorActionPreference = 'Continue'
$env:P3ENV = 'ok42'
$out = & (Join-Path $PSScriptRoot 'p3.exe') alpha 'beta gamma' 2>&1
$rc = $LASTEXITCODE
foreach ($l in $out) { [Console]::Out.WriteLine([string]$l) }
[Console]::Out.WriteLine("__RC_P3__=$rc")
$out = & (Join-Path $PSScriptRoot 'cap.exe') 2>&1
$rc = $LASTEXITCODE
[Console]::Out.WriteLine("__OUT_CAP__=" + (($out | Out-String) -replace "`r?`n", " "))
[Console]::Out.WriteLine("__RC_CAP__=$rc")
$out = & (Join-Path $PSScriptRoot 'leak.exe') 2>&1
$rc = $LASTEXITCODE
[Console]::Out.WriteLine("__OUT_LEAK__=" + (($out | Out-String) -replace "`r?`n", " "))
[Console]::Out.WriteLine("__RC_LEAK__=$rc")
PS

"${SCP[@]}" "$OUT/p3.exe" "$OUT/cap.exe" "$OUT/leak.exe" "$OUT/p3smoke.ps1" "$VM:" >/dev/null 2>&1   || { bad "上传失败（scp 到 $VM）"; exit 1; }
"${SSH[@]}" 'powershell -NoProfile -ExecutionPolicy Bypass -File p3smoke.ps1' >"$OUT/win.raw" 2>"$OUT/win.err"   || { bad "远端执行失败（见 $OUT/win.err）"; exit 1; }

# ---- 归一化（去掉 CR，切出程序输出与标记） ----
tr -d '\r' <"$OUT/win.raw" >"$OUT/win.out"
awk '/^__RC_P3__=/{exit} {print}' "$OUT/win.out" >"$OUT/win.stdout"
win_rc=$(sed -n 's/^__RC_P3__=//p' "$OUT/win.out" | head -1)
win_cap_rc=$(sed -n 's/^__RC_CAP__=//p' "$OUT/win.out" | head -1)
win_leak_rc=$(sed -n 's/^__RC_LEAK__=//p' "$OUT/win.out" | head -1)
win_cap_out=$(sed -n 's/^__OUT_CAP__=//p' "$OUT/win.out" | head -1)
win_leak_out=$(sed -n 's/^__OUT_LEAK__=//p' "$OUT/win.out" | head -1)

# ---- 断言：主用例（堆/时间/argv/环境/输出） ----
if [ "$host_rc" = "0" ] && [ "$win_rc" = "0" ]; then
  ok "主用例退出码一致（0）"
else
  bad "主用例退出码：Windows ${win_rc:-?} / Linux $host_rc（期望 0）"
fi
if diff -u "$OUT/host.stdout" "$OUT/win.stdout" >"$OUT/stdout.diff" 2>&1; then
  ok "stdout 与 Linux 逐行一致（$(wc -l <"$OUT/host.stdout") 行）"
else
  bad "stdout 与 Linux 不一致（见 $OUT/stdout.diff）"
fi

# ---- 断言：--heap-size 65536 硬上限（宿主与 Windows 都是 137） ----
if [ "$cap_host_rc" = "137" ] && [ "$win_cap_rc" = "137" ]; then
  ok "--heap-size 65536 上限：两侧 exit 137"
else
  bad "--heap-size 上限：Windows ${win_cap_rc:-?} / Linux $cap_host_rc（期望 137）"
fi
if printf '%s' "$win_cap_out" | grep -q "allocation failed"; then
  ok "超上限诊断经 WriteFile 写到 stderr"
else
  bad "超上限诊断缺失：'$win_cap_out'"
fi

# ---- 断言：--check-leaks（宿主与 Windows 都是 140） ----
if [ "$leak_host_rc" = "140" ] && [ "$win_leak_rc" = "140" ]; then
  ok "--check-leaks 泄漏：两侧 exit 140"
else
  bad "--check-leaks：Windows ${win_leak_rc:-?} / Linux $leak_host_rc（期望 140）"
fi
if printf '%s' "$win_leak_out" | grep -q "memory leak detected at exit"; then
  ok "泄漏诊断经 WriteFile 写到 stderr"
else
  bad "泄漏诊断缺失：'$win_leak_out'"
fi

if [ "$KEEP" = "0" ]; then
  "${SSH[@]}" 'Remove-Item -Force -ErrorAction SilentlyContinue p3.exe,cap.exe,leak.exe,p3smoke.ps1' >/dev/null 2>&1 || true
else
  echo "保留远端文件：p3.exe cap.exe leak.exe p3smoke.ps1"
fi

if [ "$fail" = "0" ]; then
  echo "PASS(windows-p3): 堆/时间/argv/环境变量在 PE32+ 与 Linux 宿主上一致"
  exit 0
fi
echo "FAIL(windows-p3): 有断言失败（产物与日志在 $OUT）" >&2
exit 1
