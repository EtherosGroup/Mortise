#!/usr/bin/env python3
"""内置汇编器与 GNU as 的**判定一致性**回归（每轮 `make test` 跑）

背景： 的另一面 —— 内置汇编器曾经更宽松（重复符号、imm32/disp32 越界静默截断）
甚至更糟（64 位立即数被 strtoll 饱和 → 编出错值）。逐个修完之后，这里把判据固化成常驻用例：
同一段汇编，内置汇编器与 GNU as 必须给出**同一判定**（都接受或都拒绝）

用例文件 tests/asm/parity_cases.txt：
  普通行         两边判定必须一致
  `!` 前缀行     已知且已解释的分歧 —— 断言它**仍然存在**（若哪天实现了，这里会红，提醒更新说明）
  # 开头         注释

退出码：0 全部一致；1 有未解释的分歧
"""
import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HARNESS = os.path.join(ROOT, "build", "asm", "harness")   # 可被 --harness 覆盖（如 ASan 版本）
WORK = "/tmp/mortise-asm-parity"
CASES = os.path.join(ROOT, "tests", "asm", "parity_cases.txt")

PROLOGUE = "    .intel_syntax noprefix\n    .global _start\n_start:\n"
EPILOGUE = "    mov edi, 0\n    mov eax, 60\n    syscall\n"


def build_harness(target, asan):
    os.makedirs(os.path.dirname(target), exist_ok=True)
    cmd = ["gcc", "-std=c11", "-O1"] + (["-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"] if asan else []) + \
          ["-Isrc", "tests/elf_asm_harness.c", "src/elf.c", "-o", target]
    p = subprocess.run(cmd, cwd=ROOT, capture_output=True)
    if p.returncode != 0:
        print("无法构建夹具（gcc/elf.c）：", p.stderr.decode("utf-8", "replace")[:200])
        sys.exit(1)


def cases():
    with open(CASES, encoding="utf-8") as fh:
        for raw in fh:
            line = raw.split("#")[0].strip()
            if not line:
                continue
            known = line.startswith("!")
            yield (line[1:].strip() if known else line), known


def one(ins, harness, asan):
    """返回 (内置接受?, gcc 接受?, 内置报错文本, sanitizer 报告?)"""
    os.makedirs(WORK, exist_ok=True)
    s_path = os.path.join(WORK, "case.s")
    with open(s_path, "w", encoding="utf-8") as fh:
        fh.write(PROLOGUE + "    " + ins + "\n" + EPILOGUE)
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=0", UBSAN_OPTIONS="halt_on_error=0")
    h = subprocess.run([harness, s_path, os.path.join(WORK, "case.elf")], capture_output=True, env=env)
    g = subprocess.run(["gcc", "-c", s_path, "-o", os.path.join(WORK, "case.o")], capture_output=True)
    err = h.stderr.decode("utf-8", "replace")
    return (h.returncode == 0, g.returncode == 0, err.strip()[:70], "AddressSanitizer" in err or "runtime error" in err)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--harness", default=HARNESS,
                    help="汇编器夹具路径（用 ASan 版本时 sanitizer 报告直接算失败）")
    ap.add_argument("--asan", action="store_true", help="用 ASan+UBSan 重新构建夹具后再跑")
    args = ap.parse_args()
    target = args.harness
    if args.asan:
        build_harness(target, True)
    if not os.path.exists(target):
        build_harness(target, False)
    if not os.path.exists(CASES):
        print("缺用例文件", CASES)
        return 1
    total = diverged = unexplained = 0
    for ins, known in cases():
        total += 1
        ok_b, ok_g, err_b, san = one(ins, target, args.asan)
        if san:
            print("★sanitizer 报告（%s）：%s" % (os.path.basename(target), ins))
            print("   ", err_b)
            unexplained += 1
            continue
        if ok_b == ok_g:
            if known:
                print("已知分歧已不复存在：", ins)
                unexplained += 1
            continue
        diverged += 1
        side = "内置放行 / gcc 拒绝" if ok_b else "内置拒绝 / gcc 放行"
        if known:
            print("已知分歧（符合预期）：%-42s %s" % (ins, side))
        else:
            print("★未解释分歧：%-44s %s   %s" % (ins, side, err_b))
            unexplained += 1
    print("判定一致性：%d 条用例，分歧 %d 条（其中未解释 %d 条）" % (total, diverged, unexplained))
    return 1 if unexplained else 0


if __name__ == "__main__":
    sys.exit(main())
