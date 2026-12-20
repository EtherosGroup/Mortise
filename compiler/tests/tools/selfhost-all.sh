#!/usr/bin/env bash
# 自持原型统一回归入口
#
# 构建 9 个自持原型，按顺序执行 tests/tools/selfhost-*.py 对拍门禁
# 门禁断言与语料由现有工具提供，脚本负责构建、日志、计票与逐项汇总
# --quick 跳过 stdlib 全量：shared 62 不跑；ICF / opt / chain 仅跑 codegen + opt 语料
# PE32+ 对拍在 full / quick 两种模式都跑；依赖 gdb，缺 gdb 且选中 pe 时退出码 2
# 汇编指令对拍在 full / quick 两种模式都跑；C 汇编夹具缺失或过期时由工具经 gcc 自动构建
# 退出码 0 全通过 / 1 构建或门禁失败 / 2 用法或环境错误

set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
COMPILER="$(cd "$HERE/../.." && pwd)"
cd "$COMPILER" || exit 2

MODE=full
JOBS=$(nproc 2>/dev/null || echo 4)
if [ "$JOBS" -gt 8 ]; then JOBS=8; fi
ONLY=""
LIST=0
ALL_GATES="tokens parse symbols static check check-diag check-warn check-werror check-refs check-refs-doc libmeta codegen elf asm pe obj shared shared-stdlib debug icf opt chain"
LOG_DIR="build/selfhost-all"
SUMMARY="$LOG_DIR/summary.tsv"
COUNT_PASS=0
COUNT_FAIL=0
COUNT_SKIP=0
BUILD_FAIL=0

usage() {
  cat <<'EOF'
用法：tests/tools/selfhost-all.sh [选项]
  --quick       跳过 stdlib 全量门禁（shared 62 不跑，ICF/opt/chain 取 483 项；PE 与汇编指令对拍照跑）
  --full        全量门禁（默认）
  --jobs N      共享对象、DWARF、PE 与汇编指令对拍并发数（默认 min(nproc, 8)）
  --only LIST   只跑指定门禁，逗号分隔（构建仍执行 9 个原型）
  --list        列出门禁与期望数量
  -h, --help    显示帮助
说明：PE32+ 对拍依赖 gdb，缺 gdb 且选中 pe 时退出码 2；汇编指令对拍的 C 汇编夹具由 gcc 构建
退出码：0 全部通过 / 1 有失败或数量漂移 / 2 用法或环境错误
EOF
}

list_gates() {
  echo "门禁清单（期望通过数 full / quick）："
  echo "  tokens        1295 / 1295   selfhost-diff.py"
  echo "  parse         497 / 497     selfhost-parse-diff.py"
  echo "  symbols       497 / 497     selfhost-symbols-diff.py"
  echo "  static        249 / 249     selfhost-static-diff.py"
  echo "  check         1241 / 1241   selfhost-check-diff.py --check"
  echo "  check-diag    1241 / 1241   selfhost-check-diff.py --diagnostics-json"
  echo "  check-warn    1241 / 1241   selfhost-check-diff.py --warnings"
  echo "  check-werror  1241 / 1241   selfhost-check-diff.py --warnings-as-errors"
  echo "  check-refs    1241 / 1241   selfhost-check-diff.py --refs-json"
  echo "  check-refs-doc 1241 / 1241  selfhost-check-diff.py --refs-json --refs-doc-only"
  echo "  libmeta       44 / 44       selfhost-libmeta-diff.py"
  echo "  codegen       158 / 158     selfhost-codegen-diff.py"
  echo "  elf           473 / 473     selfhost-elf-diff.py --all-supported"
  echo "  asm           4918 / 4918   selfhost-asm-diff.py --check --jobs"
  echo "  pe            473 / 473     selfhost-pe-diff.py（正例 473、负例 1；需 gdb）"
  echo "  obj           73 / 73       selfhost-obj-diff.py"
  echo "  shared        42 / 42       selfhost-shared-diff.py --corpus lib,libmeta"
  echo "  shared-stdlib 62 / -        selfhost-shared-diff.py --corpus stdlib"
  echo "  debug         588 / 588     selfhost-debug-diff.py"
  echo "  icf           675 / 483     selfhost-icfopt-diff.py --mode icf"
  echo "  opt           675 / 483     selfhost-icfopt-diff.py --mode opt"
  echo "  chain         675 / 483     selfhost-icfopt-diff.py --mode chain"
}

