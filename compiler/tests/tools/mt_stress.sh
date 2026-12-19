#!/bin/bash
# Mortise 并发长压力：多进程、限核、--check-leaks、多轮
#
# 用法：tests/tools/mt_stress.sh [轮数=400] [进程数=4] [每进程轮数=20] [CPU列表=空] [单次超时秒=30]
#   CPU列表非空时用 taskset -c 限核（如 0 或 0-1）
# 产物在临时目录，结束清理
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
bin="$root/build/mortisec"
src="$root/tests/tools/mt_stress_main.mortise"
stdlib="$root/../stdlib/mortise"
rounds=${1:-400}
procs=${2:-4}
reps=${3:-20}
cpus=${4:-}
tmo=${5:-30}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
sed "s/s32 rounds = 200;/s32 rounds = $rounds;/" "$src" > "$work/mt_stress_main.mortise"
for mode in normal leak; do
  flags=""
  [ "$mode" = leak ] && flags="--check-leaks"
  "$bin" $flags --elf --stdlib "$stdlib" "$work/mt_stress_main.mortise" -o "$work/stress-$mode.elf" >/dev/null 2>&1 || {
    echo "BUILD_FAIL mode=$mode"
    exit 2
  }
  chmod +x "$work/stress-$mode.elf"
done
run_one() {
  local mode=$1 elf="$work/stress-$1.elf"
  if [ -n "$cpus" ]; then
    taskset -c "$cpus" timeout -s KILL "$tmo" "$elf" >/dev/null 2>&1
  else
    timeout -s KILL "$tmo" "$elf" >/dev/null 2>&1
  fi
}
fail=0
for p in $(seq 1 "$procs"); do
  (
    for r in $(seq 1 "$reps"); do
      for mode in normal leak; do
        run_one "$mode"
        rc=$?
        if [ "$rc" -ne 0 ]; then
          echo "FAIL proc=$p rep=$r mode=$mode rounds=$rounds rc=$rc cpus=${cpus:-all}" >> "$work/fail"
          exit 0
        fi
      done
    done
  ) &
done
wait
if [ -f "$work/fail" ]; then
  cat "$work/fail"
  echo "MT_STRESS_FAIL"
  fail=1
else
  echo "MT_STRESS_OK rounds=$rounds procs=$procs reps=$reps cpus=${cpus:-all} modes=normal,leak"
fi
exit $fail
