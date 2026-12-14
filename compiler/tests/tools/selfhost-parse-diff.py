#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""selfhost-parse-diff.py —— --parse 逐字节对拍

用法:
  cd compiler
  python3 tests/tools/selfhost-parse-diff.py --record
  python3 tests/tools/selfhost-parse-diff.py --check --impl build/selfhost-parser

选项:
  --record             录制 oracle 输出到 --outdir
  --check              运行自举解析器并与 oracle 比对
  --impl PATH          自举解析器可执行文件（--check 必填）
  --compiler PATH      oracle 编译器（默认 compiler/build/mortisec）
  --outdir DIR         oracle 输出目录（默认 /tmp/selfhost-parse-oracle）
  --oracle DIR         --check 时改读已录制的输出
  --only GROUPS        逗号分隔的组名 fixtures / examples / codegen
  --limit N            每组最多 N 个文件
  --verbose            逐文件打印结果

对照口径:
  oracle = <compiler> --parse <file>
  对照项 = stdout 字节 + stderr 字节 + 退出码，三项全同才算通过
  语料（顺序同解析器覆盖顺序）:
    fixtures  compiler/tests/fixtures/*.mortise（9 个，含 1 个解析错误夹具）
    examples  examples/*.mortise（11 个）
    codegen   compiler/tests/codegen/*.mortise（454 个）
  跳过清单见 SKIP；当前为空，跳过项在汇总里列出原因
  首个差异按行号与字节偏移报告，附前后三行上下文
  录制模式对每个输入跑两遍 oracle，两遍不一致按环境错误处理

验收:
  cd compiler && ../compiler/build/mortisec --elf --stdlib ../stdlib/mortise selfhost/parser.mortise -o build/selfhost-parser
  python3 tests/tools/selfhost-parse-diff.py --check --impl build/selfhost-parser

退出码:
  0 全部通过
  1 存在差异
  2 用法或环境错误
"""

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

COMPILER = Path(__file__).resolve().parents[2]
REPO = Path(__file__).resolve().parents[3]

GROUPS = [
    ("fixtures", "compiler/tests/fixtures"),
    ("examples", "examples"),
    ("codegen", "compiler/tests/codegen"),
]

# 相对仓库根的输入路径 -> 跳过原因
SKIP = {}


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def resolve_exe(value, default=None):
    raw = value if value else default
    if not raw:
        return None
    q = Path(raw)
    candidates = []
    if q.is_absolute():
        candidates.append(q)
    else:
        candidates.append(Path.cwd() / q)
        candidates.append(COMPILER / q)
    for c in candidates:
        if c.is_file():
            return c.resolve()
    return None


def collect(only, limit):
    names = set(only) if only else {g for g, _ in GROUPS}
    unknown = names - {g for g, _ in GROUPS}
    if unknown:
        die("未知组: " + ", ".join(sorted(unknown)))
    files = []
    for group, rel_dir in GROUPS:
        if group not in names:
            continue
        d = REPO / rel_dir
        if not d.is_dir():
            die("语料目录不存在: " + str(d))
        picked = []
        for p in sorted(d.glob("*.mortise")):
            rel = p.relative_to(REPO).as_posix()
            if rel in SKIP:
                continue
            picked.append(rel)
        if limit and limit > 0:
            picked = picked[:limit]
        files.extend((group, rel) for rel in picked)
    return files


def run(exe, rel, cwd, oracle=True):
    cmd = [str(exe)]
    if oracle:
        cmd.append("--parse")
    cmd.append(rel)
    try:
        p = subprocess.run(
            cmd,
            cwd=str(cwd),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=120,
        )
        return p.returncode, p.stdout, p.stderr
    except FileNotFoundError:
        die("找不到可执行文件: " + str(exe))
    except subprocess.TimeoutExpired:
        return "timeout", b"", "超时".encode("utf-8")


def record_paths(outdir, group, rel):
    stem = Path(rel).name
    base = Path(outdir) / group / stem
    return base.with_suffix(".out"), base.with_suffix(".err"), base.with_suffix(".rc")


def read_recorded(outdir, group, rel):
    out_p, err_p, rc_p = record_paths(outdir, group, rel)
    if not (out_p.is_file() and err_p.is_file() and rc_p.is_file()):
        die("录制文件缺失: " + str(out_p))
    return (
        int(rc_p.read_text().strip()),
        out_p.read_bytes(),
        err_p.read_bytes(),
    )


def write_recorded(outdir, group, rel, rc, out, err):
    out_p, err_p, rc_p = record_paths(outdir, group, rel)
    out_p.parent.mkdir(parents=True, exist_ok=True)
    out_p.write_bytes(out)
    err_p.write_bytes(err)
    rc_p.write_text(str(rc) + "\n")


def first_diff(a, b):
    n = min(len(a), len(b))
    i = 0
    while i < n and a[i] == b[i]:
        i += 1
    line = a.count(b"\n", 0, i) + 1
    return i, line


def decode(data):
    return data.decode("utf-8", "replace")


def context(data, line, radius=2):
    lines = data.split(b"\n")
    lo = max(1, line - radius)
    hi = min(len(lines), line + radius)
    return [(k, decode(lines[k - 1])) for k in range(lo, hi + 1)]


def report_stream(label, oracle, impl):
    if oracle == impl:
        return
    off, line = first_diff(oracle, impl)
    print("  " + label + " 首个差异: 第 " + str(line) + " 行 字节 " + str(off))
    print("  oracle 上下文")
    for k, text in context(oracle, line):
        print("    " + str(k) + ": " + text)
    print("  impl 上下文")
    for k, text in context(impl, line):
        print("    " + str(k) + ": " + text)
    if oracle[:off] == impl and len(oracle) != len(impl):
        print("  oracle 更长: 多出 " + str(len(oracle) - len(impl)) + " 字节")
    elif impl[:off] == oracle and len(oracle) != len(impl):
        print("  impl 更长: 多出 " + str(len(impl) - len(oracle)) + " 字节")


def report_file(group, rel, oracle, impl):
    o_rc, o_out, o_err = oracle
    i_rc, i_out, i_err = impl
    print("差异  " + rel)
    if o_rc != i_rc:
        print("  退出码 oracle=" + str(o_rc) + " impl=" + str(i_rc))
    report_stream("stdout", o_out, i_out)
    report_stream("stderr", o_err, i_err)


def cmd_record(args):
    exe = resolve_exe(args.compiler, "build/mortisec")
    if exe is None:
        die("找不到 oracle 编译器: " + (args.compiler or "build/mortisec"))
    files = collect(args.only, args.limit)
    if not files:
        die("语料为空")
    outdir = Path(args.outdir)
    started = time.time()
    skipped = sorted(SKIP)
    for group, rel in files:
        one = run(exe, rel, REPO, True)
        two = run(exe, rel, REPO, True)
        if one != two:
            print("oracle 输出不确定: " + rel)
            return 2
        write_recorded(outdir, group, rel, one[0], one[1], one[2])
        if args.verbose:
            print("记录  " + rel)
    elapsed = time.time() - started
    print(
        "录制完成: "
        + str(len(files))
        + " 个文件 -> "
        + str(outdir)
        + " 跳过 "
        + str(len(skipped))
        + " 耗时 "
        + f"{elapsed:.2f}"
        + " s"
    )
    for rel in skipped:
        print("  跳过 " + rel + " 原因: " + SKIP[rel])
    return 0


def cmd_check(args):
    if not args.impl:
        die("--check 需要 --impl")
    impl = resolve_exe(args.impl)
    if impl is None:
        die("找不到自举解析器: " + args.impl)
    oracle_exe = None
    oracle_dir = None
    if args.oracle:
        oracle_dir = Path(args.oracle)
        if not oracle_dir.is_dir():
            die("录制的 oracle 目录不存在: " + str(oracle_dir))
    else:
        oracle_exe = resolve_exe(args.compiler, "build/mortisec")
        if oracle_exe is None:
            die("找不到 oracle 编译器: " + (args.compiler or "build/mortisec"))
    files = collect(args.only, args.limit)
    if not files:
        die("语料为空")
    started = time.time()
    passed = 0
    diffs = 0
    for group, rel in files:
        if oracle_dir is not None:
            oracle = read_recorded(oracle_dir, group, rel)
        else:
            oracle = run(oracle_exe, rel, REPO, True)
        got = run(impl, rel, REPO, False)
        if oracle == got:
            passed += 1
            if args.verbose:
                print("通过  " + rel)
        else:
            diffs += 1
            report_file(group, rel, oracle, got)
    elapsed = time.time() - started
    skipped = sorted(SKIP)
    total = passed + diffs
    rate = (passed * 100.0 / total) if total else 0.0
    print(
        "比对结果: 通过 "
        + str(passed)
        + " / "
        + str(total)
        + " 差异 "
        + str(diffs)
        + " 跳过 "
        + str(len(skipped))
        + " 匹配率 "
        + f"{rate:.1f}"
        + "% 耗时 "
        + f"{elapsed:.2f}"
        + " s"
    )
    for rel in skipped:
        print("  跳过 " + rel + " 原因: " + SKIP[rel])
    return 0 if diffs == 0 else 1


def main(argv):
    parser = argparse.ArgumentParser(add_help=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--record", action="store_true")
    mode.add_argument("--check", action="store_true")
    parser.add_argument("--impl", default=None)
    parser.add_argument("--compiler", default=None)
    parser.add_argument("--outdir", default="/tmp/selfhost-parse-oracle")
    parser.add_argument("--oracle", default=None)
    parser.add_argument("--only", default=None)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args(argv)
    if args.only:
        args.only = [s.strip() for s in args.only.split(",") if s.strip()]
    if args.record:
        return cmd_record(args)
    return cmd_check(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
