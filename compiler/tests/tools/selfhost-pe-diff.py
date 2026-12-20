#!/usr/bin/env python3
"""阶段 C2 对拍：自持汇编器 / PE32+ 写入（--target windows --elf）

oracle 汇编文本：
    C 版 --target windows 拒绝 --emit，windows 目标汇编文本无 CLI 输出路径
    gdb 断点 mc_pe_assemble 入口抓 asm_src（rdi/rsi），与 stock mortisec 同一份 codegen 输出
    <bin> --elf --target windows [flags] [--stdlib ...] <src> -o <tmp>/oracle.exe
impl：
    build/selfhost-elf --target windows --elf <tmp>/x.s -o <tmp>/impl.exe          文件模式
    build/selfhost-elf --target windows --elf -o <tmp>/impl-stdin.exe               stdin 模式
比较：PE 逐字节；结构解析校验 machine / PE32+ / subsystem / 入口 / 镜像基址 / 节表 /
      KERNEL32 导入表 / IAT；另累计节、导入与节体积统计
语料：compiler/tests/codegen/*.mortise 473（C 正例 472、自定义节负例 1）
      compiler/tests/static/windows/static_win.mortise 1
      --corpus windows 追加 compiler/tests/windows/*.mortise 3（--stdlib ../stdlib/mortise）
      负例（C 在 PE 汇编阶段拒绝）比较 impl 的退出码与诊断文本
依赖：gdb（捕获 windows 汇编文本）；stock mortisec（oracle）

用法：
    python3 tests/tools/selfhost-pe-diff.py --inventory
    python3 tests/tools/selfhost-pe-diff.py --check --impl build/selfhost-elf
    python3 tests/tools/selfhost-pe-diff.py --check --only static_win,ret0 --keep
    python3 tests/tools/selfhost-pe-diff.py --check --corpus windows --jobs 8
    python3 tests/tools/selfhost-pe-diff.py --check --default         默认 GC / 优化 / ICF
    python3 tests/tools/selfhost-pe-diff.py --check --debug           附加 -g

退出码：0 全一致 / 1 有差异 / 2 用法或环境错误
"""

import argparse
import concurrent.futures
import glob
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COMPILER = os.path.abspath(os.path.join(HERE, "..", ".."))
STD_DIR = os.path.abspath(os.path.join(COMPILER, "..", "stdlib", "mortise"))
BIN = os.path.join(COMPILER, "build", "mortisec")
GDB = None
DEFAULT_IMPL = os.path.join(COMPILER, "build", "selfhost-elf")
ACTIVE_FLAGS = ["--no-gc", "--no-opt", "--no-icf"]
CORPORA = ("codegen", "static", "windows")

IMPORT_DLL = "KERNEL32.dll"
IMPORT_NAMES = [
    "ExitProcess",
    "GetStdHandle",
    "WriteFile",
    "VirtualAlloc",
    "GetSystemTimePreciseAsFileTime",
    "QueryPerformanceCounter",
    "QueryPerformanceFrequency",
    "Sleep",
    "GetCurrentProcessId",
    "GetCommandLineW",
    "GetEnvironmentStringsW",
    "FreeEnvironmentStringsW",
]

PE_IMAGE_BASE = 0x140000000
PE_SECTION_ALIGN = 0x1000
PE_FILE_ALIGN = 0x200
PE_HEADERS_SIZE = 0x400
PE_IMPORT_SIZE = 40
PE_IAT_SIZE = (len(IMPORT_NAMES) + 1) * 8

SECTION_NAMES = (".text", ".rdata", ".data", ".bss", ".idata")


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def first_line(stderr):
    text = stderr.decode("utf-8", "replace").strip()
    if not text:
        return ""
    return text.splitlines()[0][:200]


def run_cmd(argv, cwd=COMPILER, stdin_bytes=None, timeout=120):
    try:
        return subprocess.run(
            argv, input=stdin_bytes, capture_output=True, cwd=cwd, timeout=timeout
        )
    except FileNotFoundError:
        die("找不到可执行文件: " + argv[0])
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess(argv, 124, b"", b"timeout")


def impl_path(value):
    raw = value if value else DEFAULT_IMPL
    if os.path.isabs(raw):
        return os.path.abspath(raw)
    for cand in (os.path.abspath(raw), os.path.join(COMPILER, raw)):
        if os.path.exists(cand):
            return cand
    return os.path.abspath(raw)


