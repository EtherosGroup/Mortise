#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""selfhost-static-diff.py —— tests/static 静态方法夹具三方对拍

用法:
  cd compiler
  python3 tests/tools/selfhost-static-diff.py
  python3 tests/tools/selfhost-static-diff.py --only-source --verbose

选项:
  --impl-dir DIR       自持原型目录（默认 build）
  --compiler PATH      oracle 编译器（默认 build/mortisec）
  --only-source        仅跑 *.mortise（45 个源文件）
  --verbose            逐文件打印结果

对照口径:
  语料 = compiler/tests/static 下全部文件（83 个；--only-source 为 45 个 .mortise）
  模式 = --tokens-json / --parse / --symbols-json
  oracle = <compiler> <模式选项> <相对路径>
  自持原型 = <impl-dir>/selfhost-{lexer,parser,symbols} <相对路径>
  对照项 = stdout 字节 + stderr 字节 + 退出码
  tests/static 不加入既有 selfhost-diff / selfhost-parse-diff / selfhost-symbols-diff 语料

退出码:
  0 全部通过
  1 存在差异
  2 用法或环境错误
"""

import argparse
import subprocess
import sys
from pathlib import Path

COMPILER = Path(__file__).resolve().parents[2]
CORPUS = COMPILER / "tests" / "static"

MODES = [
    ("tokens", "--tokens-json", "selfhost-lexer"),
    ("parse", "--parse", "selfhost-parser"),
    ("symbols", "--symbols-json", "selfhost-symbols"),
]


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


def collect(only_source):
    if not CORPUS.is_dir():
        die("语料目录不存在: " + str(CORPUS))
    files = []
    for p in sorted(CORPUS.rglob("*")):
        if not p.is_file():
            continue
        if only_source and p.suffix != ".mortise":
            continue
        files.append(p.relative_to(COMPILER).as_posix())
    return files


def run(exe, argv):
    try:
        p = subprocess.run(
            [str(exe)] + argv,
            cwd=str(COMPILER),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=120,
        )
        return p.returncode, p.stdout, p.stderr
    except FileNotFoundError:
        die("找不到可执行文件: " + str(exe))
    except subprocess.TimeoutExpired:
        return "timeout", b"", "超时".encode("utf-8")


def first_diff(a, b):
    n = min(len(a), len(b))
    i = 0
    while i < n and a[i] == b[i]:
        i += 1
    line = a.count(b"\n", 0, i) + 1
    return i, line


def describe_diff(oracle, got):
    parts = []
    for label, a, b in (("stdout", oracle[1], got[1]), ("stderr", oracle[2], got[2])):
        if a != b:
            off, line = first_diff(a, b)
            parts.append("%s 首个差异 行 %d 偏移 %d" % (label, line, off))
    if oracle[0] != got[0]:
        parts.append("退出码 oracle=%s selfhost=%s" % (oracle[0], got[0]))
    return "; ".join(parts)


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--impl-dir", default="build")
    ap.add_argument("--compiler", default="build/mortisec")
    ap.add_argument("--only-source", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    args, extra = ap.parse_known_args(argv)
    if extra:
        die("未知参数: " + " ".join(extra))

    compiler = resolve_exe(args.compiler)
    if compiler is None:
        die("找不到 oracle 编译器: " + str(args.compiler))
    impl_dir = Path(args.impl_dir)
    if not impl_dir.is_absolute():
        impl_dir = (COMPILER / impl_dir).resolve()
    impls = {}
    for mode, _flag, exe in MODES:
        full = impl_dir / exe
        if not full.is_file():
            die("找不到自持原型: " + str(full))
        impls[mode] = full

    files = collect(args.only_source)
    total = 0
    passed = 0
    diffs = []
    counts = {mode: [0, 0] for mode, _, _ in MODES}
    for rel in files:
        for mode, flag, _exe in MODES:
            total += 1
            counts[mode][1] += 1
            oracle = run(compiler, [flag, rel])
            got = run(impls[mode], [rel])
            if oracle == got:
                passed += 1
                counts[mode][0] += 1
                if args.verbose:
                    print("PASS %s %s" % (mode, rel))
            else:
                diffs.append((mode, rel, describe_diff(oracle, got)))
                print("DIFF %s %s" % (mode, rel))
                if args.verbose:
                    print("    " + diffs[-1][2])

    print("静态夹具对拍: 文件 %d  对照项 %d  通过 %d  差异 %d" % (len(files), total, passed, len(diffs)))
    print("按模式: " + "  ".join("%s %d/%d" % (mode, counts[mode][0], counts[mode][1]) for mode, _, _ in MODES))
    return 0 if not diffs else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
