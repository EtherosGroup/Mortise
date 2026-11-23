#!/usr/bin/env python3
"""内置汇编器与 GNU as 的**编码一致性**回归（每轮 `make test` 跑）

`check-asm-parity.py` 只比较「两边是否接受」；本脚本进一步比较**编码**：同一段汇编由
内置汇编器（`tests/elf_asm_harness.c` + `src/elf.c`）与 GNU as（`gcc -c`）各自产出后，
用 `objdump -d` 反汇编、归一化地址/字节码/重定位注释，逐条比较助记符与操作数

历史背景：`cmp byte ptr [mem], imm8` 曾被编成 `cmp dword ptr`（0x83 而非 0x80），
只有「跑起来行为不对」才会发现（sys::getenv 的 '=' 判断）。这里的用例表
（tests/asm/encoding_cases.txt）用于把这类位宽/立即数形式组合固化成常驻回归
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HARNESS = os.path.join(ROOT, "build", "asm", "harness")
WORK = "/tmp/mortise-asm-encoding"
CASES = os.path.join(ROOT, "tests", "asm", "encoding_cases.txt")
PROLOGUE = ("    .intel_syntax noprefix\n    .global _start\n_start:\n"
            # 用例里需要引用的数据符号（rip 相对寻址用）：
            "    .section .bss\n__lk:\n    .zero 8\n"
            "    .section .text\n")
EPILOGUE = "    mov edi, 0\n    mov eax, 60\n    syscall\n"

ADDR_BYTES = re.compile(r"^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2}\s+)+\s*")


def build_harness():
    os.makedirs(os.path.dirname(HARNESS), exist_ok=True)
    cmd = ["gcc", "-std=c11", "-O1", "-Isrc", "tests/elf_asm_harness.c", "src/elf.c", "-o", HARNESS]
    p = subprocess.run(cmd, cwd=ROOT, capture_output=True)
    if p.returncode != 0:
        print("无法构建夹具（gcc/elf.c）：", p.stderr.decode("utf-8", "replace")[:300])
        sys.exit(1)


def disasm(obj):
    p = subprocess.run(["objdump", "-d", "--no-show-raw-insn", "-M", "intel", obj],
                       capture_output=True, text=True)
    if p.returncode != 0:
        return None
    out = []
    for line in p.stdout.splitlines():
        m = ADDR_BYTES.match(line)
        if not m:
            continue
        ins = line[m.end():]
        ins = ins.split("#")[0].strip()
        if ins:
            out.append(ins)
    return out


def one(ins):
    os.makedirs(WORK, exist_ok=True)
    s_path = os.path.join(WORK, "case.s")
    with open(s_path, "w", encoding="utf-8") as fh:
        fh.write(PROLOGUE + "    " + ins + "\n" + EPILOGUE)
    elf = os.path.join(WORK, "case.elf")
    h = subprocess.run([HARNESS, s_path, elf], capture_output=True)
    if h.returncode != 0:
        return ("内置拒绝", h.stderr.decode("utf-8", "replace").strip()[:80])
    g = subprocess.run(["gcc", "-c", s_path, "-o", os.path.join(WORK, "case.o")], capture_output=True)
    if g.returncode != 0:
        return ("GNU as 拒绝", g.stderr.decode("utf-8", "replace").strip()[:80])
    builtin = disasm(elf)
    gnu = disasm(os.path.join(WORK, "case.o"))
    if builtin is None or gnu is None:
        return ("反汇编失败", "")
    if builtin != gnu:
        # 只报第一条差异，便于定位
        n = max(len(builtin), len(gnu))
        for i in range(n):
            a = builtin[i] if i < len(builtin) else "<缺>"
            b = gnu[i] if i < len(gnu) else "<缺>"
            if a != b:
                return ("编码不一致", f"内置: {a}  /  GNU: {b}")
    return None


def main():
    if not os.path.exists(CASES):
        print(f"缺少用例表：{CASES}")
        return 2
    build_harness()
    cases = []
    with open(CASES, encoding="utf-8") as fh:
        for raw in fh:
            line = raw.split("#")[0].strip()
            if not line:
                continue
            known = line.startswith("!")
            cases.append((line[1:].strip() if known else line, known))
    bad = 0
    known_n = 0
    for ins, known in cases:
        r = one(ins)
        if known:
            # 已知分歧：内置必须仍然拒绝（若开始接受且编码一致 ⇒ 实现了，需要删 ! 标记）
            if r and r[0] == "内置拒绝":
                known_n += 1
                continue
            bad += 1
            print(f"FAIL(asm-encoding): 已知分歧 '{ins}' 已变化（{r[0] if r else '编码一致'}），请更新用例表")
            continue
        if r:
            bad += 1
            print(f"FAIL(asm-encoding): {ins} → {r[0]} {r[1]}")
    if bad:
        print(f"FAIL(asm-encoding): {bad}/{len(cases)} 条编码与 GNU as 不一致")
        return 1
    print(f"PASS(asm-encoding): {len(cases) - known_n} 条指令编码与 GNU as 一致"
          + (f"（{known_n} 条已知分歧仍存在）" if known_n else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
