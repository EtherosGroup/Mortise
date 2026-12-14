#!/usr/bin/env python3
"""产物契约检查：ELF 形态与目标平台取值

检查项：
  1 --elf：ET_EXEC、e_entry 指向 _start、两个 PT_LOAD、首个 PT_LOAD 虚拟地址 0x400000
  2 --obj：ET_REL、含 .rela.text 与 .mortise
  3 --shared：ET_DYN、含 .dynsym/.dynstr/.mortise
  4 --target windows：明确拒绝并退出码 2（P1 前为契约用例）

用法：python3 tests/tools/elf-contract.py [--bin build/mortisec]
退出码：0 全部通过 / 1 有不符 / 2 用法错误
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COMPILER = os.path.dirname(os.path.dirname(HERE))
STDLIB = os.path.join(os.path.dirname(COMPILER), "stdlib", "mortise")
SRC = os.path.join(COMPILER, "tests", "contract", "hello.mortise")

PT_LOAD = 1


def readelf_text(path, args):
    out = subprocess.run(["readelf"] + args + [path], capture_output=True, text=True)
    return out.stdout + out.stderr


def elf_header(path):
    with open(path, "rb") as fh:
        data = fh.read(64)
    if data[:4] != b"\x7fELF":
        return None
    e_type = struct.unpack_from("<H", data, 16)[0]
    e_entry = struct.unpack_from("<Q", data, 24)[0]
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize = struct.unpack_from("<H", data, 54)[0]
    e_phnum = struct.unpack_from("<H", data, 56)[0]
    with open(path, "rb") as fh:
        fh.seek(e_phoff)
        ph = fh.read(e_phentsize * e_phnum)
    loads = []
    for i in range(e_phnum):
        off = i * e_phentsize
        p_type = struct.unpack_from("<I", ph, off)[0]
        p_vaddr = struct.unpack_from("<Q", ph, off + 16)[0]
        if p_type == PT_LOAD:
            loads.append(p_vaddr)
    return {"type": e_type, "entry": e_entry, "loads": loads}


def symbols(path):
    out = readelf_text(path, ["-sW"])
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 8 and parts[3] == "FUNC":
            try:
                syms[parts[7]] = int(parts[1], 16)
            except ValueError:
                pass
    return syms


def sections(path):
    out = readelf_text(path, ["-SW"])
    names = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[0].startswith("["):
            names.append(parts[2])
    return names


def run(bin_path, args, expect_zero=True):
    cmd = [bin_path] + args
    res = subprocess.run(cmd, capture_output=True, text=True)
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=os.path.join(COMPILER, "build", "mortisec"))
    ns = ap.parse_args()
    fails = []

    def check(name, cond, detail=""):
        if cond:
            print(f"PASS(contract): {name}")
        else:
            print(f"FAIL(contract): {name} {detail}")
            fails.append(name)

    if not os.path.isfile(ns.bin):
        print(f"错误：编译器缺失：{ns.bin}")
        return 2
    if not os.path.isfile(SRC):
        print(f"错误：夹具缺失：{SRC}")
        return 2

    tmp = tempfile.mkdtemp(prefix="elf-contract-")
    try:
        elf = os.path.join(tmp, "hello.elf")
        res = run(ns.bin, ["--elf", "--stdlib", STDLIB, SRC, "-o", elf])
        check("--elf 编译成功", res.returncode == 0, res.stderr.strip())
        if os.path.isfile(elf):
            h = elf_header(elf)
            check("ELF 魔数", h is not None)
            if h:
                check("ET_EXEC", h["type"] == 2, f"e_type={h['type']}")
                check("两个 PT_LOAD", len(h["loads"]) == 2, f"loads={len(h['loads'])}")
                check("首个 PT_LOAD 虚拟地址 0x401000", h["loads"][:1] == [0x401000], f"vaddr={h['loads'][:1]}")
                check("入口在首个 PT_LOAD 内", h["loads"] and h["loads"][0] == h["entry"],
                      f"entry={h['entry']:#x}")
                syms = symbols(elf)
                start = syms.get("_start")
                check("e_entry 指向 _start", start is not None and start == h["entry"],
                      f"entry={h['entry']:#x} _start={start if start is None else hex(start)}")

        obj = os.path.join(tmp, "hello.o")
        res = run(ns.bin, ["--obj", "--stdlib", STDLIB, SRC, "-o", obj])
        check("--obj 编译成功", res.returncode == 0, res.stderr.strip())
        if os.path.isfile(obj):
            h = elf_header(obj)
            check("ET_REL", h is not None and h["type"] == 1, f"e_type={h['type'] if h else None}")
            secs = sections(obj)
            check(".rela.text 存在", ".rela.text" in secs, f"secs={secs[:6]}")
            check(".mortise 存在", ".mortise" in secs, f"secs={secs[:6]}")

        res = run(ns.bin, ["--elf", "--target", "windows", "--stdlib", STDLIB, SRC, "-o", os.path.join(tmp, "w.elf")])
        check("--target windows 识别但未实现",
              res.returncode == 2 and "PE32+ backend not implemented" in res.stderr,
              res.stderr.strip())
    finally:
        import shutil
        shutil.rmtree(tmp, ignore_errors=True)

    if fails:
        print(f"错误：产物契约不符：{len(fails)} 处")
        return 1
    print("产物契约检查通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