while [ $# -gt 0 ]; do
  case "$1" in
    --quick) MODE=quick ;;
    --full) MODE=full ;;
    --jobs)
      if [ $# -lt 2 ]; then echo "错误：--jobs 缺少数值"; exit 2; fi
      JOBS="$2"; shift ;;
    --only)
      if [ $# -lt 2 ]; then echo "错误：--only 缺少列表"; exit 2; fi
      ONLY="$2"; shift ;;
    --list) LIST=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "错误：未知选项 $1"; usage; exit 2 ;;
  esac
  shift
done

case "$JOBS" in
  ''|*[!0-9]*) echo "错误：--jobs 需要正整数：$JOBS"; exit 2 ;;
esac
if [ "$JOBS" -lt 1 ]; then echo "错误：--jobs 需要正整数：$JOBS"; exit 2; fi

if [ -n "$ONLY" ]; then
  for g in $(printf '%s' "$ONLY" | tr ',' ' '); do
    case " $ALL_GATES " in
      *" $g "*) ;;
      *) echo "错误：未知门禁 $g"; exit 2 ;;
    esac
  done
fi

if [ "$LIST" = 1 ]; then
  list_gates
  exit 0
fi

if ! command -v python3 >/dev/null 2>&1; then
  echo "错误：缺少 python3"
  exit 2
fi
if ! command -v make >/dev/null 2>&1; then
  echo "错误：缺少 make"
  exit 2
fi
if ! command -v awk >/dev/null 2>&1; then
  echo "错误：缺少 awk"
  exit 2
fi

elapsed() {
  awk -v a="$1" -v b="$2" 'BEGIN { printf "%.1f", (b - a) / 1000000000 }'
}

selected_gate() {
  if [ -z "$ONLY" ]; then return 0; fi
  case ",$ONLY," in
    *",$1,"*) return 0 ;;
  esac
  return 1
}

# PE32+ 对拍依赖 gdb 捕获 windows 汇编文本
if ! command -v gdb >/dev/null 2>&1 && selected_gate pe; then
  echo "错误：缺少 gdb：PE32+ 对拍依赖 gdb 捕获 windows 汇编文本"
  exit 2
fi

# 汇编指令对拍的 C 汇编夹具由 gcc 构建
if ! command -v gcc >/dev/null 2>&1 && selected_gate asm; then
  echo "错误：缺少 gcc：汇编指令对拍需要 gcc 构建 C 汇编夹具"
  exit 2
fi

gate_bins() {
  case "$1" in
    tokens) echo "lexer" ;;
    parse) echo "parser" ;;
    symbols) echo "symbols" ;;
    static) echo "lexer parser symbols" ;;
    check|check-diag|check-warn|check-werror|check-refs|check-refs-doc) echo "sema" ;;
    libmeta) echo "libmeta" ;;
    codegen) echo "codegen" ;;
    elf|asm|pe|obj|shared|shared-stdlib|debug) echo "elf" ;;
    icf) echo "icf" ;;
    opt) echo "opt" ;;
    chain) echo "icf opt" ;;
  esac
}