def all_cases(corpora):
    out = []
    if "codegen" in corpora:
        for p in sorted(glob.glob(os.path.join(COMPILER, "tests", "codegen", "*.mortise"))):
            out.append({
                "name": os.path.basename(p)[: -len(".mortise")],
                "rel": os.path.relpath(p, COMPILER),
                "corpus": "codegen",
                "extra": [],
            })
    if "static" in corpora:
        for p in sorted(glob.glob(os.path.join(COMPILER, "tests", "static", "windows", "*.mortise"))):
            out.append({
                "name": os.path.basename(p)[: -len(".mortise")],
                "rel": os.path.relpath(p, COMPILER),
                "corpus": "static",
                "extra": [],
            })
    if "windows" in corpora:
        for p in sorted(glob.glob(os.path.join(COMPILER, "tests", "windows", "*.mortise"))):
            out.append({
                "name": os.path.basename(p)[: -len(".mortise")],
                "rel": os.path.relpath(p, COMPILER),
                "corpus": "windows",
                "extra": ["--stdlib", STD_DIR],
            })
    return out


def select_cases(args):
    corpora = [c.strip() for c in (args.corpus or "codegen,static").split(",") if c.strip()]
    unknown_c = [c for c in corpora if c not in CORPORA]
    if unknown_c:
        die("未知语料: " + " ".join(unknown_c))
    cases = all_cases(corpora)
    by_name = {}
    for c in cases:
        by_name.setdefault(c["name"], c)
    if args.only:
        want = [x.strip().removesuffix(".mortise") for x in args.only.split(",") if x.strip()]
        unknown = [x for x in want if x not in by_name]
        if unknown:
            die("未知夹具: " + " ".join(unknown))
        selected = [by_name[n] for n in want]
    else:
        selected = cases
    if args.limit:
        selected = selected[: args.limit]
    return corpora, selected


def compiler_argv(case, flags, extra, out_path):
    src = os.path.join(COMPILER, case["rel"])
    return [BIN, "--elf", "--target", "windows"] + list(flags) + list(extra) + [src, "-o", out_path]


def capture(case, flags, tmp):
    """stock 编译 + gdb 断点捕获 windows 目标汇编文本"""
    name = case["name"]
    oracle = os.path.join(tmp, name + ".oracle.exe")
    argv = compiler_argv(case, flags, case["extra"], oracle)
    stock = run_cmd(argv)
    info = {
        "stock_rc": stock.returncode,
        "stock_err": stock.stderr,
        "oracle": oracle,
        "asm": os.path.join(tmp, name + ".s"),
        "gdb_oracle": os.path.join(tmp, name + ".gdb.exe"),
        "gdb_rc": None,
        "gdb_err": b"",
    }
    if stock.returncode != 0 and b"assemble failed:" not in stock.stderr:
        return info
    if not GDB:
        die("找不到 gdb：windows 目标汇编文本无其它捕获路径")
    asm_name = name + ".s"
    gdb_oracle_name = name + ".gdb.exe"
    gargv = compiler_argv(case, flags, case["extra"], gdb_oracle_name)
    gcmd = [
        GDB, "-q", "-batch",
        "-ex", "set pagination off",
        "-ex", "set confirm off",
        "-ex", "break mc_pe_assemble",
        "-ex", "run",
        "-ex", "dump binary memory " + asm_name + " $rdi $rdi+$rsi",
        "-ex", "continue",
        "--args",
    ] + gargv
    g = run_cmd(gcmd, cwd=tmp)
    info["gdb_rc"] = g.returncode
    info["gdb_err"] = g.stderr
    return info


def first_diff(a, b):
    n = min(len(a), len(b))
    i = 0
    while i < n and a[i] == b[i]:
        i += 1
    return i, i < n or len(a) != len(b)


def hex_context(data, off, radius=8):
    lo = max(0, off - radius)
    hi = min(len(data), off + radius)
    return " ".join(f"{x:02x}" for x in data[lo:hi])


def cstr_at(data, off):
    if off is None or off < 0 or off >= len(data):
        return None
    end = data.find(b"\0", off)
    if end < 0:
        return None
    return data[off:end].decode("utf-8", "replace")


