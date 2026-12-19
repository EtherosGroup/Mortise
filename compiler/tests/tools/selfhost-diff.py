#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""selfhost-diff.py — --tokens-json 对照工具（C 版 oracle 对 Mortise 实现）

用法（当前目录 compiler/）:
  python3 tests/tools/selfhost-diff.py --record
  python3 tests/tools/selfhost-diff.py --check --impl build/selfhost-lexer
  python3 tests/tools/selfhost-diff.py --check

验收:
  cd compiler && ../compiler/build/mortisec --elf --stdlib ../stdlib/mortise selfhost/lexer.mortise -o build/selfhost-lexer
  python3 tests/tools/selfhost-diff.py --check --impl build/selfhost-lexer

选项:
  --record / --check     生成基准 / 与实现比对，二选一
  --impl PATH            实现可执行文件，省略时做基准自检（oracle 对基准）
  --oracle PATH          oracle，默认 build/mortisec
  --baseline DIR         基准目录，默认 build/selfhost-tokens
  --filter REGEX         只跑路径命中的 case
  --jobs N               并行进程数，默认 CPU 数
  --max-report N         差异项报告上限，默认 5
  --twice                --record 时连跑两次比对确定性
  --verbose              差异项附尾部片段

基准口径:
  - oracle 命令行: build/mortisec --tokens-json <相对路径>
  - 实现命令行: <impl> <相对路径>（--impl 省略时按 oracle 命令行跑基准自比对）
  - 对照项: stdout 字节、stderr 字节、退出码，三项全同才算通过
  - cwd 为 compiler/；命令行参数与输出 JSON 的 file 字段是同一个相对路径串
  - 基准落 compiler/build/selfhost-tokens/<case>.out|.err|.rc，不入库
  - --check 对一个 case 无基准时现场跑 oracle（同一对照项口径），无需先 --record
  - case 来源: tests/{fixtures,codegen,sema,bounds} 下每个 *.mortise；
    tests/{multi,stdlib} 下每个 *.mortise 与每个 *.files 展开出的 .mortise
  - 差异按偏移逐字节报告，只报首个差异位置

