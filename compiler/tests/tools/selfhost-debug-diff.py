#!/usr/bin/env python3
"""阶段 C2/C3 对拍：自持汇编器 / ELF 写入（-g DWARF：.debug_line/.debug_info/.debug_abbrev）

oracle：
    <bin> --emit -g [--no-gc --no-opt --no-icf] [--lib dep ...] <src> -o <tmp>/x.s
    <bin> --elf  -g ... <src> -o <tmp>/oracle.elf      ET_EXEC
    <bin> --obj  -g ... <src> -o <tmp>/oracle.o        ET_REL（依赖 .o 以 C --obj 构建）
    <bin> --shared -g ... <src> -o <tmp>/oracle.lib    ET_DYN（依赖 .lib 以 C --shared 构建）
impl：
    build/selfhost-elf [--obj|--shared] <tmp>/x.s -o <tmp>/impl
    build/selfhost-elf [--obj|--shared] -o <tmp>/impl-stdin          stdin 模式
比较：产物逐字节；覆盖 .debug_line/.debug_info/.debug_abbrev 与 ET_REL 的 .rela.debug_*
语料：
    exec   tests/codegen/*.mortise 473
    obj    tests/lib/*.mortise 78（73 正例、5 个 C 拒绝负例）
    shared tests/lib 库单元 40 + tests/libmeta 2
      -g 语料中 .file/.loc 事件由 C --emit -g 提供；解析与节布局由自持原型完成
      依赖对象按 import 拓扑序由 C 版构建到临时目录；stdlib 语料不在本工具范围

用法：
    python3 tests/tools/selfhost-debug-diff.py --inventory
    python3 tests/tools/selfhost-debug-diff.py --check --impl build/selfhost-elf
    python3 tests/tools/selfhost-debug-diff.py --check --corpus exec --only ret0
    python3 tests/tools/selfhost-debug-diff.py --check --corpus obj,shared --jobs 8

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
BIN = os.path.join(COMPILER, "build", "mortisec")
DEFAULT_IMPL = os.path.join(COMPILER, "build", "selfhost-elf")
ACTIVE_FLAGS = ["--no-gc", "--no-opt", "--no-icf"]
DBG_FLAGS = ["-g"]
CORPORA = ("exec", "obj", "shared")
NEGATIVE_CASES = {
    "consume_bad_ns",
    "consume_iface_impl",
    "consume_member_self",
    "consume_missing_member",
    "consume_unknown_annot",
}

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
    if name.startswith("consume_"):
        return ["lib_math"]
    return []


def source_has_main(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return re.search(r"\bs32\s+main\s*\(", f.read()) is not None


def all_cases():
    out = []
    for path in sorted(glob.glob(os.path.join(COMPILER, "tests", "codegen", "*.mortise"))):
        name = os.path.basename(path)[: -len(".mortise")]
        out.append({
            "corpus": "exec",
            "base": name,
            "label": "exec/" + name,
            "rel": os.path.relpath(path, COMPILER),
            "libs": [],
        })
    for path in sorted(glob.glob(os.path.join(COMPILER, "tests", "lib", "*.mortise"))):
        name = os.path.basename(path)[: -len(".mortise")]
        out.append({
            "corpus": "obj",
            "base": name,
            "label": "obj/" + name,
            "rel": os.path.relpath(path, COMPILER),
            "libs": list(direct_libs(name)),
        })
    for path in sorted(glob.glob(os.path.join(COMPILER, "tests", "lib", "lib_*.mortise"))):
        name = os.path.basename(path)[: -len(".mortise")]
        if source_has_main(path):
            continue
        out.append({
            "corpus": "shared",
            "base": name,
            "label": "shared/" + name,
            "rel": os.path.relpath(path, COMPILER),
            "libs": list(direct_libs(name)),
        })
    for path in sorted(glob.glob(os.path.join(COMPILER, "tests", "libmeta", "*.mortise"))):
        name = os.path.basename(path)[: -len(".mortise")]
        if source_has_main(path):
            continue
        out.append({
            "corpus": "shared",
            "base": name,
            "label": "shared/" + name,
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


def dep_order(cases, corpus):
    need = set()

    def mark(name):
        if name in need:
            return
        need.add(name)
        for dep in LIB_DEPS.get(name, []):
            mark(dep)

    for c in cases:
        if c["corpus"] == corpus:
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


def build_deps(tmp, bin_path, flags, mode, order):
    d = os.path.join(tmp, mode.strip("-") + "deps")
    os.makedirs(d, exist_ok=True)
    built = {}
    for name in order:
        src = "tests/lib/" + name + ".mortise"
        if not os.path.exists(os.path.join(COMPILER, src)):
            die("依赖库源文件缺失: " + src)
        out = os.path.join(d, name + (".o" if mode == "--obj" else ".lib"))
        argv = [bin_path, mode] + flags
        for dep in LIB_DEPS.get(name, []):
            if dep not in built:
                die("依赖库未按序构建: " + dep)
            argv += ["--lib", built[dep]]
        argv += [src, "-o", out]
        rc, _out, err = run_cmd(argv)
        if rc != 0:
            die("构建依赖失败: " + name + "；" + first_line(err))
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
    }


def section_by_name(parsed, name):
    for s in parsed["sections"]:
        if s["name"] == name:
            return s
    return None


def count_directive(text, directive):
    n = 0
    for raw in text.splitlines():
        if raw.strip().startswith(directive):
            n += 1
    return n


def check_debug_sections(parsed, kind, has_debug):
    names = [s["name"] for s in parsed["sections"]]
    by = {s["name"]: s for s in parsed["sections"] if s["name"]}
    dbg = (".debug_line", ".debug_info", ".debug_abbrev")
    rela_dbg = (".rela.debug_line", ".rela.debug_info")
    if not has_debug:
        for nm in dbg + rela_dbg:
            if nm in by:
                return "-g 未出现在输入，产物含 " + nm
        return ""
    for nm in dbg:
        if nm not in by:
            return "缺少节 " + nm
        sec = by[nm]
        if sec["type"] != 1 or sec["size"] == 0 or sec["body"] is None:
            return nm + " 内容为空或类型不符"
        if sec["addr"] != 0:
            return nm + " sh_addr 非 0"
        if len(sec["body"]) < 6:
            return nm + " 长度不足"
        if nm in (".debug_line", ".debug_info"):
            ver = struct.unpack_from("<H", sec["body"], 4)[0]
            if ver != 4:
                return nm + " 版本非 4（" + str(ver) + "）"
            if nm == ".debug_line":
                unit_len = struct.unpack_from("<I", sec["body"], 0)[0]
                if unit_len + 4 != len(sec["body"]):
                    return ".debug_line unit_length 与节长不符"
            else:
                unit_len = struct.unpack_from("<I", sec["body"], 0)[0]
                if unit_len + 4 != len(sec["body"]):
                    return ".debug_info unit_length 与节长不符"
    if kind == "obj":
        for nm in rela_dbg:
            if nm not in by:
                return "缺少节 " + nm
            sec = by[nm]
            if sec["type"] != 4 or sec["entsize"] != 24 or sec["size"] % 24 != 0 or sec["body"] is None:
                return nm + " 类型或条目尺寸不符"
            if sec["addr"] != 0:
                return nm + " sh_addr 非 0"
            target = ".debug_line" if nm == ".rela.debug_line" else ".debug_info"
            if sec["info"] != by[target]["index"]:
                return nm + " sh_info 非 " + target
            symtab = by.get(".symtab")
            if symtab is None or sec["link"] != symtab["index"]:
                return nm + " sh_link 非 .symtab"
    else:
        for nm in rela_dbg:
            if nm in by:
                return "非 ET_REL 产物含 " + nm
    return ""


def check_structure(parsed, kind, has_debug):
    if parsed is None:
        return "ELF 解析失败"
    want_type = {"exec": 2, "obj": 1, "shared": 3}[kind]
    if parsed["type"] != want_type:
        return "e_type 非 " + {2: "ET_EXEC", 1: "ET_REL", 3: "ET_DYN"}[want_type]
    if kind in ("obj", "shared"):
        if parsed["phoff"] != 0 or parsed["phnum"] != 0:
            return "ET_REL/ET_DYN 含程序头"
    if kind == "shared" and parsed["entry"] != 0:
        return "ET_DYN 入口非 0"
    err = check_debug_sections(parsed, kind, has_debug)
    if err:
        return err
    if kind == "obj":
        if ".mortise" not in [s["name"] for s in parsed["sections"]]:
            return "缺少 .mortise 段"
        for s in parsed["sections"]:
            if s["addr"] != 0:
                return "ET_REL 节地址非 0"
    return ""


def debug_stats(parsed, raw_len):
    by = {s["name"]: s for s in parsed["sections"] if s["name"]}
    def sz(nm):
        s = by.get(nm)
        return s["size"] if s is not None else 0
    rl = by.get(".rela.debug_line")
    ri = by.get(".rela.debug_info")
    return {
        "bytes": raw_len,
        "sections": len(parsed["sections"]),
        "line": sz(".debug_line"),
        "info": sz(".debug_info"),
        "abbrev": sz(".debug_abbrev"),
        "rel_line": (rl["size"] // 24) if rl is not None else 0,
        "rel_info": (ri["size"] // 24) if ri is not None else 0,
    }


def mode_args(kind):
    if kind == "obj":
        return "--obj", "--obj"
    if kind == "shared":
        return "--shared", "--shared"
    return "--elf", ""


def run_case(idx, case, args, built_obj, built_shared, tmp, flags):
    kind = case["corpus"]
    label = case["label"]
    base = os.path.join(tmp, "c%03d" % idx)
    asm_path = base + ".s"
    oracle_path = base + ".oracle"
    impl_path = base + ".impl"
    impl_stdin_path = base + ".stdin"
    c_mode, impl_mode = mode_args(kind)
    libs = []
    for lib in case["libs"]:
        pool = built_shared if kind == "shared" else built_obj
        if lib not in pool:
            return {"status": "fail", "label": label, "corpus": kind, "stats": None, "lines": ["FAIL " + label + "：缺少依赖库 " + lib]}
        libs.append(pool[lib])
    expect_debug = None

    def c_argv(mode, out):
        argv = [args.bin_path, mode] + DBG_FLAGS + flags
        for lib in libs:
            argv += ["--lib", lib]
        argv += [case["rel"], "-o", out]
        return argv

    rce, _oe, ee = run_cmd(c_argv("--emit", asm_path))
    rct, _ot, et = run_cmd(c_argv(c_mode, oracle_path))
    if rce != 0 or rct != 0:
        if kind == "obj" and case["base"] in NEGATIVE_CASES and rce != 0 and rct != 0:
            return {"status": "skip", "label": label, "corpus": kind, "stats": None, "lines": ["SKIP " + label + "：C 拒绝负例（emit=" + str(rce) + " " + c_mode + "=" + str(rct) + "）；" + (first_line(ee) or first_line(et))]}
        return {"status": "fail", "label": label, "corpus": kind, "stats": None, "lines": ["FAIL " + label + "：C -g 失败（emit=" + str(rce) + " " + c_mode + "=" + str(rct) + "）；" + (first_line(ee) or first_line(et))]}
    if not os.path.exists(asm_path) or not os.path.exists(oracle_path):
        return {"status": "fail", "label": label, "corpus": kind, "stats": None, "lines": ["FAIL " + label + "：C 未写出汇编或产物"]}
    asm_bytes = open(asm_path, "rb").read()
    oracle = open(oracle_path, "rb").read()
    text = asm_bytes.decode("utf-8", "replace")
    has_debug = count_directive(text, ".loc ") > 0
    locs = count_directive(text, ".loc ")
    op = parse_elf(oracle)
    if op is None:
        return {"status": "fail", "label": label, "corpus": kind, "stats": None, "lines": ["FAIL " + label + "：oracle ELF 解析失败"]}

    argv_file = [args.impl_path] + ([impl_mode] if impl_mode else []) + [asm_path, "-o", impl_path]
    argv_stdin = [args.impl_path] + ([impl_mode] if impl_mode else []) + ["-o", impl_stdin_path]
    r_file = run_cmd(argv_file)
    r_stdin = run_cmd(argv_stdin, input_bytes=asm_bytes)
    lines = []
    impl_data = None
    for mode, r, path in (("文件", r_file, impl_path), ("stdin", r_stdin, impl_stdin_path)):
        rc, _ro, rerr = r
        if rc != 0:
            reason = first_line(rerr) or ("退出码 " + str(rc))
            lines.append("FAIL " + label + " [" + mode + "]：impl 失败；" + reason)
            return {"status": "fail", "label": label, "corpus": kind, "stats": None, "lines": lines}
        if not os.path.exists(path):
            lines.append("FAIL " + label + " [" + mode + "]：impl 未写出产物")
            return {"status": "fail", "label": label, "corpus": kind, "stats": None, "lines": lines}
        data = open(path, "rb").read()
        if mode == "文件":
            impl_data = data
        if data == oracle:
            continue
        off = first_diff(oracle, data)
        if len(data) != len(oracle):
            lines.append("FAIL " + label + " [" + mode + "]：长度不同 oracle=" + str(len(oracle)) + " impl=" + str(len(data)) + "（首个差异偏移 " + str(off) + "）")
        else:
            lines.append("FAIL " + label + " [" + mode + "]：首个差异字节 " + str(off) + "（0x" + format(off, "x") + "）oracle=0x" + format(oracle[off], "02x") + " impl=0x" + format(data[off], "02x"))
        if off < min(len(oracle), len(data)):
            lines.append("  oracle[" + str(max(0, off - 8)) + ":" + str(off + 8) + "]=" + hex_context(oracle, off))
            lines.append("  impl  [" + str(max(0, off - 8)) + ":" + str(off + 8) + "]=" + hex_context(data, off))
    if lines:
        return {"status": "fail", "label": label, "corpus": kind, "stats": None, "lines": lines}

    ip = parse_elf(impl_data)
    err = check_structure(op, kind, has_debug) or check_structure(ip, kind, has_debug)
    if err:
        return {"status": "fail", "label": label, "corpus": kind, "stats": None, "lines": ["FAIL " + label + "：结构检查；" + err]}
    stats = debug_stats(op, len(oracle))
    stats["locs"] = locs
    return {"status": "pass", "label": label, "corpus": kind, "stats": stats, "lines": []}


def pass_line(label, stats):
    return "PASS " + label + "：文件/stdin 逐字节一致 " + str(stats["bytes"]) + " B；.debug_line " + str(stats["line"]) + " B；.debug_info " + str(stats["info"]) + " B；.debug_abbrev " + str(stats["abbrev"]) + " B；.rela.debug_line " + str(stats["rel_line"]) + "；.rela.debug_info " + str(stats["rel_info"]) + "；.loc " + str(stats["locs"])


def cmd_inventory(args):
    selected = select_cases(args)
    flags = [] if args.default else ACTIVE_FLAGS
    print("后端选项：" + ("默认（GC / 优化 / ICF 开启）" if not flags else " ".join(flags)) + " -g")
    counts = {}
    for c in selected:
        counts[c["corpus"]] = counts.get(c["corpus"], 0) + 1
    parts = []
    if "exec" in counts:
        parts.append("exec tests/codegen " + str(counts["exec"]))
    if "obj" in counts:
        neg = sum(1 for c in selected if c["corpus"] == "obj" and c["base"] in NEGATIVE_CASES)
        parts.append("obj tests/lib " + str(counts["obj"]) + "（含 " + str(neg) + " 个 C 拒绝负例）")
    if "shared" in counts:
        parts.append("shared tests/lib+tests/libmeta " + str(counts["shared"]))
    print("语料：" + "；".join(parts) + "；合计 " + str(len(selected)))
    for corpus, mode in (("obj", "--obj"), ("shared", "--shared")):
        order = dep_order(selected, corpus)
        if order:
            print("依赖 " + corpus + "：" + str(len(order)) + " 个（C " + mode + " 拓扑序）")
    print("-g 覆盖：.debug_line（DWARF v4，64 位地址）、.debug_info（最小 CU）、.debug_abbrev；")
    print("           ET_REL 另有 .rela.debug_line/.rela.debug_info；ELF 产物逐字节比较")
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
    print("后端选项：" + ("默认（GC / 优化 / ICF 开启）" if not flags else " ".join(flags)) + " -g")
    tmp = tempfile.mkdtemp(prefix="selfhost-debug-diff-")
    print("临时目录：" + tmp)
    try:
        built_obj = build_deps(tmp, args.bin_path, flags, "--obj", dep_order(selected, "obj"))
        built_shared = build_deps(tmp, args.bin_path, flags, "--shared", dep_order(selected, "shared"))
        jobs = max(1, args.jobs)
        if jobs == 1:
            results = [run_case(i, c, args, built_obj, built_shared, tmp, flags) for i, c in enumerate(selected)]
        else:
            with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
                results = list(ex.map(lambda p: run_case(p[0], p[1], args, built_obj, built_shared, tmp, flags), enumerate(selected)))
        raw = fail = skip = 0
        total_positive = 0
        by_corpus = {}
        agg = {"bytes": 0, "sections": 0, "line": 0, "info": 0, "abbrev": 0, "rel_line": 0, "rel_info": 0, "locs": 0}
        for res in results:
            corpus = res["corpus"]
            if res["status"] == "skip":
                skip += 1
                by_corpus.setdefault(corpus, {"pos": 0, "ok": 0, "skip": 0, "fail": 0})["skip"] += 1
                for ln in res["lines"]:
                    print(ln)
                continue
            total_positive += 1
            by_corpus.setdefault(corpus, {"pos": 0, "ok": 0, "skip": 0, "fail": 0})["pos"] += 1
            if res["status"] == "fail":
                fail += 1
                by_corpus[corpus]["fail"] += 1
                for ln in res["lines"]:
                    print(ln)
                continue
            raw += 1
            by_corpus[corpus]["ok"] += 1
            stats = res["stats"]
            for key in ("bytes", "sections", "line", "info", "abbrev", "rel_line", "rel_info", "locs"):
                agg[key] += stats[key]
            print(pass_line(res["label"], stats))
        all_ok = fail == 0 and raw == total_positive
        parts = []
        for c in CORPORA:
            if c in by_corpus:
                v = by_corpus[c]
                parts.append(c + " " + str(v["ok"]) + "/" + str(v["pos"]))
        print("比对结果(debug)：语料 " + str(len(selected)) + "；正例 " + str(total_positive) + "；原始字节 " + str(raw) + "/" + str(total_positive) + "；差异 " + str(fail) + "；跳过 " + str(skip))
        if parts:
            print("分语料：" + "；".join(parts))
        if raw > 0:
            print("调试合计（oracle）：对象 " + str(raw) + "；字节 " + str(agg["bytes"]) + "；节头 " + str(agg["sections"]) + "；.loc 行 " + str(agg["locs"]) + "；.debug_line " + str(agg["line"]) + " B；.debug_info " + str(agg["info"]) + " B；.debug_abbrev " + str(agg["abbrev"]) + " B；.rela.debug_line " + str(agg["rel_line"]) + " 条；.rela.debug_info " + str(agg["rel_info"]) + " 条")
        if args.keep or not all_ok:
            print("保留临时目录：" + tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
        return 0 if all_ok else 1
    finally:
        pass


def main():
    ap = argparse.ArgumentParser(description="自持汇编器 / -g DWARF 写入对拍")
    ap.add_argument("--inventory", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl", default=DEFAULT_IMPL)
    ap.add_argument("--bin", default=BIN)
    ap.add_argument("--only", help="逗号分隔的夹具名（如 exec/ret0 或唯一短名）")
    ap.add_argument("--corpus", help="语料：exec,obj,shared（默认全部）")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--jobs", type=int, default=4, help="并发夹具数（默认 4）")
    ap.add_argument("--default", action="store_true", help="默认后端选项（GC / 优化 / ICF 开启）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    args = ap.parse_args()
    args.bin_path = resolve_tool(args.bin, BIN)
    args.impl_path = resolve_tool(args.impl, DEFAULT_IMPL)
    if args.check:
        return cmd_check(args)
    return cmd_inventory(args)


if __name__ == "__main__":
    sys.exit(main())
