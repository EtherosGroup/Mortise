#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""selfhost-stdlib-warnings.py —— --stdlib / --stdlib-exclude 逐文件与组合对拍

用法:
  cd compiler
  python3 tests/tools/selfhost-stdlib-warnings.py --check --impl build/selfhost-sema
  python3 tests/tools/selfhost-stdlib-warnings.py --check --impl build/selfhost-sema --limit 8
  python3 tests/tools/selfhost-stdlib-warnings.py --check --impl build/selfhost-sema --verbose

选项:
  --check              逐文件 + 组合 + 负例对拍
  --impl PATH          自持语义检查原型可执行文件（--check 必填）
  --compiler PATH      oracle 编译器（默认 build/mortisec）
  --limit N            逐文件用例上限（0 = 全量 65 个 *.mortise）
  --verbose            逐用例打印结果

对照口径:
  oracle = <compiler> <argv>
  impl   = <impl> <argv>
  argv   = --check --warnings --stdlib ../stdlib/mortise --stdlib-exclude <f> <f>
  工作目录 = compiler 目录；对照项 = stdout 字节 + stderr 字节 + 退出码
  逐文件期望 = stdout 'semantic check passed'、stderr 空、退出码 0
  组合 = 整目录 --stdlib、旧根 --stdlib ../stdlib/mortise/lang、realpath 排除、显式输入去重
  目录树 = 点开头项 / 符号链接 / 非 .mortise 名跳过、深度 ≤8、513 文件超限警告
  负例 = --stdlib 缺参 / 不存在目录 / 空目录 / --stdlib-exclude 缺参

退出码:
  0 全部通过
  1 存在差异或期望不符
  2 用法或环境错误