def rva_to_off(sections, rva):
    for s in sections:
        if s["vaddr"] <= rva < s["vaddr"] + max(s["vsize"], s["raw_size"]):
            delta = rva - s["vaddr"]
            if delta < s["raw_size"]:
                return s["raw_off"] + delta
            return None
    return None


def parse_pe(data):
    if len(data) < 0x40 or data[:2] != b"MZ":
        return None
    lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if lfanew + 24 > len(data) or data[lfanew : lfanew + 4] != b"PE\0\0":
        return None
    coff = lfanew + 4
    machine, nsec, _ts, _symptr, _nsyms, optsize, coff_chars = struct.unpack_from(
        "<HHIIIHH", data, coff
    )
    opt = coff + 20
    if optsize < 112 or opt + optsize > len(data):
        return None
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic != 0x20B:
        return None
    (
        entry, base_code, image_base, salign, falign,
        _os_major, _os_minor, _img_major, _img_minor, _sub_major, _sub_minor,
        _win32ver, size_image, size_headers, _checksum, subsystem, dll_chars,
        _stack_res, _stack_commit, _heap_res, _heap_commit, _loader_flags, nrva,
    ) = struct.unpack_from("<IIQIIHHHHHHIIIIHHQQQQII", data, opt + 16)
    dirs = []
    for i in range(min(nrva, 16)):
        dirs.append(struct.unpack_from("<II", data, opt + 112 + i * 8))
    sh = opt + optsize
    if nsec == 0 or sh + nsec * 40 > len(data):
        return None
    sections = []
    for i in range(nsec):
        p = sh + i * 40
        nm = data[p : p + 8].split(b"\0", 1)[0].decode("utf-8", "replace")
        vsize, vaddr, raw_size, raw_off, _pr, _pl, _nr, _nl, chars = struct.unpack_from(
            "<IIIIIIHHI", data, p + 8
        )
        if raw_size and raw_off + raw_size > len(data):
            return None
        sections.append({
            "name": nm,
            "vsize": vsize,
            "vaddr": vaddr,
            "raw_size": raw_size,
            "raw_off": raw_off,
            "chars": chars,
        })

    imports = []
    import_dir = dirs[1] if len(dirs) > 1 else (0, 0)
    iat_dir = dirs[12] if len(dirs) > 12 else (0, 0)
    if import_dir[0] and import_dir[1]:
        off = rva_to_off(sections, import_dir[0])
        if off is None:
            return None
        for k in range(64):
            p = off + k * 20
            if p + 20 > len(data):
                return None
            ilt, _ts, _fwd, name_rva, first_thunk = struct.unpack_from("<IIIII", data, p)
            if ilt == 0 and name_rva == 0 and first_thunk == 0:
                break
            dll_off = rva_to_off(sections, name_rva)
            dll = cstr_at(data, dll_off) if dll_off is not None else None
            if dll is None:
                return None
            thunk_rva = ilt if ilt else first_thunk
            funcs = []
            thunk_off = rva_to_off(sections, thunk_rva)
            if thunk_off is None:
                return None
            for j in range(256):
                q = thunk_off + j * 8
                if q + 8 > len(data):
                    return None
                val = struct.unpack_from("<Q", data, q)[0]
                if val == 0:
                    break
                if (val >> 63) & 1:
                    funcs.append("#" + str(val & 0xFFFF))
                    continue
                hn_off = rva_to_off(sections, val & 0x7FFFFFFF)
                if hn_off is None or hn_off + 3 > len(data):
                    return None
                nm_off = hn_off + 2
                fn = cstr_at(data, nm_off)
                if fn is None:
                    return None
                funcs.append(fn)
            else:
                return None
            imports.append({
                "dll": dll,
                "functions": funcs,
                "ilt_rva": ilt,
                "iat_rva": first_thunk,
                "name_rva": name_rva,
            })
        if not imports:
            return None

    return {
        "machine": machine,
        "nsec": nsec,
        "opt_magic": magic,
        "coff_chars": coff_chars,
        "entry": entry,
        "base_code": base_code,
        "image_base": image_base,
        "section_align": salign,
        "file_align": falign,
        "size_image": size_image,
        "size_headers": size_headers,
        "subsystem": subsystem,
        "dll_chars": dll_chars,
        "dirs": dirs,
        "sections": sections,
        "imports": imports,
        "import_dir": import_dir,
        "iat_dir": iat_dir,
    }


