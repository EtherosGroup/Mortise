#!/usr/bin/env python3
"""阶段 C3 对拍：自持汇编器 / ELF 写入（ET_DYN --shared）

oracle：
    <bin> --emit   [--no-gc --no-opt --no-icf] [--lib dep.lib ...] [--stdlib ../stdlib/mortise] <src> -o <tmp>/x.s
    <bin> --shared [--no-gc --no-opt --no-icf] [--lib dep.lib ...] [--stdlib ../stdlib/mortise] <src> -o <tmp>/oracle.lib
impl：
    build/selfhost-elf --shared <tmp>/x.s -o <tmp>/impl.lib
    build/selfhost-elf --shared -o <tmp>/impl-stdin.lib          stdin 模式
比较：ET_DYN 逐字节；差异报首个偏移、两侧长度与附近字节
语料：tests/lib 库单元 40、tests/libmeta 2、stdlib 库单元 62
      依赖 .lib 由 C 版 --shared 按 import 拓扑序构建；stdlib 单元传 --stdlib
      .weak 声明的未定义符号为有效弱绑定；其余未定义 STB_WEAK 来自 C 汇编器未初始化的
      ents[].weak（src/elf.c assemble_obj 第二段符号补齐），属 oracle 缺陷
      归一化只把这类 oracle 未定义符号的绑定改回 STB_GLOBAL；其余字节逐一比较
验证：
    python3 tests/tools/selfhost-shared-diff.py --inventory
    python3 tests/tools/selfhost-shared-diff.py --check --impl build/selfhost-elf
    python3 tests/tools/selfhost-shared-diff.py --check --allow-oracle-weak-ub
    cc -O2 -std=c11 -ftrivial-auto-var-init=zero -DMC_GIT_COMMIT='"e23361c9"' -Isrc \\
       src/main.c src/lexer.c src/ast.c src/parser.c src/sema.c src/codegen.c src/elf.c \\
       src/lib.c src/symbols.c src/icf.c src/opt.c -o build/mortisec-zeroinit
    python3 tests/tools/selfhost-shared-diff.py --check --bin build/mortisec-zeroinit

退出码：0 全一致 / 1 有差异 / 2 用法或环境错误
"""

import argparse
import concurrent.futures
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COMPILER = os.path.abspath(os.path.join(HERE, "..", ".."))
STD_DIR = os.path.abspath(os.path.join(COMPILER, "..", "stdlib", "mortise"))
STD_ARG = "../stdlib/mortise"
BIN = os.path.join(COMPILER, "build", "mortisec")
DEFAULT_IMPL = os.path.join(COMPILER, "build", "selfhost-elf")
ACTIVE_FLAGS = ["--no-gc", "--no-opt", "--no-icf"]
CORPORA = ("lib", "libmeta", "stdlib")

# 库单元直接依赖，与 selfhost-obj-diff.py 同源
LIB_DEPS = {
    "lib_math": [],
    "lib_enum": [],
    "lib_dep_base": [],
    "lib_dep_user": ["lib_dep_base"],
    "lib_derived_base": [],
    "lib_derived_kid": ["lib_derived_base"],
    "lib_genarr": [],
    "lib_generic_class": [],
    "lib_generic_ident": [],
    "lib_genmeta": [],
    "lib_genmeta2": [],
    "lib_instforce": [],
    "lib_xname": [],
    "lib_xparent_base": [],
    "lib_xparent_kid": ["lib_xparent_base"],
    "lib_xiface": [],
    "lib_ximpl": ["lib_xiface"],
    "lib_gennest_b": [],
    "lib_gennest_a": ["lib_gennest_b"],
    "lib_iface_parent": [],
    "lib_iface_child": ["lib_iface_parent"],
    "lib_iface_impl": ["lib_iface_child"],
    "lib_samename_a": [],
    "lib_samename_b": [],
    "lib_amb_base": [],
    "lib_amb_mid": ["lib_amb_base"],
    "lib_amb_kid": ["lib_amb_mid"],
    "lib_multi_conv": [],
    "lib_genchain_a": [],
    "lib_genchain_b": ["lib_genchain_a"],
    "lib_varargs": [],
    "lib_return_array": [],
    "lib_sem_boundaries": [],
    "lib_cross_forms": [],
    "lib_cross_forms2": [],
    "lib_iface_enum": [],
    "lib_synthctor": [],
    "lib_ovl_base": [],
    "lib_ovl_iface": [],
    "lib_ovl_meth": [],
}

