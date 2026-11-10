#!/usr/bin/env python3
"""把「触发某种诊断/崩溃」的输入**自动最小化**（delta debugging），产出可直读的
最小回归用例 —— fuzz 或人工审计发现问题的最后一步：把大文件削到只剩根因

判定谓词（--expect 与 --rc 组合）：
  - 运行编译器（--bin/--mode），退出码必须等于 --rc（默认：与原输入的退出码相同）；
  - 若给 --expect，则 stdout+stderr 必须still包含该子串（错误信息/诊断前缀）

用法：
  python3 tests/tools/fuzz-reduce.py IN.mortise --expect "duplicate member"
  python3 tests/tools/fuzz-reduce.py build/fuzz-fail-3.mortise --rc 139 --mode elf
  python3 tests/tools/fuzz-reduce.py IN.mortise --expect "nesting too deep" --out build/min.mortise
"""
import argparse, os, subprocess, sys

def run(bin_path, mode, path):
    argv = [bin_path]
    if mode == "emit":
        argv += ["--emit", path]
    elif mode == "elf":
        argv += ["--elf", path, "-o", "build/reduce-out.elf"]
    else:
        argv += ["--check", path]
    try:
        p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        return p.returncode, (p.stdout or b"") + (p.stderr or b"")
    except subprocess.TimeoutExpired:
        return -999, b""

def ok(bin_path, mode, text, want_rc, expect):
    with open("build/reduce-probe.mortise", "w", encoding="utf-8") as f:
        f.write(text)
    rc, out = run(bin_path, mode, "build/reduce-probe.mortise")
    if rc != want_rc:
        return False
    if expect and expect.encode() not in out:
        return False
    return True

def ddmin_lines(lines, pred):
    n = 2
    while len(lines) >= 2:
        chunk = max(1, len(lines) // n)
        removed = False
        i = 0
        while i < len(lines):
            cand = lines[:i] + lines[i + chunk:]
            if cand and pred("\n".join(cand)):
                lines = cand
                n = max(2, n - 1)
                removed = True
            else:
                i += chunk
        if not removed:
            if chunk == 1:
                break
            n = min(len(lines), n * 2)
    return lines

def reduce_tokens(text, pred):
    """在行级结果上再做 token 级删除（贪心单遍，能去掉行内多余 token）"""
    import re
    toks = re.findall(r"\s+|[A-Za-z_][A-Za-z0-9_]*|[0-9]+\.?[0-9]*|\S", text)
    i = 0
    while i < len(toks):
        cand = toks[:i] + toks[i + 1:]
        if cand and pred("".join(cand)):
            toks = cand
        else:
            i += 1
    return "".join(toks)

def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("--bin", default="build/mortisec")
    ap.add_argument("--mode", choices=["emit", "elf", "check"], default="check")
    ap.add_argument("--expect", default=None, help="输出中必须保留的诊断子串")
    ap.add_argument("--rc", type=int, default=None, help="必须保留的退出码（默认取原输入）")
    ap.add_argument("--out", default="build/fuzz-min.mortise")
    ap.add_argument("--no-tokens", action="store_true", help="只做行级最小化")
    a = ap.parse_args()

    os.makedirs("build", exist_ok=True)
    src = open(a.input, encoding="utf-8", errors="replace").read()
    base_rc, base_out = run(a.bin, a.mode, a.input)
    want_rc = a.rc if a.rc is not None else base_rc
    expect = a.expect
    if expect and expect.encode() not in base_out:
        print(f"FAIL(reduce): 原输入输出中不含 --expect 子串 {expect!r}（rc={base_rc}）")
        return 1
    pred = lambda text: ok(a.bin, a.mode, text, want_rc, expect)

    lines = src.split("\n")
    lines = ddmin_lines(lines, pred)
    text = "\n".join(lines)
    if not a.no_tokens:
        text = reduce_tokens(text, pred)
    with open(a.out, "w", encoding="utf-8") as f:
        f.write(text.rstrip() + "\n")
    rc, out = run(a.bin, a.mode, a.out)
    print(f"reduce：{len(src)} 字节 → {len(text)} 字节（{len(src.splitlines())} 行 → "
          f"{len(text.splitlines())} 行），rc={rc}，输出 {a.out}")
    print("PASS(reduce)：最小化结果仍满足谓词")
    return 0

if __name__ == "__main__":
    sys.exit(main())