def check_structure(p):
    if p is None:
        return "PE 解析失败"
    if p["machine"] != 0x8664:
        return "machine 非 AMD64"
    if p["opt_magic"] != 0x20B:
        return "可选头非 PE32+"
    if p["subsystem"] != 3:
        return "subsystem 非 Windows CUI"
    if p["dll_chars"] != 0x0100:
        return "DllCharacteristics 非 NX_COMPAT"
    if p["coff_chars"] != 0x0022:
        return "COFF characteristics 非 EXECUTABLE_IMAGE|LARGE_ADDRESS_AWARE"
    if p["image_base"] != PE_IMAGE_BASE:
        return "ImageBase 非 0x140000000"
    if p["section_align"] != PE_SECTION_ALIGN or p["file_align"] != PE_FILE_ALIGN:
        return "节 / 文件对齐非 0x1000 / 0x200"
    if p["size_headers"] != PE_HEADERS_SIZE:
        return "SizeOfHeaders 非 0x400"
    names = [s["name"] for s in p["sections"]]
    if ".text" not in names or ".idata" not in names:
        return "缺少 .text 或 .idata"
    if names[-1] != ".idata":
        return ".idata 不在末节"
    expect_order = [n for n in SECTION_NAMES if n in names]
    if names != expect_order:
        return "节顺序或节名不符: " + " ".join(names)
    for s in p["sections"]:
        if s["vsize"] == 0:
            return "空节 " + s["name"]
        if s["vaddr"] % PE_SECTION_ALIGN:
            return "节 RVA 未对齐 " + s["name"]
        if s["name"] == ".bss":
            if s["raw_size"] != 0 or s["raw_off"] != 0:
                return ".bss 含文件字节"
        else:
            if s["raw_size"] != ((s["vsize"] + PE_FILE_ALIGN - 1) & ~(PE_FILE_ALIGN - 1)):
                return "节 raw size 未按 0x200 对齐 " + s["name"]
            if s["raw_off"] % PE_FILE_ALIGN:
                return "节 raw offset 未对齐 " + s["name"]
    last = p["sections"][-1]
    if p["size_image"] != ((last["vaddr"] + last["vsize"] + PE_SECTION_ALIGN - 1) & ~(PE_SECTION_ALIGN - 1)):
        return "SizeOfImage 与末节不符"
    text = next(s for s in p["sections"] if s["name"] == ".text")
    if not (text["vaddr"] <= p["entry"] < text["vaddr"] + text["vsize"]):
        return "入口不在 .text"
    if p["base_code"] != text["vaddr"]:
        return "BaseOfCode 非 .text RVA"
    if len(p["imports"]) != 1:
        return "导入表描述符数非 1"
    imp = p["imports"][0]
    if imp["dll"] != IMPORT_DLL:
        return "导入 DLL 非 KERNEL32.dll"
    if imp["functions"] != IMPORT_NAMES:
        return "导入函数表不符: " + " ".join(imp["functions"])
    idata = next(s for s in p["sections"] if s["name"] == ".idata")
    if p["import_dir"] != (idata["vaddr"], PE_IMPORT_SIZE):
        return "导入目录项不符"
    if p["iat_dir"] != (imp["iat_rva"], PE_IAT_SIZE):
        return "IAT 目录项不符"
    if len(p["dirs"]) < 13 or p["dirs"][5] != (0, 0):
        return "存在 .reloc 目录或目录项不足"
    return ""


def pe_stats(p, data_len):
    sec_count = {}
    sec_vsize = {}
    for s in p["sections"]:
        sec_count[s["name"]] = sec_count.get(s["name"], 0) + 1
        sec_vsize[s["name"]] = sec_vsize.get(s["name"], 0) + s["vsize"]
    funcs = {}
    dlls = {}
    for imp in p["imports"]:
        dlls[imp["dll"]] = dlls.get(imp["dll"], 0) + 1
        for fn in imp["functions"]:
            funcs[fn] = funcs.get(fn, 0) + 1
    return {
        "bytes": data_len,
        "sections": len(p["sections"]),
        "imports": sum(len(i["functions"]) for i in p["imports"]),
        "sec_count": sec_count,
        "sec_vsize": sec_vsize,
        "dlls": dlls,
        "funcs": funcs,
        "entry": p["entry"],
    }


def backend_label(flags, debug):
    parts = []
    if not flags:
        parts.append("默认（GC / 优化 / ICF 开启）")
    else:
        parts.append(" ".join(flags))
    if debug:
        parts.append("-g")
    return " + ".join(parts)