LIB_CASE_LIBS = {
    "app_amb": ["lib_amb_kid"],
    "app_cross_forms": ["lib_cross_forms"],
    "app_cross_forms2": ["lib_cross_forms2"],
    "app_extend_external": ["lib_math"],
    "app_genarr": ["lib_genarr"],
    "app_genchain": ["lib_genchain_b"],
    "app_generic_class": ["lib_generic_class"],
    "app_generic_ident": ["lib_generic_ident"],
    "app_genmeta": ["lib_genmeta"],
    "app_genmeta2": ["lib_genmeta2"],
    "app_gennest": ["lib_gennest_a"],
    "app_iface": ["lib_iface_impl"],
    "app_instforce": ["lib_instforce"],
    "app_libdep": ["lib_dep_user"],
    "app_lib_derived": ["lib_derived_kid"],
    "app_lib_derived_field": ["lib_derived_base"],
    "app_lib_iface_enum": ["lib_iface_enum"],
    "app_libinherit": ["lib_math"],
    "app_libmath": ["lib_math"],
    "app_lib_return_array": ["lib_return_array"],
    "app_multi_conv": ["lib_multi_conv"],
    "app_ovl_iface": ["lib_ovl_iface"],
    "app_ovl_inherit": ["lib_ovl_base"],
    "app_ovl_meth": ["lib_ovl_meth"],
    "app_samename": ["lib_samename_a", "lib_samename_b"],
    "app_sem_boundaries": ["lib_sem_boundaries"],
    "app_synthctor": ["lib_synthctor"],
    "app_varargs": ["lib_varargs"],
    "app_xiface": ["lib_ximpl"],
    "app_xname": ["lib_xname"],
    "app_xparent": ["lib_xparent_kid"],
    "lib_amb_kid": ["lib_amb_mid"],
    "lib_amb_mid": ["lib_amb_base"],
    "lib_dep_user": ["lib_dep_base"],
    "lib_derived_kid": ["lib_derived_base"],
    "lib_genchain_b": ["lib_genchain_a"],
    "lib_gennest_a": ["lib_gennest_b"],
    "lib_iface_child": ["lib_iface_parent"],
    "lib_iface_impl": ["lib_iface_child"],
    "lib_ximpl": ["lib_xiface"],
    "lib_xparent_kid": ["lib_xparent_base"],
}


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def first_line(stderr):
    text = stderr.decode("utf-8", "replace").strip()
    if not text:
        return ""
    return text.splitlines()[0][:200]