# 输出 passed diff skip；汇总行缺失或无法解析时输出 NA
parse_gate() {
  python3 - "$1" "$2" <<'PY'
import re
import sys

gid, path = sys.argv[1], sys.argv[2]
try:
    text = open(path, encoding="utf-8", errors="replace").read()
except OSError:
    print("NA NA NA")
    sys.exit(0)

def find(pattern):
    return re.search(pattern, text, re.M)

passed = diff = skip = None
if gid == "tokens":
    m = find(r"^对照项 \d+\s+通过 (\d+)\s+差异 (\d+)\s+跳过 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), m.group(3)
elif gid in ("parse", "symbols", "libmeta"):
    m = find(r"^比对结果: 通过 (\d+) / \d+ 差异 (\d+) 跳过 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), m.group(3)
elif gid == "static":
    m = find(r"^静态夹具对拍: 文件 \d+\s+对照项 \d+\s+通过 (\d+)\s+差异 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), "0"
elif gid.startswith("check"):
    m = find(r"^比对结果\([^)]*\): 覆盖子集内通过 (\d+) / \d+ 差异 (\d+) 子集外跳过 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), m.group(3)
elif gid == "codegen":
    m = find(r"^比对结果\(codegen\): 通过 (\d+) / \d+ 差异 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), "0"
elif gid == "elf":
    m = find(r"^比对结果\(elf\)：夹具 (\d+)/\d+ 通过；文件 \d+/\d+；stdin \d+/\d+；差异 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), "0"
elif gid == "asm":
    # 跳过列固定 0（工具无跳过口径）
    m = find(r"^总结果：用例 (\d+)；差异 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), "0"
elif gid == "pe":
    # 跳过列取负例一致数
    m = find(r"^比对结果\(pe\)：语料 \d+；正例 (\d+)/\d+ 通过；负例 (\d+)/\d+ 一致；汇编前拒绝 \d+；文件 \d+/\d+；stdin \d+/\d+；差异 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(3), m.group(2)
elif gid == "obj":
    m = find(r"^比对结果\(obj\)：语料 \d+；正例 (\d+)/\d+ 通过；C 拒绝 (\d+)（负例）；文件 \d+/\d+；stdin \d+/\d+；差异 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(3), m.group(2)
elif gid in ("shared", "shared-stdlib"):
    m = find(r"^比对结果\(shared\)：语料 \d+；正例 \d+；原始字节 (\d+)/\d+；归一化 \d+/\d+；C 未初始化 weak \d+；差异 (\d+)；跳过 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), m.group(3)
elif gid == "debug":
    m = find(r"^比对结果\(debug\)：语料 \d+；正例 \d+；原始字节 (\d+)/\d+；差异 (\d+)；跳过 (\d+)")
    if m:
        passed, diff, skip = m.group(1), m.group(2), m.group(3)
elif gid in ("icf", "opt", "chain"):
    label = {"icf": r"ICF 单独", "opt": r"opt 单独\(C ICF 文本\)", "chain": r"链式 ICF\+opt"}[gid]
    m = find(r"^比对结果\(" + label + r"\): 通过 (\d+) / \d+ 差异 (\d+)(?: oracle 失败 (\d+))?")
    if m:
        passed = m.group(1)
        diff = str(int(m.group(2)) + int(m.group(3) or 0))
        skip = "0"

if passed is None:
    print("NA NA NA")
else:
    print(passed, diff, skip)
PY
}

record_gate() {
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$4" "$5" "$6" "$7" "$8" >> "$SUMMARY"
}

run_gate() {
  local id="$1" expect_pass="$2" expect_skip="$3"
  shift 3
  selected_gate "$id" || return 0
  local log="$LOG_DIR/$id.log" missing="" b
  for b in $(gate_bins "$id"); do
    if [ ! -x "build/selfhost-$b" ]; then
      missing="$missing build/selfhost-$b"
    fi
  done
  if [ -n "$missing" ]; then
    record_gate "$id" "$expect_pass" "NA" "NA" "NA" "0.0" "FAIL" "缺少原型$missing"
    echo "FAIL($id): 缺少原型$missing"
    COUNT_FAIL=$((COUNT_FAIL + 1))
    return 0
  fi
  local start end secs rc passed diff skip status note
  start=$(date +%s%N)
  "$@" > "$log" 2>&1
  rc=$?
  end=$(date +%s%N)
  secs=$(elapsed "$start" "$end")
  passed="NA"
  diff="NA"
  skip="NA"
  read -r passed diff skip < <(parse_gate "$id" "$log")
  status="PASS"
  note=""
  if [ "$passed" = "NA" ] || [ -z "$passed" ]; then
    status="FAIL"
    passed="NA"; diff="NA"; skip="NA"
    note="汇总解析失败"
  else
    if [ "$rc" -ne 0 ]; then
      status="FAIL"
      note="工具退出码 $rc"
    fi
    if [ "$passed" -ne "$expect_pass" ]; then
      status="FAIL"
      note="$note；通过数漂移 期望 $expect_pass 实测 $passed"
    fi
    if [ "$diff" -ne 0 ]; then
      status="FAIL"
      note="$note；差异 $diff"
    fi
    if [ "$skip" -ne "$expect_skip" ]; then
      status="FAIL"
      note="$note；跳过数漂移 期望 $expect_skip 实测 $skip"
    fi
    note=$(printf '%s' "$note" | sed 's/^；//')
  fi
  if [ "$status" = "PASS" ]; then
    echo "PASS($id): 通过 $passed / $expect_pass  差异 $diff  跳过 $skip  耗时 $secs s"
    COUNT_PASS=$((COUNT_PASS + 1))
  else
    echo "FAIL($id): 通过 $passed / $expect_pass  差异 $diff  跳过 $skip  耗时 $secs s  $note"
    echo "  日志尾部 $log"
    tail -n 12 "$log" | sed 's/^/    /'
    COUNT_FAIL=$((COUNT_FAIL + 1))
  fi
  record_gate "$id" "$expect_pass" "$passed" "$diff" "$skip" "$secs" "$status" "$note"
}

skip_gate() {
  local id="$1" expect="$2" note="$3"
  selected_gate "$id" || return 0
  record_gate "$id" "$expect" "-" "-" "-" "0.0" "SKIP" "$note"
  echo "SKIP($id): $note（期望 $expect 项）"
  COUNT_SKIP=$((COUNT_SKIP + 1))
}

TOTAL_START=$(date +%s%N)
mkdir -p "$LOG_DIR" || exit 2
rm -f "$LOG_DIR"/*.log "$SUMMARY"
: > "$SUMMARY"
echo "自持原型统一回归：模式 $MODE  并发 $JOBS"

echo "构建：9 个原型（build/selfhost-<名>）"
BUILD_START=$(date +%s%N)
if ! make -j"$JOBS" > "$LOG_DIR/build-compiler.log" 2>&1; then
  echo "FAIL(build): C 编译器构建失败"
  echo "  日志尾部 $LOG_DIR/build-compiler.log"
  tail -n 12 "$LOG_DIR/build-compiler.log" | sed 's/^/    /'
  echo "日志目录 $LOG_DIR"
  exit 1
fi
for name in lexer parser symbols sema codegen elf libmeta icf opt; do
  bin="build/selfhost-$name"
  log="$LOG_DIR/build-$name.log"
  rm -f "$bin"
  start=$(date +%s%N)
  if ./build/mortisec --elf --stdlib ../stdlib/mortise "selfhost/$name.mortise" -o "$bin" > "$log" 2>&1; then
    end=$(date +%s%N)
    secs=$(elapsed "$start" "$end")
    echo "PASS(build): $name -> $bin  耗时 $secs s"
  else
    end=$(date +%s%N)
    secs=$(elapsed "$start" "$end")
    echo "FAIL(build): $name  耗时 $secs s  日志 $log"
    tail -n 8 "$log" | sed 's/^/    /'
    BUILD_FAIL=$((BUILD_FAIL + 1))
  fi
done
BUILD_END=$(date +%s%N)
BUILD_SECS=$(elapsed "$BUILD_START" "$BUILD_END")
echo "构建完成：总耗时 $BUILD_SECS s  失败 $BUILD_FAIL 个"

echo "门禁：按顺序执行"
run_gate tokens 1295 0 python3 tests/tools/selfhost-diff.py --check --impl build/selfhost-lexer
run_gate parse 497 0 python3 tests/tools/selfhost-parse-diff.py --check --impl build/selfhost-parser
run_gate symbols 497 0 python3 tests/tools/selfhost-symbols-diff.py --check --impl build/selfhost-symbols
run_gate static 249 0 python3 tests/tools/selfhost-static-diff.py --impl-dir build
run_gate check 1241 0 python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema
run_gate check-diag 1241 0 python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --diagnostics-json
run_gate check-warn 1241 0 python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --warnings
run_gate check-werror 1241 0 python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --warnings-as-errors
run_gate check-refs 1241 0 python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --refs-json
run_gate check-refs-doc 1241 0 python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --refs-json --refs-doc-only
run_gate libmeta 44 1 python3 tests/tools/selfhost-libmeta-diff.py --check --impl build/selfhost-libmeta
run_gate codegen 158 0 python3 tests/tools/selfhost-codegen-diff.py --check --impl build/selfhost-codegen
run_gate elf 473 0 python3 tests/tools/selfhost-elf-diff.py --check --all-supported --impl build/selfhost-elf
run_gate asm 4918 0 python3 tests/tools/selfhost-asm-diff.py --check --jobs "$JOBS" --impl build/selfhost-elf
run_gate pe 473 1 python3 tests/tools/selfhost-pe-diff.py --check --impl build/selfhost-elf --jobs "$JOBS"
run_gate obj 73 5 python3 tests/tools/selfhost-obj-diff.py --check --impl build/selfhost-elf
run_gate shared 42 0 python3 tests/tools/selfhost-shared-diff.py --check --corpus lib,libmeta --jobs "$JOBS" --impl build/selfhost-elf
if [ "$MODE" = "quick" ]; then
  skip_gate shared-stdlib 62 "--quick 跳过 stdlib 共享对象"
else
  run_gate shared-stdlib 62 0 python3 tests/tools/selfhost-shared-diff.py --check --corpus stdlib --jobs "$JOBS" --impl build/selfhost-elf
fi
run_gate debug 588 5 python3 tests/tools/selfhost-debug-diff.py --check --jobs "$JOBS" --impl build/selfhost-elf
if [ "$MODE" = "quick" ]; then
  run_gate icf 483 0 python3 tests/tools/selfhost-icfopt-diff.py --check --mode icf --only codegen,opt --impl-icf build/selfhost-icf
  run_gate opt 483 0 python3 tests/tools/selfhost-icfopt-diff.py --check --mode opt --only codegen,opt --impl-opt build/selfhost-opt
  run_gate chain 483 0 python3 tests/tools/selfhost-icfopt-diff.py --check --mode chain --only codegen,opt --impl-icf build/selfhost-icf --impl-opt build/selfhost-opt
else
  run_gate icf 675 0 python3 tests/tools/selfhost-icfopt-diff.py --check --mode icf --impl-icf build/selfhost-icf
  run_gate opt 675 0 python3 tests/tools/selfhost-icfopt-diff.py --check --mode opt --impl-opt build/selfhost-opt
  run_gate chain 675 0 python3 tests/tools/selfhost-icfopt-diff.py --check --mode chain --impl-icf build/selfhost-icf --impl-opt build/selfhost-opt
fi
TOTAL_END=$(date +%s%N)
TOTAL_SECS=$(elapsed "$TOTAL_START" "$TOTAL_END")

echo
echo "逐项汇总："
while IFS=$'\t' read -r id ep passed diff skip secs status note; do
  if [ "$status" = "SKIP" ]; then
    echo "  $id：跳过 期望 $ep 项  $note"
  elif [ "$status" = "PASS" ]; then
    echo "  $id：通过 $passed / $ep  差异 $diff  跳过 $skip  耗时 $secs s"
  else
    echo "  $id：失败 通过 $passed / $ep  差异 $diff  跳过 $skip  耗时 $secs s  $note"
  fi
done < "$SUMMARY"
echo
echo "结果：通过 $COUNT_PASS 项  失败 $COUNT_FAIL 项  跳过 $COUNT_SKIP 项  构建失败 $BUILD_FAIL 个  总耗时 $TOTAL_SECS s"
echo "日志目录：$LOG_DIR"
if [ "$BUILD_FAIL" -ne 0 ] || [ "$COUNT_FAIL" -ne 0 ]; then
  exit 1
fi
exit 0