def cmd_inventory(args):
    corpora, selected = select_cases(args)
    flags = ([] if args.default else ACTIVE_FLAGS) + (["-g"] if args.debug else [])
    print("后端选项：" + backend_label([] if args.default else ACTIVE_FLAGS, args.debug))
    pos = 0
    neg_asm = []
    neg_early = []
    for case in selected:
        out = os.path.join(tempfile.gettempdir(), "selfhost-pe-inv-" + case["name"] + ".exe")
        r = run_cmd(compiler_argv(case, flags, case["extra"], out))
        if r.returncode == 0:
            pos += 1
        elif b"assemble failed:" in r.stderr:
            neg_asm.append((case["name"], r.returncode, first_line(r.stderr)))
        else:
            neg_early.append((case["name"], r.returncode, first_line(r.stderr)))
        try:
            os.unlink(out)
        except OSError:
            pass
    total = len(selected)
    print("语料：" + "、".join(
        c + " " + str(sum(1 for x in selected if x["corpus"] == c)) for c in corpora
    ) + "（共 " + str(total) + "）")
    print("正例（C --elf --target windows 成功）：" + str(pos))
    print("负例（C 拒绝）：" + str(len(neg_asm) + len(neg_early)) +
          "（PE 汇编期 " + str(len(neg_asm)) + "、汇编前 " + str(len(neg_early)) + "）")
    for name, rc, msg in neg_asm + neg_early:
        print("  " + name + "（退出码 " + str(rc) + "）：" + msg)
    print("gdb：" + (GDB if GDB else "缺失（--check 需要）"))
    return 0


def run_impl(impl, asm_path, asm_bytes, out_path):
    r_file = run_cmd([impl, "--target", "windows", "--elf", asm_path, "-o", out_path])
    r_stdin = run_cmd(
        [impl, "--target", "windows", "--elf", "-o", out_path + ".stdin"],
        stdin_bytes=asm_bytes,
    )
    return r_file, r_stdin