def run_cmd(argv, timeout=240, input_bytes=None):
    try:
        p = subprocess.run(argv, input=input_bytes, capture_output=True, cwd=COMPILER, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except FileNotFoundError:
        die("找不到可执行文件: " + argv[0])
    except subprocess.TimeoutExpired:
        return 124, b"", b"timeout"


def resolve_tool(value, default):
    raw = value if value else default
    if os.path.isabs(raw):
        return os.path.abspath(raw)
    for cand in (os.path.abspath(raw), os.path.join(COMPILER, raw)):
        if os.path.exists(cand):
            return cand
    return os.path.abspath(raw)


def direct_libs(name):
    if name in LIB_CASE_LIBS:
        return LIB_CASE_LIBS[name]
    if name in LIB_DEPS:
        return LIB_DEPS[name]
    return []


def source_has_main(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return re.search(r"\bs32\s+main\s*\(", f.read()) is not None


def all_cases():
    out = []
    for path in sorted(glob.glob(os.path.join(COMPILER, "tests", "lib", "lib_*.mortise"))):
        name = os.path.basename(path)[: -len(".mortise")]
        if source_has_main(path):
            continue
        out.append({
            "corpus": "lib",
            "label": name,
            "base": name,
            "rel": os.path.relpath(path, COMPILER),
            "libs": list(direct_libs(name)),
        })
    for path in sorted(glob.glob(os.path.join(COMPILER, "tests", "libmeta", "*.mortise"))):
        name = os.path.basename(path)[: -len(".mortise")]
        if source_has_main(path):
            continue
        out.append({
            "corpus": "libmeta",
            "label": name,
            "base": name,
            "rel": os.path.relpath(path, COMPILER),
            "libs": [],
        })
    for path in sorted(glob.glob(os.path.join(STD_DIR, "*", "*.mortise"))):
        label = os.path.relpath(path, STD_DIR)[: -len(".mortise")]
        if source_has_main(path):
            continue
        out.append({
            "corpus": "stdlib",
            "label": label,
            "base": os.path.basename(path)[: -len(".mortise")],
            "rel": os.path.relpath(path, COMPILER),
            "libs": [],
        })
    return out


def select_cases(args):
    corpora = [c.strip() for c in (args.corpus or ",".join(CORPORA)).split(",") if c.strip()]
    for c in corpora:
        if c not in CORPORA:
            die("未知语料: " + c + "（可选 " + ",".join(CORPORA) + "）")
    cases = [c for c in all_cases() if c["corpus"] in corpora]
    if args.only:
        want = [x.strip() for x in args.only.split(",") if x.strip()]
        by_label = {c["label"]: c for c in cases}
        by_base = {}
        for c in cases:
            by_base.setdefault(c["base"], []).append(c)
        selected = []
        unknown = []
        for raw in want:
            key = raw[:-len(".mortise")] if raw.endswith(".mortise") else raw
            if key in by_label:
                selected.append(by_label[key])
                continue
            cand = by_base.get(key, [])
            if len(cand) == 1:
                selected.append(cand[0])
            elif len(cand) > 1:
                die("夹具名不唯一: " + raw + " → " + " ".join(c["label"] for c in cand))
            else:
                unknown.append(raw)
        if unknown:
            die("未知夹具: " + " ".join(unknown))
    else:
        selected = cases
    if args.limit:
        selected = selected[: args.limit]
    return selected


def dep_order(selected):
    need = set()

    def mark(name):
        if name in need:
            return
        need.add(name)
        for dep in LIB_DEPS.get(name, []):
            mark(dep)

    for c in selected:
        if c["corpus"] == "lib":
            for lib in c["libs"]:
                mark(lib)
    order = []
    seen = set()

    def visit(name):
        if name in seen:
            return
        seen.add(name)
        for dep in LIB_DEPS.get(name, []):
            visit(dep)
        order.append(name)

    for name in sorted(need):
        visit(name)
    return order


def build_deps(tmp, bin_path, flags, selected):
    order = dep_order(selected)
    d = os.path.join(tmp, "libobjs")
    os.makedirs(d, exist_ok=True)
    built = {}
    for name in order:
        src = "tests/lib/" + name + ".mortise"
        if not os.path.exists(os.path.join(COMPILER, src)):
            die("依赖库源文件缺失: " + src)
        out = os.path.join(d, name + ".lib")
        argv = [bin_path, "--shared"] + flags
        for dep in LIB_DEPS.get(name, []):
            if dep not in built:
                die("依赖库未按序构建: " + dep)
            argv += ["--lib", built[dep]]
        argv += [src, "-o", out]
        rc, _out, err = run_cmd(argv)
        if rc != 0:
            die("构建依赖库失败: " + name + "；" + first_line(err))
        built[name] = out
    return built


def first_diff(a, b):
    n = min(len(a), len(b))
    for i in range(n):
        if a[i] != b[i]:
            return i
    if len(a) != len(b):
        return n
    return -1


def hex_context(data, off, radius=8):
    lo = max(0, off - radius)
    hi = min(len(data), off + radius)
    return " ".join(f"{x:02x}" for x in data[lo:hi])


def parse_elf(data):
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return None
    e_type, _e_machine = struct.unpack_from("<HH", data, 16)
    e_entry = struct.unpack_from("<Q", data, 24)[0]
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHHHH", data, 54)
    if e_shoff == 0 or e_shnum == 0 or e_shentsize < 64 or e_shoff > len(data):
        return None
    if e_shnum * e_shentsize > len(data) - e_shoff or e_shstrndx >= e_shnum:
        return None
    raw = []
    for i in range(e_shnum):
        o = e_shoff + e_shentsize * i
        raw.append(struct.unpack_from("<IIQQQQIIQQ", data, o))
    st = raw[e_shstrndx]
    str_off, str_size = st[4], st[5]
    if str_off > len(data) or str_size > len(data) - str_off:
        return None
    shstr = data[str_off:str_off + str_size]

    def name_at(off):
        if off >= len(shstr):
            return ""
        end = shstr.find(b"\0", off)
        if end < 0:
            return ""
        return shstr[off:end].decode("utf-8", "replace")

    sections = []
    for idx, ent in enumerate(raw):
        nm = name_at(ent[0])
        sh_type = ent[1]
        off, size = ent[4], ent[5]
        body = None
        if sh_type != 8 and off <= len(data) and size <= len(data) - off:
            body = data[off:off + size]
        sections.append({
            "index": idx,
            "name": nm,
            "type": sh_type,
            "flags": ent[2],
            "addr": ent[3],
            "offset": off,
            "size": size,
            "link": ent[6],
            "info": ent[7],
            "align": ent[8],
            "entsize": ent[9],
            "body": body,
        })
    return {
        "type": e_type,
        "entry": e_entry,
        "phoff": e_phoff,
        "phentsize": e_phentsize,
        "phnum": e_phnum,
        "sections": sections,
        "shoff": e_shoff,
    }


def section_by_name(parsed, name):
    for s in parsed["sections"]:
        if s["name"] == name:
            return s
    return None


def str_from(strtab, off):
    if off >= len(strtab):
        return ""
    end = strtab.find(b"\0", off)
    if end < 0:
        return ""
    return strtab[off:end].decode("utf-8", "replace")


def dynsym_entries(parsed):
    ds = section_by_name(parsed, ".dynsym")
    st = section_by_name(parsed, ".dynstr")
    if ds is None or st is None or ds["body"] is None or st["body"] is None:
        return []
    body, strb = ds["body"], st["body"]
    out = []
    for i in range(len(body) // 24):
        nameoff, info, _other, shndx, value, size = struct.unpack_from("<IBBHQQ", body, i * 24)
        out.append({
            "index": i,
            "name": str_from(strb, nameoff),
            "info": info,
            "bind": info >> 4,
            "type": info & 0x0F,
            "shndx": shndx,
            "value": value,
            "size": size,
            "file_off": ds["offset"] + i * 24 + 4,
        })
    return out


def asm_weak_names(text):
    names = set()
    for raw in text.splitlines():
        s = raw.strip()
        if s.startswith(".weak") and (len(s) == 5 or s[5] in " \t"):
            parts = s.split()
            if len(parts) >= 2:
                names.add(parts[1])
    return names


def weak_ub_entries(parsed, text):
    declared = asm_weak_names(text)
    out = []
    for e in dynsym_entries(parsed):
        if e["shndx"] == 0 and e["bind"] == 2 and e["name"] and e["name"] not in declared:
            out.append(e)
    return out


def normalize_weak_ub(data, ub):
    buf = bytearray(data)
    for e in ub:
        off = e["file_off"]
        if 0 <= off < len(buf):
            buf[off] = (buf[off] & 0x0F) | 0x10
    return bytes(buf)


def check_structure(parsed):
    if parsed is None:
        return "ELF 解析失败"
    if parsed["type"] != 3:
        return "e_type 非 ET_DYN"
    if parsed["phoff"] != 0 or parsed["phnum"] != 0 or parsed["phentsize"] != 0:
        return "ET_DYN 含程序头"
    if parsed["entry"] != 0:
        return "ET_DYN 入口非 0"
    names = [s["name"] for s in parsed["sections"]]
    for nm in (".text", ".rodata", ".data", ".bss", ".mortise", ".dynsym", ".dynstr", ".shstrtab"):
        if nm not in names:
            return "缺少节 " + nm
    for nm in (".symtab", ".strtab"):
        if nm in names:
            return "ET_DYN 含 " + nm
    for nm in names:
        if nm.startswith(".rela.") and nm != ".rela.dyn":
            return "ET_DYN 含 " + nm
    ds = section_by_name(parsed, ".dynsym")
    st = section_by_name(parsed, ".dynstr")
    rd = section_by_name(parsed, ".rela.dyn")
    meta = section_by_name(parsed, ".mortise")
    if ds["type"] != 11:
        return ".dynsym 类型非 DYNSYM"
    if ds["entsize"] != 24 or ds["size"] % 24 != 0 or ds["body"] is None:
        return ".dynsym 条目尺寸不符"
    if ds["link"] != st["index"]:
        return ".dynsym sh_link 非 .dynstr"
    if ds["info"] * 24 > ds["size"]:
        return ".dynsym sh_info 越界"
    if rd is not None:
        if rd["type"] != 4:
            return ".rela.dyn 类型非 RELA"
        if rd["entsize"] != 24 or rd["size"] % 24 != 0 or rd["body"] is None:
            return ".rela.dyn 条目尺寸不符"
        if rd["link"] != ds["index"]:
            return ".rela.dyn sh_link 非 .dynsym"
        if rd["info"] != 0:
            return ".rela.dyn sh_info 非 0"
    content = []
    for s in parsed["sections"]:
        if s["index"] == 0:
            continue
        if s["name"] in (".rela.dyn", ".dynsym", ".dynstr", ".shstrtab"):
            break
        content.append(s)
    if ds["info"] - 1 != len(content):
        return ".dynsym 节符号数 " + str(ds["info"] - 1) + " 与内容节数 " + str(len(content)) + " 不符"
    ents = dynsym_entries(parsed)
    if not ents:
        return ".dynsym 无条目"
    if ents[0]["info"] != 0 or ents[0]["shndx"] != 0:
        return ".dynsym[0] 非 null"
    for e in ents[1:ds["info"]]:
        if (e["info"] >> 4) != 0:
            return ".dynsym 局部符号区含非 LOCAL"
    for e in ents[ds["info"]:]:
        if (e["info"] >> 4) == 0:
            return ".dynsym 全局符号区含 LOCAL"
    for k, sec in enumerate(content):
        se = ents[1 + k]
        if se["shndx"] != 1 + k:
            return ".dynsym 节符号 shndx 不符（" + sec["name"] + "）"
        if se["value"] != sec["addr"]:
            return ".dynsym 节符号 st_value 非节基址（" + sec["name"] + "）"
    nsec_all = len(parsed["sections"])
    for e in ents[ds["info"]:]:
        if e["shndx"] == 0:
            if e["value"] != 0:
                return ".dynsym 未定义符号 st_value 非 0（" + e["name"] + "）"
        elif e["shndx"] < nsec_all:
            sec = parsed["sections"][e["shndx"]]
            if sec["name"] in (".rela.dyn", ".dynsym", ".dynstr", ".shstrtab"):
                return ".dynsym 定义符号落在非装载节（" + e["name"] + "）"
            if e["value"] < sec["addr"] or e["value"] > sec["addr"] + sec["size"]:
                return ".dynsym 符号 st_value 越出所属节（" + e["name"] + "）"
        else:
            return ".dynsym shndx 越界（" + e["name"] + "）"
    if rd is not None and rd["body"] is not None:
        body = rd["body"]
        for k in range(0, len(body), 24):
            roff = struct.unpack_from("<Q", body, k)[0]
            info = struct.unpack_from("<Q", body, k + 8)[0]
            sym = info >> 32
            rtype = info & 0xFFFFFFFF
            if sym >= len(ents):
                return ".rela.dyn 符号索引越界"
            if rtype not in (1, 2, 4):
                return ".rela.dyn 重定位类型未知 " + str(rtype)
            hit = False
            for sec in content:
                if sec["size"] and sec["addr"] <= roff < sec["addr"] + sec["size"]:
                    hit = True
                    break
            if not hit:
                return ".rela.dyn r_offset 不在装载节（0x" + format(roff, "x") + "）"
    if meta["size"] == 0:
        return ".mortise 为空"
    return ""


def elf_stats(parsed, raw_len):
    ds = section_by_name(parsed, ".dynsym")
    rd = section_by_name(parsed, ".rela.dyn")
    meta = section_by_name(parsed, ".mortise")
    return {
        "bytes": raw_len,
        "sections": len(parsed["sections"]),
        "dynsyms": (ds["size"] // 24) if ds is not None else 0,
        "relocs": (rd["size"] // 24) if rd is not None and rd["body"] is not None else 0,
        "meta": meta["size"] if meta is not None else 0,
        "names": [s["name"] for s in parsed["sections"] if s["name"]],
    }


def fail_details(label, mode, oracle, data, first_off):
    lines = []
    if len(data) != len(oracle):
        lines.append("FAIL " + label + " [" + mode + "]：长度不同 oracle=" + str(len(oracle)) + " impl=" + str(len(data)) + "（首个差异偏移 " + str(first_off) + "）")
    else:
        lines.append("FAIL " + label + " [" + mode + "]：首个差异字节 " + str(first_off) + "（0x" + format(first_off, "x") + "）oracle=0x" + format(oracle[first_off], "02x") + " impl=0x" + format(data[first_off], "02x"))
    if first_off < min(len(oracle), len(data)):
        lines.append("  oracle[" + str(max(0, first_off - 8)) + ":" + str(first_off + 8) + "]=" + hex_context(oracle, first_off))
        lines.append("  impl  [" + str(max(0, first_off - 8)) + ":" + str(first_off + 8) + "]=" + hex_context(data, first_off))
    return lines


def run_case(idx, case, args, built, tmp, flags):
    label = case["label"]
    base = os.path.join(tmp, "c%03d" % idx)
    asm_path = base + ".s"
    oracle_path = base + ".oracle.lib"
    impl_path = base + ".impl.lib"
    impl_stdin_path = base + ".stdin.lib"
    libs = []
    for lib in case["libs"]:
        if lib not in built:
            return {"status": "fail", "label": label, "ub": [], "stats": None, "lines": ["FAIL " + label + "：缺少依赖库对象 " + lib]}
        libs.append(built[lib])

    def c_argv(mode, out):
        argv = [args.bin_path, mode] + flags
        for lib in libs:
            argv += ["--lib", lib]
        if case["corpus"] == "stdlib":
            argv += ["--stdlib", STD_ARG]
        argv += [case["rel"], "-o", out]
        return argv

    rce, _oe, ee = run_cmd(c_argv("--emit", asm_path))
    rcs, _os, es = run_cmd(c_argv("--shared", oracle_path))
    if rce != 0 or rcs != 0:
        combined = (ee + b"\n" + es).decode("utf-8", "replace")
        reason = first_line(ee) or first_line(es)
        if "unit has 'main'" in combined:
            return {"status": "skip", "label": label, "ub": [], "stats": None, "lines": ["SKIP " + label + "：非库单元（含 main）"]}
        return {"status": "fail", "label": label, "ub": [], "stats": None, "lines": ["FAIL " + label + "：C --emit/--shared 失败（emit=" + str(rce) + " shared=" + str(rcs) + "）；" + reason]}
    if not os.path.exists(asm_path) or not os.path.exists(oracle_path):
        return {"status": "fail", "label": label, "ub": [], "stats": None, "lines": ["FAIL " + label + "：C 未写出汇编或共享对象"]}
    asm_bytes = open(asm_path, "rb").read()
    oracle = open(oracle_path, "rb").read()
    text = asm_bytes.decode("utf-8", "replace")
    op = parse_elf(oracle)
    if op is None:
        return {"status": "fail", "label": label, "ub": [], "stats": None, "lines": ["FAIL " + label + "：oracle ELF 解析失败"]}
    ub = weak_ub_entries(op, text)
    norm_oracle = normalize_weak_ub(oracle, ub)

    r_file = run_cmd([args.impl_path, "--shared", asm_path, "-o", impl_path])
    r_stdin = run_cmd([args.impl_path, "--shared", "-o", impl_stdin_path], input_bytes=asm_bytes)

    lines = []
    modes = (("文件", r_file, impl_path), ("stdin", r_stdin, impl_stdin_path))
    file_status = None
    stdin_status = None
    impl_data = None
    for mode, r, path in modes:
        rc, _ro, rerr = r
        if rc != 0:
            reason = first_line(rerr) or ("退出码 " + str(rc))
            lines.append("FAIL " + label + " [" + mode + "]：impl 失败；" + reason)
            return {"status": "fail", "label": label, "ub": ub, "stats": None, "lines": lines}
        if not os.path.exists(path):
            lines.append("FAIL " + label + " [" + mode + "]：impl 未写出共享对象")
            return {"status": "fail", "label": label, "ub": ub, "stats": None, "lines": lines}
        data = open(path, "rb").read()
        if data == oracle:
            st = "raw"
        elif data == norm_oracle:
            st = "ub"
        else:
            st = "fail"
            off = first_diff(oracle, data)
            detail = fail_details(label, mode, oracle, data, off)
            if ub:
                detail.append("  另有 " + str(len(ub)) + " 处 C 未初始化 weak 绑定差异；归一化后仍不一致")
            lines.extend(detail)
        if mode == "文件":
            file_status = st
            impl_data = data
        else:
            stdin_status = st
    if file_status == "raw" and stdin_status == "raw":
        status = "raw"
    elif file_status == "ub" and stdin_status == "ub":
        status = "ub"
    else:
        status = "fail"
        lines.append("FAIL " + label + "：文件/stdin 模式结论不一致（" + str(file_status) + "/" + str(stdin_status) + "）")
    if status == "fail":
        return {"status": "fail", "label": label, "ub": ub, "stats": None, "lines": lines}

    ip = parse_elf(impl_data)
    err = check_structure(op) or check_structure(ip)
    if err:
        lines.append("FAIL " + label + "：结构检查；" + err)
        return {"status": "fail", "label": label, "ub": ub, "stats": None, "lines": lines}
    stats = elf_stats(op, len(oracle))
    return {"status": status, "label": label, "ub": ub, "stats": stats, "lines": lines}


def pass_line(label, status, stats, ub, allow_ub):
    meta = "；节头 " + str(stats["sections"]) + "；动态符号 " + str(stats["dynsyms"]) + "；重定位 " + str(stats["relocs"]) + "；.mortise " + str(stats["meta"]) + " B"
    if status == "raw":
        return "PASS " + label + "：文件/stdin 逐字节一致 " + str(stats["bytes"]) + " B" + meta
    names = [e["name"] for e in ub]
    shown = ",".join(names[:8]) + ("…" if len(names) > 8 else "")
    if allow_ub:
        return "PASS " + label + "：文件/stdin 归一化一致 " + str(stats["bytes"]) + " B（C 未初始化 weak：" + str(len(names)) + " 个未定义符号 " + shown + "）" + meta
    return "FAIL " + label + "：oracle 未初始化 weak 绑定（" + str(len(names)) + " 个未定义符号 " + shown + "）；归一化后文件/stdin 一致 " + str(stats["bytes"]) + " B" + meta + "；--allow-oracle-weak-ub 计为通过"


def cmd_inventory(args):
    selected = select_cases(args)
    flags = [] if args.default else ACTIVE_FLAGS
    print("后端选项：" + ("默认（GC / 优化 / ICF 开启）" if not flags else " ".join(flags)))
    counts = {}
    for c in selected:
        counts[c["corpus"]] = counts.get(c["corpus"], 0) + 1
    parts = []
    if "lib" in counts:
        parts.append("tests/lib 库单元 " + str(counts["lib"]))
    if "libmeta" in counts:
        parts.append("tests/libmeta " + str(counts["libmeta"]))
    if "stdlib" in counts:
        parts.append("stdlib 库单元 " + str(counts["stdlib"]))
    print("语料：" + "；".join(parts) + "；合计 " + str(len(selected)))
    order = dep_order(selected)
    if order:
        print("依赖 .lib：" + str(len(order)) + " 个（C --shared 拓扑序）")
    print("ET_DYN 节：.text/.rodata/.data/.bss/.mortise/.dynsym/.dynstr[.rela.dyn]/.shstrtab")
    print("oracle 缺陷：C 汇编器的未定义符号 STB_WEAK 绑定来自未初始化 ents[].weak")
    print("C 口径：--shared 成功为正值；含 main 或 sema 拒绝的单元不进语料")
    return 0


def cmd_check(args):
    flags = [] if args.default else ACTIVE_FLAGS
    if not os.path.exists(args.bin_path):
        die("找不到 C 编译器: " + args.bin_path)
    if not os.path.exists(args.impl_path):
        die("找不到实现: " + args.impl_path)
    selected = select_cases(args)
    if not selected:
        die("语料为空")
    print("后端选项：" + ("默认（GC / 优化 / ICF 开启）" if not flags else " ".join(flags)))
    tmp = tempfile.mkdtemp(prefix="selfhost-shared-diff-")
    print("临时目录：" + tmp)
    try:
        built = build_deps(tmp, args.bin_path, flags, selected)
        jobs = max(1, args.jobs)
        if jobs == 1:
            results = [run_case(i, c, args, built, tmp, flags) for i, c in enumerate(selected)]
        else:
            with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
                results = list(ex.map(lambda p: run_case(p[0], p[1], args, built, tmp, flags), enumerate(selected)))
        raw = ub = fail = skip = 0
        total_positive = 0
        raw_file = raw_stdin = norm_file = norm_stdin = 0
        ub_count_fixtures = 0
        ub_entries_total = 0
        agg = {"bytes": 0, "sections": 0, "symbols": 0, "relocs": 0, "meta": 0, "names": {}}
        for res in results:
            label = res["label"]
            if res["status"] == "skip":
                skip += 1
                for ln in res["lines"]:
                    print(ln)
                continue
            total_positive += 1
            if res["status"] == "fail":
                fail += 1
                for ln in res["lines"]:
                    print(ln)
                continue
            stats = res["stats"]
            if res["status"] == "raw":
                raw += 1
                raw_file += 1
                raw_stdin += 1
                norm_file += 1
                norm_stdin += 1
            else:
                ub += 1
                ub_count_fixtures += 1
                ub_entries_total += len(res["ub"])
                norm_file += 1
                norm_stdin += 1
            agg["bytes"] += stats["bytes"]
            agg["sections"] += stats["sections"]
            agg["symbols"] += stats["dynsyms"]
            agg["relocs"] += stats["relocs"]
            agg["meta"] += stats["meta"]
            for nm in stats["names"]:
                agg["names"][nm] = agg["names"].get(nm, 0) + 1
            print(pass_line(label, res["status"], stats, res["ub"], args.allow_oracle_weak_ub))
        all_ok = fail == 0 and (raw + ub if args.allow_oracle_weak_ub else raw) == total_positive
        print("比对结果(shared)：语料 " + str(len(selected)) + "；正例 " + str(total_positive) + "；原始字节 " + str(raw) + "/" + str(total_positive) + "；归一化 " + str(raw + ub) + "/" + str(total_positive) + "；C 未初始化 weak " + str(ub_count_fixtures) + "；差异 " + str(fail) + "；跳过 " + str(skip))
        print("文件 " + str(norm_file) + "/" + str(total_positive) + "；stdin " + str(norm_stdin) + "/" + str(total_positive) + "；文件原始 " + str(raw_file) + "/" + str(total_positive) + "；stdin 原始 " + str(raw_stdin) + "/" + str(total_positive))
        if raw + ub > 0:
            print("结构合计（oracle）：对象 " + str(raw + ub) + "；字节 " + str(agg["bytes"]) + "；节头 " + str(agg["sections"]) + "；动态符号 " + str(agg["symbols"]) + "；重定位 " + str(agg["relocs"]) + "；.mortise " + str(agg["meta"]) + " B")
            if agg["names"]:
                print("节名覆盖：" + "；".join(nm + " " + str(cnt) for nm, cnt in sorted(agg["names"].items())))
        if ub_count_fixtures:
            print("oracle 缺陷：" + str(ub_count_fixtures) + " 个夹具在 .dynsym 未定义符号上带 STB_WEAK（共 " + str(ub_entries_total) + " 条；C 汇编器未初始化 ents[].weak）")
            print("  归一化：只把这些未定义符号的绑定改回 STB_GLOBAL；--allow-oracle-weak-ub 按归一化计通过")
            print("  零初始化 oracle 构建与 --bin 用法见脚本头；该构建下原始字节计数应达 " + str(total_positive) + "/" + str(total_positive))
        if args.keep or not all_ok:
            print("保留临时目录：" + tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
        return 0 if all_ok else 1
    finally:
        pass


def main():
    ap = argparse.ArgumentParser(description="自持汇编器 / ET_DYN 写入对拍")
    ap.add_argument("--inventory", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl", default=DEFAULT_IMPL)
    ap.add_argument("--bin", default=BIN, help="C 编译器路径（默认 build/mortisec；零初始化 oracle 可传 build/mortisec-zeroinit）")
    ap.add_argument("--only", help="逗号分隔的夹具名")
    ap.add_argument("--corpus", help="语料：lib,libmeta,stdlib（默认全部）")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--jobs", type=int, default=4, help="并发夹具数（默认 4）")
    ap.add_argument("--default", action="store_true", help="默认后端选项（GC / 优化 / ICF 开启）")
    ap.add_argument("--allow-oracle-weak-ub", action="store_true", help="把已证明仅差 C 未初始化 weak 绑定的夹具计为通过")
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    args = ap.parse_args()
    args.bin_path = resolve_tool(args.bin, BIN)
    args.impl_path = resolve_tool(args.impl, DEFAULT_IMPL)
    if args.check:
        return cmd_check(args)
    return cmd_inventory(args)


if __name__ == "__main__":
    sys.exit(main())