"""

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

COMPILER = Path(__file__).resolve().parents[2]
STDLIB = COMPILER.parent / "stdlib" / "mortise"
STDLIB_ARG = "../stdlib/mortise"
LEGACY_ARG = "../stdlib/mortise/lang"
WORK = COMPILER / "build" / "selfhost-stdlib-warnings"
PASSED = b"semantic check passed\n"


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


def run(exe, argv):
    try:
        p = subprocess.run(
            [str(exe)] + argv,
            cwd=str(COMPILER),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=300,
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
        parts.append("退出码 oracle=%s impl=%s" % (oracle[0], got[0]))
    return "; ".join(parts)


def rel_to_compiler(path):
    return os.path.relpath(str(path), str(COMPILER)).replace(os.sep, "/")


def write_file(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def prepare_tree():
    tree = WORK / "tree"
    write_file(tree / "root.mortise", "package t;\nclass Root {}\n")
    write_file(tree / "sub" / "ok.mortise", "package t;\nclass Sub {}\n")
    write_file(tree / ".hidden" / "bad.mortise", "package t;\nclass BadHidden {\n")
    write_file(tree / ".bad.mortise", "package t;\nclass BadDot {\n")
    deep = tree
    depth = 1
    while depth <= 8:
        deep = deep / ("d%d" % depth)
        depth += 1
    write_file(deep / "deep8.mortise", "package t;\nclass Deep8 {}\n")
    write_file(deep / "d9" / "deep9.mortise", "package t;\nclass Deep9 {\n")
    write_file(tree / "note.txt", "not mortise\n")
    write_file(WORK / "outside_bad.mortise", "package t;\nclass Outside {\n")
    link = tree / "link.mortise"
    link.symlink_to(os.path.join("..", "outside_bad.mortise"))
    return tree


def prepare_overflow():
    out = WORK / "overflow"
    i = 0
    while i < 513:
        write_file(out / ("f%03d.mortise" % i), "package t;\nclass C%03d {}\n" % i)
        i += 1
    return out


def stdlib_files():
    if not STDLIB.is_dir():
        die("标准库目录不存在: " + str(STDLIB))
    files = []
    for p in sorted(STDLIB.rglob("*.mortise")):
        if not p.is_file():
            continue
        # 与 C 版 --stdlib 扫描一致：跳过点开头项（工作区的本地残留文件不计入语料）
        if any(part.startswith(".") for part in p.relative_to(STDLIB).parts):
            continue
        files.append(rel_to_compiler(p))
    return files


def prepare_work():
    shutil.rmtree(str(WORK), ignore_errors=True)
    WORK.mkdir(parents=True, exist_ok=True)
    empty = WORK / "empty"
    empty.mkdir()
    prepare_tree()
    prepare_overflow()
    return empty.relative_to(COMPILER).as_posix()


def file_cases(limit):
    cases = []
    for rel in stdlib_files():
        if limit and len(cases) >= limit:
            break
        cases.append({
            "name": rel,
            "argv": ["--check", "--warnings", "--stdlib", STDLIB_ARG,
                     "--stdlib-exclude", rel, rel],
            "rc": 0,
            "stdout": PASSED,
            "stderr": b"",
        })
    return cases


def combo_cases():
    cases = []
    cases.append({
        "name": "dir",
        "argv": ["--check", "--stdlib", STDLIB_ARG],
        "rc": 0,
        "stdout": PASSED,
        "stderr": b"",
    })
    cases.append({
        "name": "legacy-root",
        "argv": ["--check", "--stdlib", LEGACY_ARG],
        "rc": 0,
        "stdout": PASSED,
        "stderr": ("warning: --stdlib: '%s' is the pre-layering root (only the core layer "
                   "lives there); using the parent '%s' instead\n"
                   % (LEGACY_ARG, STDLIB_ARG)).encode("utf-8"),
    })
    rel = "stdlib/mortise/io/fs.mortise"
    abs_path = str((COMPILER.parent / rel).resolve())
    cases.append({
        "name": "exclude-realpath",
        "argv": ["--check", "--stdlib", STDLIB_ARG,
                 "--stdlib-exclude", abs_path,
                 "../" + rel],
        "rc": 0,
        "stdout": PASSED,
        "stderr": b"",
    })
    cases.append({
        "name": "dedup-input",
        "argv": ["--check", "--stdlib", STDLIB_ARG, "../" + rel],
        "rc": 0,
        "stdout": PASSED,
        "stderr": b"",
    })
    return cases


def structure_cases():
    tree_rel = rel_to_compiler(WORK / "tree")
    return [{
        "name": "tree",
        "argv": ["--check", "--stdlib", tree_rel],
        "rc": 0,
        "stdout": PASSED,
        "stderr": b"",
    }]


def overflow_cases():
    out_rel = rel_to_compiler(WORK / "overflow")
    return [{
        "name": "overflow-513",
        "argv": ["--check", "--stdlib", out_rel],
        "rc": 0,
        "stdout": PASSED,
        "stderr": ("warning: --stdlib: more than 512 *.mortise files under '%s'; "
                   "only the first 512 are used\n" % out_rel).encode("utf-8"),
    }]


def negative_cases(empty_rel):
    missing_rel = (WORK / "no-such-dir").relative_to(COMPILER).as_posix()
    cases = []
    cases.append({
        "name": "stdlib-missing-arg",
        "argv": ["--check", "--stdlib"],
        "rc": 2,
        "stdout": b"",
        "stderr": b"--stdlib requires a directory\n",
    })
    cases.append({
        "name": "stdlib-nonexistent",
        "argv": ["--check", "--stdlib", missing_rel],
        "rc": 2,
        "stdout": b"",
        "stderr": ("error: --stdlib: cannot open directory '%s'\n" % missing_rel).encode("utf-8"),
    })
    cases.append({
        "name": "stdlib-empty",
        "argv": ["--check", "--stdlib", empty_rel],
        "rc": 2,
        "stdout": b"",
        "stderr": ("error: --stdlib: no *.mortise in '%s' (searched subdirectories too)\n"
                   % empty_rel).encode("utf-8"),
    })
    cases.append({
        "name": "exclude-missing-arg",
        "argv": ["--check", "--stdlib-exclude"],
        "rc": 2,
        "stdout": b"",
        "stderr": b"--stdlib-exclude requires a path\n",
    })
    return cases


def run_case(case, oracle, impl, verbose):
    argv = case["argv"]
    exp = (case["rc"], case["stdout"], case["stderr"])
    ora = run(oracle, argv)
    got = run(impl, argv)
    ok = ora == got
    exp_ok = ora == exp
    if verbose or not (ok and exp_ok):
        state = "ok" if ok and exp_ok else "FAIL"
        print("%-40s %s" % (case["name"], state))
        if not ok:
            print("  " + describe_diff(ora, got))
            if ora[0] != "timeout":
                print("  oracle rc=%s stdout=%r stderr=%r" % (ora[0], ora[1], ora[2]))
                print("  impl   rc=%s stdout=%r stderr=%r" % (got[0], got[1], got[2]))
        if not exp_ok:
            print("  期望 rc=%s stdout=%r stderr=%r" % (case["rc"], case["stdout"], case["stderr"]))
            print("  oracle rc=%s stdout=%r stderr=%r" % (ora[0], ora[1], ora[2]))
    return ok and exp_ok


def run_group(label, cases, oracle, impl, verbose):
    passed = 0
    for case in cases:
        if run_case(case, oracle, impl, verbose):
            passed += 1
    print("%s: %d / %d" % (label, passed, len(cases)))
    return passed, len(cases)


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl")
    ap.add_argument("--compiler", default="build/mortisec")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args(argv)
    if not args.check:
        die("--check 必填")
    if args.limit < 0:
        die("--limit 须为非负整数")
    oracle = resolve_exe(args.compiler, "build/mortisec")
    if oracle is None:
        die("找不到 oracle 编译器: " + (args.compiler or "build/mortisec"))
    if not args.impl:
        die("--impl 必填")
    impl = resolve_exe(args.impl)
    if impl is None:
        die("找不到自持原型: " + args.impl)
    empty_rel = prepare_work()
    total_pass = 0
    total = 0
    for label, cases in (
        ("files", file_cases(args.limit)),
        ("combos", combo_cases()),
        ("structure", structure_cases()),
        ("overflow", overflow_cases()),
        ("negatives", negative_cases(empty_rel)),
    ):
        passed, count = run_group(label, cases, oracle, impl, args.verbose)
        total_pass += passed
        total += count
    print("stdlib-warnings: %d / %d" % (total_pass, total))
    if total_pass != total:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