退出码: 0 一致 / 1 有差异 / 2 用法错误
"""

import argparse
import concurrent.futures
import os
import re
import subprocess
import sys

# case 目录与展开方式：dir = 只取本级 *.mortise；group = 本级 *.mortise + *.files 展开
# files_base: .files 内路径的前缀（multi 为裸文件名，前缀 tests/multi/；stdlib 相对 compiler/，前缀空）
CORPORA = (
    ("tests/fixtures", "dir", ""),
    ("tests/codegen", "dir", ""),
    ("tests/sema", "dir", ""),
    ("tests/bounds", "dir", ""),
    ("tests/multi", "group", "tests/multi/"),
    ("tests/stdlib", "group", ""),
)

# 暂不支持的 case: 相对 compiler/ 的路径 → 原因（名词短语，不带句号）
# 例: "tests/codegen/x.mortise": "整数越界诊断位置与 oracle 差 1 列"
# 词法已覆盖的输入不列入
SKIP = {
}

STREAM_NAME = {"out": "stdout", "err": "stderr", "rc": "退出码"}


def usage_error(msg):
    sys.stderr.write("错误：用法：%s\n" % msg)
    return 2


def compiler_root():
    return os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def expand_group(root, rel_dir, files_base):
    """本级 *.mortise 与 *.files 展开的文件，按相对 compiler/ 的路径去重保序"""
    paths = []
    seen = set()

    def add(rel):
        key = os.path.normpath(rel)
        if key in seen:
            return
        seen.add(key)
        paths.append(key)

    abs_dir = os.path.join(root, rel_dir)
    for name in sorted(os.listdir(abs_dir)):
        if name.endswith(".mortise"):
            add(os.path.join(rel_dir, name))
        elif name.endswith(".files"):
            with open(os.path.join(abs_dir, name), "r", encoding="utf-8", errors="replace") as f:
                for tok in f.read().split():
                    if not tok.endswith(".mortise"):
                        continue
                    add(os.path.normpath(files_base + tok))
    return paths


def collect_cases(root):
    cases = []
    for rel_dir, kind, files_base in CORPORA:
        if not os.path.isdir(os.path.join(root, rel_dir)):
            continue
        if kind == "dir":
            for name in sorted(os.listdir(os.path.join(root, rel_dir))):
                if name.endswith(".mortise"):
                    cases.append(os.path.normpath(os.path.join(rel_dir, name)))
        else:
            cases.extend(expand_group(root, rel_dir, files_base))
    return cases


def case_key(rel):
    """基准文件名：相对路径，越出 compiler/ 的 .. 段换成 up/"""
    p = os.path.normpath(rel).replace(os.sep, "/")
    while p.startswith("../"):
        p = "up/" + p[3:]
    return p.lstrip("/")


def baseline_paths(base_dir, rel):
    stem = os.path.join(base_dir, case_key(rel))
    return stem + ".out", stem + ".err", stem + ".rc"


def run(exe, argv, root):
    """跑一次 exe（cwd = compiler/）；argv 已含输入路径"""
    try:
        p = subprocess.run(
            [exe] + argv,
            cwd=root,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=60,
        )
        return p.stdout, p.stderr, p.returncode
    except OSError:
        return None
    except subprocess.TimeoutExpired:
        return b"", b"timeout\n", -1


def record(args, root, cases):
    out_dir = os.path.abspath(args.baseline) if os.path.isabs(args.baseline) else os.path.join(root, args.baseline)

    def one(rel):
        if case_key(rel) in SKIP:
            return ("skip", rel)
        res = run(args.oracle, ["--tokens-json", rel], root)
        if res is None:
            return ("missing", rel)
        out, err, rc = res
        op, ep, rp = baseline_paths(out_dir, rel)
        os.makedirs(os.path.dirname(op), exist_ok=True)
        with open(op, "wb") as f:
            f.write(out)
        with open(ep, "wb") as f:
            f.write(err)
        with open(rp, "w", encoding="ascii") as f:
            f.write("%d\n" % rc)
        if args.twice:
            again = run(args.oracle, ["--tokens-json", rel], root)
            if again is None or again[0] != out or again[1] != err or again[2] != rc:
                return ("nondet", rel)
        return ("ok", rel)

    counts = {"ok": 0, "skip": 0, "missing": 0, "nondet": 0}
    bad = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
        for status, rel in ex.map(one, cases):
            counts[status] += 1
            if status in ("missing", "nondet"):
                bad.append((status, rel))

    print("oracle %s" % args.oracle)
    print("基准目录 %s" % args.baseline)
    print("对照项 %d" % len(cases))
    print("记录 %d  跳过 %d" % (counts["ok"], counts["skip"]))
    for status, rel in bad:
        print("失败 %s %s" % ("oracle 不可执行" if status == "missing" else "输出不确定", rel))
    for rel, reason in sorted(SKIP.items()):
        print("跳过 %s  原因 %s" % (rel, reason))
    if counts["missing"] or counts["nondet"]:
        return 1
    if counts["ok"] == 0:
        sys.stderr.write("错误：基准：无对照项\n")
        return 1
    return 0


def snippet(buf, offset, before=48, after=64):
    lo = max(0, offset - before)
    hi = min(len(buf), offset + after)
    text = []
    for b in buf[lo:hi]:
        if b == 0x0A:
            text.append("\\n")
        elif b == 0x09:
            text.append("\\t")
        elif 0x20 <= b < 0x7F:
            text.append(chr(b))
        else:
            text.append("\\x%02x" % b)
    return "".join(text)


def first_diff(expected, actual):
    n = min(len(expected), len(actual))
    for i in range(n):
        if expected[i] != actual[i]:
            return i
    if len(expected) != len(actual):
        return n
    return -1


def describe(rel, stream, expected, actual, verbose):
    head = "差异  %s  [%s]" % (rel, STREAM_NAME[stream])
    if stream == "rc":
        return "%s\n  期望 %s\n  实际 %s" % (head, expected, actual)
    off = first_diff(expected, actual)
    lines = [
        head,
        "  偏移 %d" % off,
        "  期望 %s" % snippet(expected, off),
        "  实际 %s" % snippet(actual, off),
        "  长度 期望 %d  实际 %d" % (len(expected), len(actual)),
    ]
    if verbose:
        lines.append("  期望尾部 %s" % snippet(expected, max(0, len(expected) - 48), 0, 48))
        lines.append("  实际尾部 %s" % snippet(actual, max(0, len(actual) - 48), 0, 48))
    return "\n".join(lines)


def check(args, root, cases):
    base_dir = os.path.abspath(args.baseline) if os.path.isabs(args.baseline) else os.path.join(root, args.baseline)
    impl = args.impl if args.impl else args.oracle

    def one(rel):
        key = case_key(rel)
        if key in SKIP:
            return ("skip", rel, None)
        op, ep, rp = baseline_paths(base_dir, rel)
        live = False
        if os.path.exists(op):
            with open(op, "rb") as f:
                want_out = f.read()
            with open(ep, "rb") as f:
                want_err = f.read()
            with open(rp, "r", encoding="ascii") as f:
                want_rc = int(f.read().strip() or "0")
        else:
            # 缺基准时现场跑 oracle，与 --record 的对照项同口径
            got = run(args.oracle, ["--tokens-json", rel], root)
            if got is None:
                return ("nooracle", rel, None)
            want_out, want_err, want_rc = got
            live = True
        res = run(impl, [rel] if args.impl else ["--tokens-json", rel], root)
        if res is None:
            return ("noimpl", rel, None)
        got_out, got_err, got_rc = res
        if got_out != want_out:
            return ("fail", rel, ("out", want_out, got_out))
        if got_err != want_err:
            return ("fail", rel, ("err", want_err, got_err))
        if got_rc != want_rc:
            return ("fail", rel, ("rc", want_rc, got_rc))
        return ("oklive" if live else "ok", rel, None)

    counts = {"ok": 0, "oklive": 0, "fail": 0, "skip": 0, "noimpl": 0, "nooracle": 0}
    fails = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
        for status, rel, detail in ex.map(one, cases):
            counts[status] += 1
            if status == "fail":
                fails.append((rel, detail))

    print("实现 %s" % impl)
    print("基准目录 %s" % args.baseline)
    print("对照项 %d  通过 %d  差异 %d  跳过 %d"
          % (len(cases), counts["ok"] + counts["oklive"], counts["fail"], counts["skip"]))
    if counts["oklive"]:
        print("现场 oracle %d（该 case 无基准）" % counts["oklive"])
    if counts["noimpl"]:
        print("实现不可执行 %d  %s" % (counts["noimpl"], impl))
    if counts["nooracle"]:
        print("oracle 不可执行 %d  %s" % (counts["nooracle"], args.oracle))
    for rel, reason in sorted(SKIP.items()):
        print("跳过 %s  原因 %s" % (rel, reason))
    shown = 0
    for rel, detail in fails:
        if shown >= args.max_report:
            print("其余差异 %d 项" % (len(fails) - shown))
            break
        print(describe(rel, detail[0], detail[1], detail[2], args.verbose))
        shown += 1
    if counts["fail"] or counts["noimpl"] or counts["nooracle"]:
        return 1
    if counts["ok"] + counts["oklive"] == 0:
        sys.stderr.write("错误：对照项：0\n")
        return 1
    return 0


def main(argv):
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("--record", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl", default="")
    ap.add_argument("--oracle", default="build/mortisec")
    ap.add_argument("--baseline", default="build/selfhost-tokens")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--filter", default="")
    ap.add_argument("--max-report", type=int, default=5)
    ap.add_argument("--twice", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("-h", "--help", action="store_true")
    try:
        args, extra = ap.parse_known_args(argv)
    except SystemExit:
        return 2
    if extra:
        return usage_error("未知参数 %s" % " ".join(extra))

    if args.help:
        sys.stdout.write(__doc__)
        return 0
    if args.record == args.check:
        return usage_error("--record 与 --check 二选一")
    if args.jobs < 1:
        return usage_error("--jobs 需 >= 1")

    root = compiler_root()
    cases = collect_cases(root)
    if args.filter:
        rx = re.compile(args.filter)
        cases = [c for c in cases if rx.search(c)]
    if not cases:
        return usage_error("对照项：0（--filter 无命中或语料缺失）")

    if args.record:
        return record(args, root, cases)
    return check(args, root, cases)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
