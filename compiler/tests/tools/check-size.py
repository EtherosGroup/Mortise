#!/usr/bin/env python3
"""产物体积预算（防止码生/标准库改动让产物意外膨胀）

阈值刻意留足余量（当前实测值的 ~2×）：失败只说明「显著变大」，需要人工确认为何
基准（实测，含 --gc 的类/方法裁剪、泛型骨架 P0 与函数体去重 ICF P1）：
  hello（最小程序）           11 934 B
  wordcount --stdlib（隐含 gc） 20 141 B
  grep --stdlib                25 482 B
  jsoncfg --stdlib             46 608 B
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.path.join(ROOT, "build", "mortisec")
STDLIB = os.path.join(ROOT, "..", "stdlib", "mortise", "lang")
EXAMPLES = os.path.join(ROOT, "..", "examples")

HELLO = 'package app;\ns32 main() { return 0; }\n'


def build(args, out):
    p = subprocess.run([BIN, "--elf"] + args + ["-o", out], capture_output=True)
    if p.returncode != 0:
        print("构建失败：", " ".join(args), p.stderr.decode("utf-8", "replace")[:200])
        return None
    return os.path.getsize(out)


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-size-check-")
    hello = os.path.join(tmp, "hello.mortise")
    with open(hello, "w", encoding="utf-8") as fh:
        fh.write(HELLO)
    cases = [
        ("hello（最小程序）", [hello], 20 * 1024),
        ("wordcount --stdlib", ["--stdlib", STDLIB, os.path.join(EXAMPLES, "wordcount.mortise")], 40 * 1024),
        ("grep --stdlib", ["--stdlib", STDLIB, os.path.join(EXAMPLES, "grep.mortise")], 50 * 1024),
        ("jsoncfg --stdlib", ["--stdlib", STDLIB, os.path.join(EXAMPLES, "jsoncfg.mortise")], 80 * 1024),
    ]
    bad = 0
    parts = []
    for name, args, limit in cases:
        size = build(args, os.path.join(tmp, "a.elf"))
        if size is None:
            bad += 1
            continue
        if size > limit:
            print(f"FAIL(size): {name} = {size} B > 预算 {limit} B")
            bad += 1
        else:
            parts.append(f"{name}={size}B")
    if not bad:
        print("PASS(size): 产物在预算内（" + "，".join(parts) + "）")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