def check_case(case, flags, impl, tmp):
    name = case["name"]
    lines = []
    rec = {"name": name, "status": "fail", "lines": lines}
    info = capture(case, flags, tmp)
    stock_rc = info["stock_rc"]
    stock_err = info["stock_err"]
    asm_path = info["asm"]
    has_asm = os.path.exists(asm_path) and os.path.getsize(asm_path) > 0
    oracle_path = info["oracle"]
    has_oracle = os.path.exists(oracle_path) and os.path.getsize(oracle_path) > 0

    if stock_rc != 0 and b"assemble failed:" not in stock_err:
        rec["status"] = "skip"
        rec["kind"] = "early"
        lines.append("SKIP " + name + "：C 在汇编前拒绝（退出码 " + str(stock_rc) + "）；" + first_line(stock_err))
        return rec

    if stock_rc != 0:
        if not has_asm:
            rec["status"] = "skip"
            rec["kind"] = "early"
            lines.append("SKIP " + name + "：C 在 PE 汇编阶段拒绝，gdb 未捕获汇编文本；" + first_line(stock_err))
            return rec
        rec["kind"] = "neg"
        asm_bytes = open(asm_path, "rb").read()
        out_file = os.path.join(tmp, name + ".neg.file")
        out_stdin = os.path.join(tmp, name + ".neg.stdin")
        r_file, r_stdin = run_impl(impl, asm_path, asm_bytes, out_file)
        bad = []
        for label, r in (("文件", r_file), ("stdin", r_stdin)):
            if r.returncode != stock_rc:
                bad.append(label + " 退出码 " + str(r.returncode) + "（C " + str(stock_rc) + "）")
            elif r.stderr != stock_err:
                bad.append(label + " 诊断不同：C=" + first_line(stock_err) + " / impl=" + first_line(r.stderr))
        if bad:
            rec["status"] = "fail"
            lines.append("FAIL " + name + "：负例不一致；" + "；".join(bad))
        else:
            rec["status"] = "neg"
            lines.append("NEG " + name + "：C 拒绝（退出码 " + str(stock_rc) + "）；文件/stdin 同退出码与诊断：" + first_line(stock_err))
        return rec

    rec["kind"] = "pos"
    if not has_asm:
        rec["status"] = "fail"
        lines.append("FAIL " + name + "：gdb 未捕获 windows 汇编文本；" + first_line(info["gdb_err"]))
        return rec
    if not has_oracle:
        rec["status"] = "fail"
        lines.append("FAIL " + name + "：C 未写出 PE；" + first_line(stock_err))
        return rec
    if info["gdb_oracle"] and os.path.exists(info["gdb_oracle"]):
        gdb_bytes = open(info["gdb_oracle"], "rb").read()
        oracle = open(oracle_path, "rb").read()
        if gdb_bytes != oracle:
            rec["status"] = "fail"
            lines.append("FAIL " + name + "：gdb 运行产物与 C 直接运行不一致")
            return rec
    else:
        rec["status"] = "fail"
        lines.append("FAIL " + name + "：gdb 运行未写出 PE；" + first_line(info["gdb_err"]))
        return rec

    asm_bytes = open(asm_path, "rb").read()
    oracle = open(oracle_path, "rb").read()
    impl_file = os.path.join(tmp, name + ".impl.exe")
    impl_stdin = os.path.join(tmp, name + ".impl.exe.stdin")
    r_file, r_stdin = run_impl(impl, asm_path, asm_bytes, impl_file)

    file_good = False
    stdin_good = False
    diff_bad = False
    for label, r, out_path in (("文件", r_file, impl_file), ("stdin", r_stdin, impl_stdin)):
        if r.returncode != 0:
            lines.append("FAIL " + name + " [" + label + "]：impl 退出码 " + str(r.returncode) + "；" + first_line(r.stderr))
            diff_bad = True
            continue
        if not os.path.exists(out_path):
            lines.append("FAIL " + name + " [" + label + "]：impl 未写出 PE")
            diff_bad = True
            continue
        data = open(out_path, "rb").read()
        off, differs = first_diff(oracle, data)
        if not differs:
            if label == "文件":
                file_good = True
            else:
                stdin_good = True
            continue
        diff_bad = True
        if len(data) != len(oracle):
            lines.append("FAIL " + name + " [" + label + "]：长度不同 oracle=" + str(len(oracle)) + " impl=" + str(len(data)) + "（首个差异偏移 " + str(off) + "）")
        else:
            lines.append("FAIL " + name + " [" + label + "]：首个差异字节 " + str(off) + "（0x" + format(off, "x") + "）oracle=0x" + format(oracle[off], "02x") + " impl=0x" + format(data[off], "02x"))
        if off < min(len(oracle), len(data)):
            lines.append("  oracle[" + str(max(0, off - 8)) + ":" + str(off + 8) + "]=" + hex_context(oracle, off))
            lines.append("  impl  [" + str(max(0, off - 8)) + ":" + str(off + 8) + "]=" + hex_context(data, off))

    if diff_bad:
        rec["status"] = "fail"
        return rec

    op = parse_pe(oracle)
    ip = parse_pe(open(impl_file, "rb").read())
    err = check_structure(op) or check_structure(ip)
    if err:
        rec["status"] = "fail"
        lines.append("FAIL " + name + "：结构检查；" + err)
        return rec
    st = pe_stats(op, len(oracle))
    rec["status"] = "pass"
    rec["stats"] = st
    rec["file_ok"] = file_good
    rec["stdin_ok"] = stdin_good
    lines.append("PASS " + name + "：文件/stdin 逐字节一致 " + str(len(oracle)) + " B；节 " + str(st["sections"]) + "；导入 " + str(st["imports"]) + "；入口 0x" + format(st["entry"], "x"))
    return rec


