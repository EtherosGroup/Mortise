#!/usr/bin/env python3
"""代码体积/编译耗时报告（信息性；不进 `make test`）

对比同一示例的两种构建方式：
  ① `--stdlib <全部标准库>`：省心，但会把这些源文件里的**所有**函数都发射进产物；
  ② 只显式给真正用到的标准库文件：产物最小
同时给「最小程序」基线，便于判断标准库带来的固定开销
"""
import os
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.path.join(ROOT, "build", "mortisec")
STDLIB = os.path.join(ROOT, "..", "stdlib", "mortise", "lang")
EXAMPLES = os.path.join(ROOT, "..", "examples")

CASES = [
    ("wordcount", "wordcount.mortise", ["fs", "os", "io"]),
    ("grep", "grep.mortise", ["fs", "strings", "os", "io"]),
    ("jsoncfg", "jsoncfg.mortise", ["fs", "json", "os", "io"]),
]
HELLO = 'package app;\ns32 main() { return 0; }\n'


def build(args, out):
    t0 = time.time()
    p = subprocess.run([BIN, "--elf"] + args + ["-o", out], capture_output=True)
    dt = time.time() - t0
    if p.returncode != 0:
        print("构建失败：", " ".join(args), p.stderr.decode("utf-8", "replace")[:200])
        return None, dt
    return os.path.getsize(out), dt


def stdlib_files(names):
    return [os.path.join(STDLIB, n + ".mortise") for n in names]


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-size-")
    print("| 目标 | 构建方式 | 产物字节 | 编译耗时 |")
    print("| --- | --- | ---: | ---: |")
    hello = os.path.join(tmp, "hello.mortise")
    with open(hello, "w", encoding="utf-8") as fh:
        fh.write(HELLO)
    size, dt = build([hello], os.path.join(tmp, "hello.elf"))
    if size is not None:
        print(f"| hello（最小程序） | 无标准库 | {size} | {dt*1000:.0f} ms |")
    for name, src, libs in CASES:
        exe = os.path.join(EXAMPLES, src)
        size, dt = build(["--stdlib", STDLIB, exe], os.path.join(tmp, name + "-all.elf"))
        if size is not None:
            print(f"| {name} | `--stdlib`（全部 23 个库） | {size} | {dt*1000:.0f} ms |")
        size, dt = build(stdlib_files(libs) + [exe], os.path.join(tmp, name + "-min.elf"))
        if size is not None:
            print(f"| {name} | 只给用到的 {len(libs)} 个库 | {size} | {dt*1000:.0f} ms |")
    print()
    print("注：可执行单元默认**不做**死代码消除；`--gc` 消除「从 main 不可达的顶层函数」，"
          "而 `--stdlib` 在可执行单元里**隐含 --gc**（所以上表 --stdlib 行已含该优化）。"
          "库单元（`--obj`/`--shared`）保留全部导出，可由链接器裁剪。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
