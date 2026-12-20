#!/usr/bin/env bash
# Windows P3 全量码生夹具对拍：当前语料 473 个夹具中 469 个 PE32+ 产物在 VM 上执行，退出码与 .exit 比对
# 排除 3 个线程夹具（thread_spawn*，P4 才有 Win32 映射）与 1 个自定义节夹具（attrs_layout_section，PE 不支持自定义节）
# 用法：tests/tools/windows-p3-fixtures.sh [--bin build/mortisec] [--vm winvm] [--outdir build/windows-p3] [--keep]
# 前置：已 make；ssh/scp 可连上 VM；VM 侧有 tar.exe（Windows 10 自带）
# 退出码：0 全部一致（或只剩已知的 2 个未初始化栈数组用例）/ 1 有新增不一致 / 2 用法或环境错误
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
COMPILER=$(cd "$HERE/../.." && pwd)
BIN=$COMPILER/build/mortisec
VM=winvm
OUT=$COMPILER/build/windows-p3
KEEP=0
while [ $# -gt 0 ]; do
  case "$1" in
    --bin) BIN=$2; shift 2 ;;
    --vm) VM=$2; shift 2 ;;
    --outdir) OUT=$2; shift 2 ;;
    --keep) KEEP=1; shift ;;
    -h|--help) sed -n '2,7p' "$0"; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
[ -x "$BIN" ] || { echo "SKIP(windows-p3-fixtures): 缺少可执行编译器 $BIN（先 make）" >&2; exit 2; }
mkdir -p "$OUT/cg" || exit 2

# 已知差异：new T[字面量] 栈数组未清零，宿主恰好读到零页；与 Windows 适配无关
KNOWN="arr_elem_width_store foreach_shapes"

ssh -F "$HOME/.ssh/config" "$VM" 'Write-Output ok' >/dev/null 2>&1 \
  || { echo "SKIP(windows-p3-fixtures): 无法通过 ssh 连接 $VM" >&2; exit 2; }

# ---- 构建 ----
rm -rf "$OUT/cg"
mkdir -p "$OUT/cg"
n=0
badbuild=0
for f in "$COMPILER"/tests/codegen/*.mortise; do
  case "$f" in
    *thread_spawn*|*/attrs_layout_section.mortise) continue ;;
  esac
  b=$(basename "$f" .mortise)
  if ! "$BIN" --elf --target windows "$f" -o "$OUT/cg/$b.exe" >"$OUT/build.log" 2>&1; then
    echo "FAIL(windows-p3-fixtures): $b 编译失败"
    badbuild=1
    continue
  fi
  n=$((n + 1))
done
[ "$badbuild" = 0 ] || exit 1
echo "PASS(windows-p3-fixtures): 构建 $n 个 PE32+ 夹具（排除线程与自定义节夹具）"
( cd "$OUT/cg" && tar -cf "$OUT/cg.tar" . ) || exit 1

# ---- 远端执行 ----
cat >"$OUT/cgrun.ps1" <<'PS'
$ErrorActionPreference = 'Continue'
$dir = Join-Path $PSScriptRoot 'cg'
if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
New-Item -ItemType Directory -Path $dir | Out-Null
& tar.exe -xf (Join-Path $PSScriptRoot 'cg.tar') -C $dir
if ($LASTEXITCODE -ne 0) { [Console]::Out.WriteLine("TARFAIL=$LASTEXITCODE"); exit 9 }
Get-ChildItem $dir -Filter *.exe | Sort-Object Name | ForEach-Object {
  & $_.FullName *> $null
  [Console]::Out.WriteLine($_.Name + "=" + $LASTEXITCODE)
}
PS
scp -F "$HOME/.ssh/config" "$OUT/cg.tar" "$OUT/cgrun.ps1" "$VM:" >/dev/null 2>&1 \
  || { echo "FAIL(windows-p3-fixtures): 上传失败" >&2; exit 1; }
ssh -F "$HOME/.ssh/config" "$VM" 'powershell -NoProfile -ExecutionPolicy Bypass -File cgrun.ps1' >"$OUT/cg.raw" 2>"$OUT/cg.err" \
  || { echo "FAIL(windows-p3-fixtures): 远端执行失败（见 $OUT/cg.err）" >&2; exit 1; }
tr -d '\r' <"$OUT/cg.raw" >"$OUT/cg.out"

# ---- 比对 ----
mismatch=0
ok=0
skip=0
while IFS='=' read -r name code; do
  [ -n "$name" ] || continue
  base=$(basename "$name" .exe)
  exp="$COMPILER/tests/codegen/$base.exit"
  if [ ! -f "$exp" ]; then skip=$((skip + 1)); continue; fi
  want=$(cat "$exp")
  if [ "$want" = "skip" ]; then skip=$((skip + 1)); continue; fi
  if [ "$code" = "$want" ]; then
    ok=$((ok + 1))
    continue
  fi
  known=0
  for k in $KNOWN; do [ "$k" = "$base" ] && known=1; done
  if [ "$known" = 1 ]; then
    echo "KNOWN(windows-p3-fixtures): $base 退出码 $code / 期望 $want（未初始化栈数组）"
  else
    echo "FAIL(windows-p3-fixtures): $base 退出码 $code / 期望 $want"
    mismatch=$((mismatch + 1))
  fi
done <"$OUT/cg.out"

echo "PASS(windows-p3-fixtures): $ok 个夹具退出码与 .exit 一致（$skip 个无 .exit 或 skip）"
if [ "$KEEP" = "0" ]; then
  ssh -F "$HOME/.ssh/config" "$VM" 'Remove-Item -Force -Recurse -ErrorAction SilentlyContinue cg,cg.tar,cgrun.ps1' >/dev/null 2>&1 || true
fi
[ "$mismatch" = 0 ] || { echo "FAIL(windows-p3-fixtures): $mismatch 个新增不一致" >&2; exit 1; }
echo "PASS(windows-p3-fixtures): 无新增不一致（已知 2 个未初始化栈数组用例除外）"
exit 0