def cmd_check(args):
    if not os.path.exists(BIN):
        die("找不到 C 编译器: " + BIN)
    impl = impl_path(args.impl)
    if not os.path.exists(impl):
        die("找不到实现: " + impl)
    if not GDB:
        die("找不到 gdb：windows 目标汇编文本由 gdb 断点 mc_pe_assemble 捕获")
    corpora, selected = select_cases(args)
    flags = ([] if args.default else ACTIVE_FLAGS) + (["-g"] if args.debug else [])
    print("后端选项：" + backend_label([] if args.default else ACTIVE_FLAGS, args.debug))
    tmp = tempfile.mkdtemp(prefix="selfhost-pe-diff-")
    print("临时目录：" + tmp)
    try:
        jobs = max(1, args.jobs)
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
            records = list(ex.map(lambda c: check_case(c, flags, impl, tmp), selected))
        pass_ok = 0
        file_ok = 0
        stdin_ok = 0
        neg_ok = 0
        skipped = 0
        diff_count = 0
        agg = {
            "files": 0,
            "bytes": 0,
            "sections": 0,
            "imports": 0,
            "sec_count": {},
            "sec_vsize": {},
            "dlls": {},
            "funcs": {},
        }
        for rec in records:
            for line in rec["lines"]:
                print(line)
            st = rec.get("status")
            if st == "pass":
                pass_ok += 1
                s = rec["stats"]
                if rec.get("file_ok"):
                    file_ok += 1
                if rec.get("stdin_ok"):
                    stdin_ok += 1
                agg["files"] += 1
                agg["bytes"] += s["bytes"]
                agg["sections"] += s["sections"]
                agg["imports"] += s["imports"]
                for k, v in s["sec_count"].items():
                    agg["sec_count"][k] = agg["sec_count"].get(k, 0) + v
                for k, v in s["sec_vsize"].items():
                    agg["sec_vsize"][k] = agg["sec_vsize"].get(k, 0) + v
                for k, v in s["dlls"].items():
                    agg["dlls"][k] = agg["dlls"].get(k, 0) + v
                for k, v in s["funcs"].items():
                    agg["funcs"][k] = agg["funcs"].get(k, 0) + v
            elif st == "neg":
                neg_ok += 1
            elif st == "skip":
                skipped += 1
            else:
                diff_count += 1
        pos_total = sum(1 for r in records if r.get("kind") == "pos")
        neg_total = sum(1 for r in records if r.get("kind") == "neg")
        diff_count = sum(1 for r in records if r.get("status") == "fail")
        print("比对结果(pe)：语料 " + str(len(selected)) + "；正例 " + str(pass_ok) + "/" + str(pos_total) + " 通过；负例 " + str(neg_ok) + "/" + str(neg_total) + " 一致；汇编前拒绝 " + str(skipped) + "；文件 " + str(file_ok) + "/" + str(pos_total) + "；stdin " + str(stdin_ok) + "/" + str(pos_total) + "；差异 " + str(diff_count))
        if pass_ok > 0:
            print("结构合计（oracle）：PE " + str(agg["files"]) + "；字节 " + str(agg["bytes"]) + "；节 " + str(agg["sections"]) + "；导入 " + str(agg["imports"]))
            if agg["sec_count"]:
                print("节名覆盖：" + "；".join(
                    nm + " " + str(cnt) for nm, cnt in sorted(agg["sec_count"].items())
                ))
            if agg["sec_vsize"]:
                print("节 VirtualSize 合计：" + "；".join(
                    nm + " " + str(sz) + " B" for nm, sz in sorted(agg["sec_vsize"].items())
                ))
            if agg["funcs"] or agg["dlls"]:
                cov = [nm + " " + str(cnt) for nm, cnt in sorted(agg["funcs"].items())]
                cov += ["DLL " + nm + " " + str(cnt) for nm, cnt in sorted(agg["dlls"].items())]
                print("导入覆盖：" + "；".join(cov))
        all_ok = diff_count == 0
        if args.keep or not all_ok or skipped:
            print("保留临时目录：" + tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
        return 0 if all_ok else 1
    except Exception:
        print("保留临时目录：" + tmp)
        raise


def main():
    global BIN, GDB
    ap = argparse.ArgumentParser(description="自持汇编器 / PE32+ 写入对拍")
    ap.add_argument("--inventory", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl", default=DEFAULT_IMPL)
    ap.add_argument("--bin", default=BIN, help="C 编译器路径（默认 build/mortisec）")
    ap.add_argument("--only", help="逗号分隔的夹具名，.mortise 后缀可选")
    ap.add_argument("--corpus", help="语料：codegen,static,windows（默认 codegen,static）")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--jobs", type=int, default=4, help="并发夹具数（默认 4）")
    ap.add_argument("--default", action="store_true", help="默认后端选项（GC / 优化 / ICF 开启）")
    ap.add_argument("--debug", action="store_true", help="附加 -g（.file/.loc 输入）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    args = ap.parse_args()

    BIN = args.bin
    GDB = shutil.which("gdb")
    if args.check:
        return cmd_check(args)
    return cmd_inventory(args)


if __name__ == "__main__":
    sys.exit(main())
