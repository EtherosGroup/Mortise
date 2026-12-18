#!/usr/bin/env python3
"""内置汇编器与 GNU as 的编码一致性回归（每轮 make test）

同一段汇编两路产出：内置汇编器（tests/elf_asm_harness.c + src/elf.c）与 GNU as（gcc -c）
比较分两层：
  - ET_REL 目标文件：.text 字节（重定位字段按重定位记录窗口掩码后逐字节比较）与
    .text 重定位（偏移、类型、加数）逐条比较 —— 覆盖 --obj 路径与两遍计量的长度
  - ET_EXEC 可执行 ELF：objdump 反汇编的助记符与操作数（归一化地址、字节、rip 位移）与
    GNU 目标文件的反汇编逐条比较 —— 覆盖 --elf 路径的指令形态
用例表 tests/asm/encoding_cases.txt：位宽与立即数形式的组合；'!' 前缀 = 已知分歧
已知分歧：mov [mem], imm64 —— GNU as 合成 movabs+store，内置只接受 imm32（编译器从不生成该形式）
VEX 范围：AVX / AVX2 / FMA3（EVEX / AVX-512 未编码）；立即数 packed 移位的内存源形式 GNU as 选 EVEX，未纳入本对拍
运行期 AVX2 / FMA 断言按 CPU 特性跳过（见 check-asm-func.py / check-inline-asm.py）；本对拍不跳过
退出码：0 一致；1 有未解释差异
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
            # 用例引用的数据符号（rip 相对寻址）
            "    .section .bss\n__lk:\n    .zero 8\n"
            "    .section .text\n")
EPILOGUE = "    mov edi, 0\n    mov eax, 60\n    syscall\n"

ADDR_BYTES = re.compile(r"^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2}\s+)+\s*")
RELOC_LINE = re.compile(r"^([0-9a-fA-F]+)\s+(R_X86_64_\w+)\s+(.*)$")
RELOC_ADDEND = re.compile(r"([+-])0x([0-9a-fA-F]+)$")
RELOC_WIDTH = {
    "R_X86_64_64": 8,
    "R_X86_64_PC32": 4,
    "R_X86_64_PLT32": 4,
    "R_X86_64_32": 4,
    "R_X86_64_32S": 4,
    "R_X86_64_GOTPCREL": 4,
}


def build_harness():
    os.makedirs(os.path.dirname(HARNESS), exist_ok=True)
    cmd = ["gcc", "-std=c11", "-O1", "-Isrc", "tests/elf_asm_harness.c", "src/elf.c", "-o", HARNESS]
    p = subprocess.run(cmd, cwd=ROOT, capture_output=True)
    if p.returncode != 0:
        print("无法构建夹具（gcc/elf.c）：", p.stderr.decode("utf-8", "replace")[:300])
        sys.exit(1)


def section_bytes(obj, sec):
    out = obj + "." + sec.lstrip(".") + ".bin"
    p = subprocess.run(["objcopy", "-O", "binary", "--only-section=" + sec, obj, out],
                       capture_output=True)
    if p.returncode != 0 or not os.path.exists(out):
        return None
    with open(out, "rb") as fh:
        data = fh.read()
    os.unlink(out)
    return data


def relocations(obj):
    """[.text] 段的 (偏移, 类型, 加数)；无该段重定位时为空表"""
    p = subprocess.run(["objdump", "-r", obj], capture_output=True, text=True)
    if p.returncode != 0:
        return None
    out = []
    in_text = False
    for line in p.stdout.splitlines():
        if line.startswith("RELOCATION RECORDS FOR"):
            in_text = "[.text]" in line
            continue
        if not in_text:
            continue
        m = RELOC_LINE.match(line.strip())
        if not m:
            continue
        off = int(m.group(1), 16)
        typ = m.group(2)
        val = m.group(3)
        a = RELOC_ADDEND.search(val)
        addend = 0
        if a:
            addend = int(a.group(2), 16) * (-1 if a.group(1) == "-" else 1)
        out.append((off, typ, addend))
    return sorted(out)


def disasm(obj):
    """归一化反汇编：去掉地址与字节码，rip 位移归一为 rip+?"""
    p = subprocess.run(["objdump", "-d", "-M", "intel", obj], capture_output=True, text=True)
    if p.returncode != 0:
        return None
    out = []
    for line in p.stdout.splitlines():
        m = ADDR_BYTES.match(line)
        if not m:
            continue
        ins = line[m.end():].split("#")[0].strip()
        ins = re.sub(r"rip[+-]0x[0-9a-f]+", "rip+?", ins)
        if ins:
            out.append(ins)
    return out


def compare_bytes(builtin, gnu, rels):
    """比较 .text 字节；重定位字段窗口内的字节依赖 ET_REL 写加数约定，跳过"""
    if len(builtin) != len(gnu):
        return ("编码长度不一致", "内置 %d 字节 / GNU %d 字节" % (len(builtin), len(gnu)))
    masked = bytearray(len(gnu))
    for off, typ, _ in rels:
        w = RELOC_WIDTH.get(typ, 4)
        for k in range(w):
            if off + k < len(masked):
                masked[off + k] = 1
    for i in range(len(gnu)):
        if masked[i]:
            continue
        if builtin[i] != gnu[i]:
            return ("编码不一致", "偏移 0x%x：内置 0x%02x / GNU 0x%02x" %
                    (i, builtin[i], gnu[i]))
    return None


def one(ins):
    os.makedirs(WORK, exist_ok=True)
    s_path = os.path.join(WORK, "case.s")
    with open(s_path, "w", encoding="utf-8") as fh:
        # 用例行放进 #asm 标记区间：replace_hlt 不替换区间内的 hlt，编码与 GNU as 可比
        fh.write(PROLOGUE + "# MORTISE_ASM_BEGIN\n    " + ins + "\n# MORTISE_ASM_END\n" + EPILOGUE)
    elf = os.path.join(WORK, "case.elf")
    obj_b = os.path.join(WORK, "case_b.o")
    obj_g = os.path.join(WORK, "case_g.o")
    h = subprocess.run([HARNESS, s_path, elf], capture_output=True)
    if h.returncode != 0:
        return ("内置拒绝", h.stderr.decode("utf-8", "replace").strip()[:80])
    hb = subprocess.run([HARNESS, "--obj", s_path, obj_b], capture_output=True)
    if hb.returncode != 0:
        return ("内置 --obj 拒绝", hb.stderr.decode("utf-8", "replace").strip()[:80])
    g = subprocess.run(["gcc", "-c", s_path, "-o", obj_g], capture_output=True)
    if g.returncode != 0:
        return ("GNU as 拒绝", g.stderr.decode("utf-8", "replace").strip()[:80])
    # ET_REL：字节与重定位逐条比较
    bt = section_bytes(obj_b, ".text")
    gt = section_bytes(obj_g, ".text")
    if bt is None or gt is None:
        return ("读取 .text 失败", "")
    br = relocations(obj_b)
    gr = relocations(obj_g)
    if br is None or gr is None:
        return ("读取重定位失败", "")
    if br != gr:
        return ("重定位不一致", "内置 %s / GNU %s" % (br, gr))
    r = compare_bytes(bt, gt, gr)
    if r:
        return r
    # ET_EXEC：助记符与操作数（rip 位移已归一）
    builtin = disasm(elf)
    gnu = disasm(obj_g)
    if builtin is None or gnu is None:
        return ("反汇编失败", "")
    if builtin != gnu:
        n = max(len(builtin), len(gnu))
        for i in range(n):
            a = builtin[i] if i < len(builtin) else "<缺>"
            b = gnu[i] if i < len(gnu) else "<缺>"
            if a != b:
                return ("反汇编形态不一致", "内置: %s  /  GNU: %s" % (a, b))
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
            # 已知分歧：内置仍应拒绝；编码一致即已实现，用例表的 ! 标记随同删除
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
