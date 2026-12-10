#!/usr/bin/env python3
"""窥孔优化的运行期收益（信息性）

对内置的 CPU 密集样例分别在 --no-opt 与默认（优化开启）下构建并运行，
打印产物字节数、中位耗时与加速比。机器相关，只作量级参考。

用法：python3 tests/tools/bench-opt.py [--runs N]
"""
import argparse
import os
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.path.join(ROOT, "build", "mortisec")

PROGRAMS = {
    "loop-sum": """
s32 main() {
    s32 i = 0;
    s32 s = 0;
    while (i < 200000000) {
        s = s + i;
        i = i + 1;
    }
    return s & 127;
}
""",
    "fib": """
s32 fib(s32 n) {
    if (n < 2) { return n; }
    return fib(n - 1) + fib(n - 2);
}
s32 main() { return fib(30) & 127; }
""",
    "matmul": """
s32 main() {
    s32 n = 120;
    s32 s = 0;
    for (s32 i = 0; i < n; i = i + 1) {
        for (s32 j = 0; j < n; j = j + 1) {
            for (s32 k = 0; k < n; k = k + 1) {
                s = s + (i * j + k) % 7;
            }
        }
    }
    return s & 127;
}
""",
}


def build(src, out, opt):
    cmd = [BIN, "--elf", src, "-o", out]
    if not opt:
        cmd.insert(2, "--no-opt")
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def run_once(path):
    t0 = time.perf_counter()
    subprocess.run([path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return time.perf_counter() - t0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", type=int, default=5)
    args = ap.parse_args()
    tmp = tempfile.mkdtemp(prefix="mortise-bench-")
    print(f"{'样例':<10} {'产物(B)':>10} {'--no-opt':>10} {'优化':>10} {'加速':>7}")
    for name, src in PROGRAMS.items():
        path = os.path.join(tmp, name + ".mortise")
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(src)
        slow_elf = os.path.join(tmp, name + "-noopt.elf")
        fast_elf = os.path.join(tmp, name + "-opt.elf")
        build(path, slow_elf, opt=False)
        build(path, fast_elf, opt=True)
        slow = statistics.median(run_once(slow_elf) for _ in range(args.runs))
        fast = statistics.median(run_once(fast_elf) for _ in range(args.runs))
        size = os.path.getsize(fast_elf)
        print(f"{name:<10} {size:>10} {slow:>9.3f}s {fast:>9.3f}s {slow / fast:>6.2f}x")


if __name__ == "__main__":
    sys.exit(main())
