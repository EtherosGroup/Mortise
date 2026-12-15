#!/usr/bin/env python3
"""阶段 C1 对拍基座：--emit 汇编文本逐字节比对

对照：oracle = mortisec --emit --no-gc --no-opt --no-icf；impl = 自持原型（同参数集）
语料：compiler/tests/codegen（466 个）与 compiler/tests/stdlib（190 组 .files）

用法：
    python3 tests/tools/selfhost-emit-diff.py --inventory
    python3 tests/tools/selfhost-emit-diff.py --check --impl build/selfhost-codegen
    python3 tests/tools/selfhost-emit-diff.py --check --only codegen --limit 20 --impl ...

退出码：0 全一致 / 1 有差异 / 2 用法或环境错误
"""

import argparse
import glob
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
BIN = os.path.join(ROOT, "build", "mortisec")
STDLIB = os.path.abspath(os.path.join(ROOT, "..", "stdlib", "mortise"))

FLAGS = ["--emit", "--no-gc", "--no-opt", "--no-icf"]


def cases():
    out = []
    for p in sorted(glob.glob(os.path.join(ROOT, "tests", "codegen", "*.mortise"))):
        out.append(("codegen", os.path.relpath(p, ROOT), [os.path.relpath(p, ROOT)]))
    for f in sorted(glob.glob(os.path.join(ROOT, "tests", "stdlib", "*.files"))):
        lst = os.path.join(f)
        srcs = [ln.strip() for ln in open(lst, encoding="utf-8") if ln.strip()]
        if not srcs:
            continue
        out.append(("stdlib", os.path.relpath(f, ROOT), srcs))
    return out


def run(exe, srcs):
    cmd = [exe] + FLAGS + srcs
    p = subprocess.run(cmd, capture_output=True, cwd=ROOT)
    return p.returncode, p.stdout, p.stderr


def first_diff(a, b):
    la = a.split(b"\n")
    lb = b.split(b"\n")
    for i in range(max(len(la), len(lb))):
        x = la[i] if i < len(la) else "<缺行>".encode()
        y = lb[i] if i < len(lb) else "<缺行>".encode()
        if x != y:
            return i + 1, x, y
    return 0, b"", b""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--inventory", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl")
    ap.add_argument("--only")
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    corpus = cases()
    if args.only:
        corpus = [c for c in corpus if c[0] == args.only]
    if args.limit:
        corpus = corpus[: args.limit]

    if args.inventory or not args.check:
        n = {}
        for group, _name, _srcs in corpus:
            n[group] = n.get(group, 0) + 1
        print("语料：" + " ".join(f"{k} {v}" for k, v in sorted(n.items())) + f" 合计 {len(corpus)}")
        return 0

    if not args.impl:
        print("缺少 --impl", file=sys.stderr)
        return 2
    impl = args.impl if os.path.isabs(args.impl) else os.path.join(ROOT, args.impl)
    if not os.path.exists(impl):
        print(f"找不到实现：{impl}", file=sys.stderr)
        return 2

    ok = diff = 0
    for group, name, srcs in corpus:
        rc1, out1, err1 = run(BIN, srcs)
        rc2, out2, err2 = run(impl, srcs)
        if (rc1, out1, err1) == (rc2, out2, err2):
            ok += 1
            continue
        diff += 1
        if diff <= 20:
            line, a, b = first_diff(out1, out2)
            print(f"DIFF {group}:{name} 首个差异行 {line}")
            if a or b:
                print(f"  oracle: {a[:160]!r}")
                print(f"  impl  : {b[:160]!r}")
            if (rc1, err1) != (rc2, err2):
                print(f"  退出码/诊断不同：{rc1} vs {rc2}")
    total = ok + diff
    rate = (100.0 * ok / total) if total else 0.0
    print(f"比对结果(emit): 通过 {ok} / {total} 差异 {diff} 匹配率 {rate:.1f}%")
    return 0 if diff == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
