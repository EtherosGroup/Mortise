#!/usr/bin/env python3
"""阶段 C：ICF 与 opt 原型对拍

输入文本：C 版 mortisec --emit --no-gc --no-opt --no-icf <srcs>
ICF 对照：C 版 mortisec --emit --no-gc --no-opt <srcs>
opt 对照：C 版 mortisec --emit --no-gc <srcs>
原型读 stdin，写 stdout

用法：
    python3 tests/tools/selfhost-icfopt-diff.py --inventory
    python3 tests/tools/selfhost-icfopt-diff.py --check --mode icf
    python3 tests/tools/selfhost-icfopt-diff.py --check --mode all --only codegen --limit 20
    python3 tests/tools/selfhost-icfopt-diff.py --check --mode opt --skip asm,volatile
    python3 tests/tools/selfhost-icfopt-diff.py --check --mode chain --only stdlib --impl-icf build/selfhost-icf --impl-opt build/selfhost-opt

模式：
    icf    原型 ICF 输出与 C --emit --no-gc --no-opt 比较
    opt    C ICF 文本交给原型 opt，结果与 C --emit --no-gc 比较
    chain  原型 ICF 输出交给原型 opt，结果与 C --emit --no-gc 比较
    all    以上三项都跑

--skip 接受逗号分隔的列表；条目匹配 group:name、name 或去掉扩展名的 name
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

FLAGS_INPUT = ["--emit", "--no-gc", "--no-opt", "--no-icf"]
FLAGS_ICF = ["--emit", "--no-gc", "--no-opt"]
FLAGS_FULL = ["--emit", "--no-gc"]


def cases():
    out = []
    for p in sorted(glob.glob(os.path.join(ROOT, "tests", "codegen", "*.mortise"))):
        out.append(("codegen", os.path.relpath(p, ROOT), [os.path.relpath(p, ROOT)]))
    for f in sorted(glob.glob(os.path.join(ROOT, "tests", "stdlib", "*.files"))):
        srcs = [tok for ln in open(f, encoding="utf-8") for tok in ln.split() if tok]
        if srcs:
            out.append(("stdlib", os.path.relpath(f, ROOT), srcs))
    for p in sorted(glob.glob(os.path.join(ROOT, "tests", "opt", "*.mortise"))):
        out.append(("opt", os.path.relpath(p, ROOT), [os.path.relpath(p, ROOT)]))
    return out


def skip_match(case, pats):
    group, name, _srcs = case
    stem = os.path.splitext(os.path.basename(name))[0]
    for pat in pats:
        if pat and (pat in group + ":" + name or pat in name or pat == stem):
            return True
    return False


def run_c(flags, srcs, timeout):
    p = subprocess.run([BIN] + flags + srcs, capture_output=True, cwd=ROOT, timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def run_impl(exe, text, timeout):
    p = subprocess.run([exe], input=text, capture_output=True, cwd=ROOT, timeout=timeout)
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


def show_diff(tag, group, name, want, got, rc, err, budget, total):
    total[0] += 1
    if total[0] > budget:
        return
    line, a, b = first_diff(want, got)
    print(f"DIFF[{tag}] {group}:{name} 首个差异行 {line}")
    if rc != 0:
        print(f"  原型退出码 {rc}")
    if a or b:
        print(f"  期望: {a[:160]!r}")
        print(f"  实际: {b[:160]!r}")
    if err:
        print(f"  诊断: {err[:200]!r}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--inventory", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--mode", choices=["icf", "opt", "chain", "all"], default="all")
    ap.add_argument("--impl-icf", default="build/selfhost-icf")
    ap.add_argument("--impl-opt", default="build/selfhost-opt")
    ap.add_argument("--only", default="")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--skip", action="append", default=[])
    ap.add_argument("--max-diffs", type=int, default=20)
    ap.add_argument("--timeout", type=int, default=60)
    args = ap.parse_args()

    corpus = cases()
    if args.only:
        wanted = [x.strip() for x in args.only.split(",") if x.strip()]
        corpus = [c for c in corpus if c[0] in wanted]
    pats = []
    for s in args.skip:
        pats.extend(x.strip() for x in s.split(",") if x.strip())
    if pats:
        corpus = [c for c in corpus if not skip_match(c, pats)]
    if args.limit > 0:
        corpus = corpus[: args.limit]

    if args.inventory or not args.check:
        n = {}
        for group, _name, _srcs in corpus:
            n[group] = n.get(group, 0) + 1
        print("语料：" + " ".join(f"{k} {v}" for k, v in sorted(n.items())) + f" 合计 {len(corpus)}")
        return 0

    modes = [args.mode] if args.mode != "all" else ["icf", "opt", "chain"]
    impl = {}
    for m in modes:
        if m in ("icf", "chain"):
            impl["icf"] = os.path.join(ROOT, args.impl_icf) if not os.path.isabs(args.impl_icf) else args.impl_icf
            if not os.path.exists(impl["icf"]):
                print(f"找不到 ICF 实现：{impl['icf']}", file=sys.stderr)
                return 2
        if m in ("opt", "chain"):
            impl["opt"] = os.path.join(ROOT, args.impl_opt) if not os.path.isabs(args.impl_opt) else args.impl_opt
            if not os.path.exists(impl["opt"]):
                print(f"找不到 opt 实现：{impl['opt']}", file=sys.stderr)
                return 2

    stats = {m: {"ok": 0, "diff": 0, "oracle": 0} for m in modes}
    diff_budget = args.max_diffs
    diff_seen = {m: [0] for m in modes}
    for group, name, srcs in corpus:
        rc_in, in_text, err_in = run_c(FLAGS_INPUT, srcs, args.timeout)
        if rc_in != 0:
            for m in modes:
                stats[m]["oracle"] += 1
            continue
        rc_icf_want, icf_want, _ = run_c(FLAGS_ICF, srcs, args.timeout)
        rc_full_want, full_want, _ = run_c(FLAGS_FULL, srcs, args.timeout)
        if rc_icf_want != 0 or rc_full_want != 0:
            for m in modes:
                stats[m]["oracle"] += 1
            continue

        icf_got = None
        if "icf" in impl:
            rc_i, icf_got, err_i = run_impl(impl["icf"], in_text, args.timeout)
        if "icf" in modes:
            if rc_i == 0 and icf_got == icf_want:
                stats["icf"]["ok"] += 1
            else:
                stats["icf"]["diff"] += 1
                show_diff("icf", group, name, icf_want, icf_got, rc_i, err_i, diff_budget, diff_seen["icf"])

        if "opt" in modes:
            rc_o, opt_got, err_o = run_impl(impl["opt"], icf_want, args.timeout)
            if rc_o == 0 and opt_got == full_want:
                stats["opt"]["ok"] += 1
            else:
                stats["opt"]["diff"] += 1
                show_diff("opt", group, name, full_want, opt_got, rc_o, err_o, diff_budget, diff_seen["opt"])

        if "chain" in modes:
            if icf_got is None:
                rc_i, icf_got, err_i = run_impl(impl["icf"], in_text, args.timeout)
            rc_c, chain_got, err_c = run_impl(impl["opt"], icf_got, args.timeout)
            icf_ok = rc_i == 0 and icf_got == icf_want
            if icf_ok and rc_c == 0 and chain_got == full_want:
                stats["chain"]["ok"] += 1
            else:
                stats["chain"]["diff"] += 1
                show_diff("chain", group, name, full_want, chain_got, rc_c, err_c, diff_budget, diff_seen["chain"])

    labels = {"icf": "ICF 单独", "opt": "opt 单独(C ICF 文本)", "chain": "链式 ICF+opt"}
    for m in modes:
        ok = stats[m]["ok"]
        diff = stats[m]["diff"]
        orc = stats[m]["oracle"]
        total = ok + diff
        rate = (100.0 * ok / total) if total else 0.0
        extra = f" oracle 失败 {orc}" if orc else ""
        print(f"比对结果({labels[m]}): 通过 {ok} / {total} 差异 {diff} 匹配率 {rate:.1f}%{extra}")
    bad = any(stats[m]["diff"] or stats[m]["oracle"] for m in modes)
    return 1 if bad else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except subprocess.TimeoutExpired as e:
        print(f"超时：{e}", file=sys.stderr)
        sys.exit(2)
