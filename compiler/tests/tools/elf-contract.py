#!/usr/bin/env python3
"""产物契约检查：ELF 形态、PE32+ 形态与目标平台取值

检查项：
  1 --elf：ET_EXEC、e_entry 指向 _start、两个 PT_LOAD、首个 PT_LOAD 虚拟地址 0x400000
  2 --obj：ET_REL、含 .rela.text 与 .mortise
  3 --target windows --elf：PE32+、machine 0x8664、subsystem 3、入口在 .text、
    .idata 导入 KERNEL32 的 12 个函数（退出/控制台/堆/时钟/进程标识/命令行与环境块）
  4 --target windows 的 --obj/--shared/--emit：明确拒绝并退出码 2
  5 --target windows 的分析模式（--check）：照常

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
WIN_SRC = os.path.join(COMPILER, "tests", "contract", "win_min.mortise")

PT_LOAD = 1
PE_MACHINE_AMD64 = 0x8664
PE_SUBSYSTEM_CONSOLE = 3
PE32P_MAGIC = 0x20B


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


def pe_header(path):
    """解析 PE32+ 头与节表；返回 None 表示不是 PE"""
    with open(path, "rb") as fh:
        data = fh.read()
    if len(data) < 0x40 or data[:2] != b"MZ":
        return None
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        return None
    coff = e_lfanew + 4
    machine, nsec, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, coff)
    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    entry = struct.unpack_from("<I", data, opt + 16)[0]
    image_base = struct.unpack_from("<Q", data, opt + 24)[0]
    size_image = struct.unpack_from("<I", data, opt + 56)[0]
    size_headers = struct.unpack_from("<I", data, opt + 60)[0]
    subsystem = struct.unpack_from("<H", data, opt + 68)[0]
    nrva = struct.unpack_from("<I", data, opt + 108)[0]
    dirs = []
    for i in range(min(nrva, 16)):
        rva, size = struct.unpack_from("<II", data, opt + 112 + i * 8)
        dirs.append((rva, size))
    secs = []
    sh = opt + opt_size
    for i in range(nsec):
        p = sh + i * 40
        name = data[p:p + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, rva, raw_size, raw_off = struct.unpack_from("<IIII", data, p + 8)
        chars = struct.unpack_from("<I", data, p + 36)[0]
        secs.append({"name": name, "vsize": vsize, "rva": rva,
                     "raw_size": raw_size, "raw_off": raw_off, "chars": chars})
    return {"machine": machine, "opt_size": opt_size, "magic": magic, "entry": entry,
            "image_base": image_base, "size_image": size_image, "size_headers": size_headers,
            "subsystem": subsystem, "dirs": dirs, "secs": secs, "data": data}


def pe_rva_to_off(pe, rva):
    for s in pe["secs"]:
        span = max(s["vsize"], s["raw_size"])
        if s["rva"] <= rva < s["rva"] + span:
            return s["raw_off"] + (rva - s["rva"])
    return None


def pe_imports(pe):
    """读导入表：返回 (DLL 名, [函数名...])；结构不符返回 None"""
    if len(pe["dirs"]) <= 1 or pe["dirs"][1][0] == 0:
        return None
    off = pe_rva_to_off(pe, pe["dirs"][1][0])
    if off is None:
        return None
    data = pe["data"]
    ilt_rva, _, _, name_rva, _ = struct.unpack_from("<IIIII", data, off)
    if ilt_rva == 0 or name_rva == 0:
        return None
    name_off = pe_rva_to_off(pe, name_rva)
    if name_off is None:
        return None
    dll = data[name_off:data.index(b"\0", name_off)].decode("ascii", "replace")
    names = []
    ilt_off = pe_rva_to_off(pe, ilt_rva)
    if ilt_off is None:
        return None
    while True:
        ent = struct.unpack_from("<Q", data, ilt_off)[0]
        if ent == 0:
            break
        if ent & 0x8000000000000000:
            names.append(f"#{ent & 0xffff}")
        else:
            hoff = pe_rva_to_off(pe, ent & 0x7fffffff)
            if hoff is None:
                return None
            names.append(data[hoff + 2:data.index(b"\0", hoff + 2)].decode("ascii", "replace"))
        ilt_off += 8
    return dll, names


def run(bin_path, args):
    return subprocess.run([bin_path] + args, capture_output=True, text=True)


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
    if not os.path.isfile(SRC) or not os.path.isfile(WIN_SRC):
        print(f"错误：夹具缺失：{SRC} / {WIN_SRC}")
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

        # ---- PE32+ 可执行（--target windows --elf，docs/14 P2）----
        exe = os.path.join(tmp, "win.exe")
        res = run(ns.bin, ["--elf", "--target", "windows", WIN_SRC, "-o", exe])
        check("--target windows --elf 编译成功", res.returncode == 0, res.stderr.strip())
        if os.path.isfile(exe):
            pe = pe_header(exe)
            check("PE 签名（MZ + PE\\0\\0）", pe is not None)
            if pe:
                check("machine 0x8664（x64）", pe["machine"] == PE_MACHINE_AMD64,
                      f"machine={pe['machine']:#x}")
                check("PE32+ magic 0x20b", pe["magic"] == PE32P_MAGIC, f"magic={pe['magic']:#x}")
                check("subsystem 3（console）", pe["subsystem"] == PE_SUBSYSTEM_CONSOLE,
                      f"subsystem={pe['subsystem']}")
                secs = pe["secs"]
                names = [s["name"] for s in secs]
                check(".text 与 .idata 节存在", ".text" in names and ".idata" in names, f"secs={names}")
                text = next((s for s in secs if s["name"] == ".text"), None)
                check("入口点落在 .text 内",
                      text is not None and text["rva"] <= pe["entry"] < text["rva"] + max(text["vsize"], 1),
                      f"entry={pe['entry']:#x}")
                check("SizeOfImage 按 0x1000 对齐",
                      pe["size_image"] % 0x1000 == 0 and pe["size_image"] > pe["entry"],
                      f"size_image={pe['size_image']:#x}")
                check("SizeOfHeaders 按 0x200 对齐", pe["size_headers"] % 0x200 == 0,
                      f"size_headers={pe['size_headers']:#x}")
                check("各节按 RVA 递增", all(secs[i]["rva"] < secs[i + 1]["rva"] for i in range(len(secs) - 1)))
                check("节文件偏移与大小不越界",
                      all(s["raw_size"] == 0 or s["raw_off"] + s["raw_size"] <= len(pe["data"])
                          for s in secs))
                imp = pe_imports(pe)
                check("导入表可解析", imp is not None)
                if imp:
                    dll, funcs = imp
                    check("导入 DLL 为 KERNEL32.dll", dll.upper() == "KERNEL32.DLL", f"dll={dll}")
                    want_imports = {
                        "ExitProcess", "GetStdHandle", "WriteFile", "VirtualAlloc",
                        "GetSystemTimePreciseAsFileTime", "QueryPerformanceCounter",
                        "QueryPerformanceFrequency", "Sleep", "GetCurrentProcessId",
                        "GetCommandLineW", "GetEnvironmentStringsW", "FreeEnvironmentStringsW",
                    }
                    check("导入 P2/P3 的 12 个 KERNEL32 函数",
                          want_imports <= set(funcs), f"funcs={funcs}")
                check("IAT 目录非空", len(pe["dirs"]) > 12 and pe["dirs"][12][0] != 0,
                      f"iat={pe['dirs'][12] if len(pe['dirs']) > 12 else None}")

        # ---- 其余产物模式仍拒绝 ----
        for mode in ("--obj", "--shared", "--emit"):
            res = run(ns.bin, [mode, "--target", "windows", WIN_SRC, "-o", os.path.join(tmp, "w.out")])
            check(f"--target windows {mode} 明确拒绝",
                  res.returncode == 2 and "only --elf is supported" in res.stderr,
                  res.stderr.strip())

        res = run(ns.bin, ["--check", "--target", "windows", WIN_SRC])
        check("--target windows --check 照常", res.returncode == 0, res.stderr.strip())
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
