#!/usr/bin/env python3
"""--obj / --shared 未定义符号的绑定回归（STB_WEAK 只在声明了 .weak 时出现）

C 版 ELF 写入器曾把补录的未定义外部符号的 weak 字段留在未初始化栈数据里，
导致 --obj/--shared --stdlib 的未定义符号随机带 STB_WEAK；本脚本锁定为全 STB_GLOBAL。
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.path.join(ROOT, "build", "mortisec")
STDLIB = os.path.abspath(os.path.join(ROOT, "..", "stdlib", "mortise"))
SRC = os.path.join(STDLIB, "lang", "math.mortise")


def symbols(obj, dyn):
    args = ["readelf", "-sW"]
    if dyn:
        args.append("--dyn-syms")
    args.append(obj)
    p = subprocess.run(args, capture_output=True, text=True)
    if p.returncode != 0:
        return None
    out = []
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) < 8 or not parts[0].rstrip(":").isdigit():
            continue
        out.append((parts[4], parts[6]))
    return out


def main():
    ok = True
    with tempfile.TemporaryDirectory(prefix="elf-weak-") as td:
        for mode, dyn, target in (("--obj", False, "math.o"), ("--shared", True, "math.so")):
            out = os.path.join(td, target)
            cmd = [BIN, mode, "--stdlib", STDLIB, SRC, "-o", out]
            p = subprocess.run(cmd, capture_output=True, text=True)
            if p.returncode != 0:
                print(f"FAIL(elf-weak): {mode} 编译失败: {p.stderr.strip()[:200]}")
                ok = False
                continue
            syms = symbols(out, dyn)
            if syms is None:
                print(f"FAIL(elf-weak): {mode} 无法读取符号表")
                ok = False
                continue
            und = [b for b, n in syms if n == "UND"]
            weak = [b for b, n in syms if n == "UND" and b == "WEAK"]
            if not und:
                print(f"FAIL(elf-weak): {mode} 未定义符号为空")
                ok = False
            elif weak:
                print(f"FAIL(elf-weak): {mode} 未定义符号带 STB_WEAK: {len(weak)}/{len(und)}")
                ok = False
            else:
                print(f"PASS(elf-weak): {mode} --stdlib 未定义符号全为 STB_GLOBAL（{len(und)} 个）")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())