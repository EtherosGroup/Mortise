#!/usr/bin/env python3
"""阶段 C3 对拍：自持汇编器 / ELF 写入（ET_REL --obj）

oracle：
    build/mortisec --obj  --no-gc --no-opt --no-icf [--lib dep.o ...] <src> -o <tmp>/oracle.o
    build/mortisec --emit --no-gc --no-opt --no-icf [--lib dep.o ...] <src> -o <tmp>/x.s
impl：
    build/selfhost-elf --obj <tmp>/x.s -o <tmp>/impl.o
    build/selfhost-elf --obj -o <tmp>/impl-stdin.o          stdin 模式
比较：ET_REL 逐字节；覆盖节头、.symtab/.strtab/.shstrtab、.rela.*、.mortise 元数据段
      另解析 oracle 结构，累计节头 / 符号 / 重定位 / 元数据字节数
语料：compiler/tests/lib/*.mortise 78 个（正例 73，C --emit/--obj 拒绝的负例 5）
依赖：库对象由 C 版 --obj 按 import 拓扑序构建到临时目录，目标按直接依赖传 --lib

用法：
    python3 tests/tools/selfhost-obj-diff.py --inventory
    python3 tests/tools/selfhost-obj-diff.py --check --impl build/selfhost-elf
    python3 tests/tools/selfhost-obj-diff.py --check --only lib_math,app_libmath --keep
    python3 tests/tools/selfhost-obj-diff.py --check --default         默认 GC / 优化 / ICF

退出码：0 全一致 / 1 有差异 / 2 用法或环境错误
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COMPILER = os.path.abspath(os.path.join(HERE, "..", ".."))
BIN = os.path.join(COMPILER, "build", "mortisec")
DEFAULT_IMPL = os.path.join(COMPILER, "build", "selfhost-elf")

FLAGS = ["--no-gc", "--no-opt", "--no-icf"]
ACTIVE_FLAGS = list(FLAGS)

# 库单元直接依赖，与 selfhost-check-diff.py 同源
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

# 用例 -> 命令行直接给的库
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

# 负例夹具：C --emit/--obj 预期拒绝，不进入字节对照
NEGATIVE_CASES = {
    "consume_bad_ns",
    "consume_iface_impl",
    "consume_member_self",
    "consume_missing_member",
    "consume_unknown_annot",
}


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def run_cmd(argv, timeout=120):
    try:
        p = subprocess.run(argv, capture_output=True, cwd=COMPILER, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except FileNotFoundError:
        die("找不到可执行文件: " + argv[0])
    except subprocess.TimeoutExpired:
        return "timeout", b"", b"\xe8\xb6\x85\xe6\x97\xb6"


def first_line(stderr):
    text = stderr.decode("utf-8", "replace").strip()
    if not text:
        return ""
    return text.splitlines()[0][:200]


def cases():
    d = os.path.join(COMPILER, "tests", "lib")
    out = []
    for fn in sorted(os.listdir(d)):
        if not fn.endswith(".mortise"):
            continue
        name = fn[: -len(".mortise")]
        out.append((name, "tests/lib/" + fn))
    return out


def lib_build_order():
    order = []
    seen = set()

    def visit(name):
        if name in seen:
            return
        seen.add(name)
        for dep in LIB_DEPS.get(name, []):
            visit(dep)
        order.append(name)

    for name in LIB_DEPS:
        visit(name)
    return order


def direct_libs(name):
    if name in LIB_CASE_LIBS:
        return LIB_CASE_LIBS[name]
    if name in LIB_DEPS:
        return LIB_DEPS[name]
    if name.startswith("consume_"):
        return ["lib_math"]
    return []


def build_lib_objects(tmp):
    d = os.path.join(tmp, "libobjs")
    os.makedirs(d, exist_ok=True)
    built = {}
    for name in lib_build_order():
        src = "tests/lib/" + name + ".mortise"
        out = os.path.join(d, name + ".o")
        argv = [BIN, "--obj"] + ACTIVE_FLAGS
        for dep in LIB_DEPS.get(name, []):
            if dep not in built:
                die("依赖库对象未构建: " + dep)
            argv += ["--lib", built[dep]]
        argv += [src, "-o", out]
        rc, out_b, err_b = run_cmd(argv)
        if rc != 0:
            die("构建库对象失败: " + name + "；" + first_line(err_b))
        built[name] = out
    return built


def library_flags(name, built):
    argv = []
    for lib in direct_libs(name):
        if lib not in built:
            die("缺少直接依赖库对象: " + lib)
        argv += ["--lib", built[lib]]
    return argv


def impl_path(value):
    raw = value if value else DEFAULT_IMPL
    if os.path.isabs(raw):
        return os.path.abspath(raw)
    for cand in (os.path.abspath(raw), os.path.join(COMPILER, raw)):
        if os.path.exists(cand):
            return cand
    return os.path.abspath(raw)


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


def parse_elf(data):
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return None
    e_type, _e_machine = struct.unpack_from("<HH", data, 16)
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = struct.unpack_from(
        "<HHHHH", data, 54
    )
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
    for ent in raw:
        nm = name_at(ent[0])
        sh_type = ent[1]
        off, size = ent[4], ent[5]
        body = None
        if sh_type != 8 and off <= len(data) and size <= len(data) - off:
            body = data[off:off + size]
        sections.append({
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
    names = [s["name"] for s in sections]
    syms = 0
    relocs = 0
    for s in sections:
        if s["name"] == ".symtab":
            syms += s["size"] // 24
        if s["type"] == 4:
            relocs += s["size"] // 24
    meta = None
    for s in sections:
        if s["name"] == ".mortise":
            meta = s["body"] if s["body"] is not None else b""
            break
    return {
        "type": e_type,
        "phoff": e_phoff,
        "phnum": e_phnum,
        "sections": sections,
        "names": names,
        "syms": syms,
        "relocs": relocs,
        "meta": meta,
    }


def check_structure(parsed):
    if parsed is None:
        return "ELF 解析失败"
    if parsed["type"] != 1:
        return "e_type 非 ET_REL"
    if parsed["phoff"] != 0 or parsed["phnum"] != 0:
        return "ET_REL 含程序头"
    if parsed["meta"] is None:
        return "缺少 .mortise 段"
    if any(s["addr"] != 0 for s in parsed["sections"]):
        return "ET_REL 节地址非 0"
    return ""


def select_cases(args):
    all_cases = cases()
    by_name = {n: rel for n, rel in all_cases}
    if args.only:
        want = [x.strip().removesuffix(".mortise") for x in args.only.split(",") if x.strip()]
        unknown = [x for x in want if x not in by_name]
        if unknown:
            die("未知夹具: " + " ".join(unknown))
        selected = [(n, by_name[n]) for n in want]
    else:
        selected = all_cases
    if args.limit:
        selected = selected[: args.limit]
    return selected


def prepare(tmp):
    return build_lib_objects(tmp)


def classify_case(name, rel, built, tmp):
    libargs = library_flags(name, built)
    asm_path = os.path.join(tmp, name + ".s")
    obj_path = os.path.join(tmp, name + ".oracle.o")
    emit_argv = [BIN, "--emit"] + ACTIVE_FLAGS + libargs + [rel, "-o", asm_path]
    obj_argv = [BIN, "--obj"] + ACTIVE_FLAGS + libargs + [rel, "-o", obj_path]
    rce, _oe, ee = run_cmd(emit_argv)
    rco, _oo, eo = run_cmd(obj_argv)
    return rce, ee, rco, eo, asm_path, obj_path


def backend_label():
    if not ACTIVE_FLAGS:
        return "默认（GC / 优化 / ICF 开启）"
    return " ".join(ACTIVE_FLAGS)


def cmd_inventory(args):
    selected = select_cases(args)
    print("后端选项：" + backend_label())
    tmp = tempfile.mkdtemp(prefix="selfhost-obj-inv-")
    try:
        built = prepare(tmp)
        pos = 0
        neg = []
        for name, rel in selected:
            rce, ee, rco, eo, _asm, _obj = classify_case(name, rel, built, tmp)
            if rce == 0 and rco == 0:
                pos += 1
            else:
                reason = first_line(ee) or first_line(eo)
                neg.append((name, rce, rco, reason))
        print("语料：compiler/tests/lib/*.mortise " + str(len(selected)))
        print("正例（C --emit/--obj 成功）：" + str(pos))
        print("负例（C --emit/--obj 拒绝）：" + str(len(neg)))
        for name, rce, rco, reason in neg:
            print("  " + name + "（emit=" + str(rce) + " obj=" + str(rco) + "）：" + reason)
        print("依赖库对象：" + str(len(built)) + " 个")
    finally:
        if not args.keep:
            shutil.rmtree(tmp, ignore_errors=True)
        else:
            print("保留临时目录：" + tmp)
    return 0


def cmd_check(args):
    if not os.path.exists(BIN):
        die("找不到 C 编译器: " + BIN)
    impl = impl_path(args.impl)
    if not os.path.exists(impl):
        die("找不到实现: " + impl)

    selected = select_cases(args)
    print("后端选项：" + backend_label())
    positive_expected = sum(1 for name, _rel in selected if name not in NEGATIVE_CASES)
    tmp = tempfile.mkdtemp(prefix="selfhost-obj-diff-")
    try:
        built = prepare(tmp)
        ok = 0
        file_ok = 0
        stdin_ok = 0
        skipped = 0
        diff_count = 0
        aggregate = {
            "bytes": 0,
            "sections": 0,
            "symbols": 0,
            "relocs": 0,
            "meta": 0,
            "names": {},
        }
        print("临时目录：" + tmp)
        for name, rel in selected:
            rce, ee, rco, eo, asm_path, oracle_obj = classify_case(name, rel, built, tmp)
            if name in NEGATIVE_CASES:
                if rce != 0 and rco != 0:
                    skipped += 1
                    reason = first_line(ee) or first_line(eo)
                    print("SKIP " + name + "：C 拒绝负例（emit=" + str(rce) + " obj=" + str(rco) + "）；" + reason)
                    continue
                diff_count += 1
                print("FAIL " + name + "：负例夹具通过 C --emit/--obj")
                continue
            if rce != 0 or rco != 0:
                diff_count += 1
                print("FAIL " + name + "：C --emit/--obj 失败（emit=" + str(rce) + " obj=" + str(rco) + "）；" + (first_line(ee) or first_line(eo)))
                continue
            if not os.path.exists(asm_path) or not os.path.exists(oracle_obj):
                diff_count += 1
                print("FAIL " + name + "：C 未写出汇编或目标文件")
                continue
            asm_bytes = open(asm_path, "rb").read()
            oracle = open(oracle_obj, "rb").read()

            impl_obj = os.path.join(tmp, name + ".impl.o")
            impl_stdin_obj = os.path.join(tmp, name + ".stdin.o")
            r_file = run_cmd_impl(impl, ["--obj", asm_path, "-o", impl_obj])
            r_stdin = run_cmd_impl(impl, ["--obj", "-o", impl_stdin_obj], asm_bytes)
            file_good = False
            stdin_good = False
            for label, r, out_path in (("文件", r_file, impl_obj), ("stdin", r_stdin, impl_stdin_obj)):
                if r.returncode != 0:
                    reason = first_line(r.stderr) or "退出码 " + str(r.returncode)
                    print("FAIL " + name + " [" + label + "]：impl 失败；" + reason)
                    diff_count += 1
                    continue
                if not os.path.exists(out_path):
                    print("FAIL " + name + " [" + label + "]：impl 未写出目标文件")
                    diff_count += 1
                    continue
                data = open(out_path, "rb").read()
                off, differs = first_diff(oracle, data)
                if not differs:
                    if label == "文件":
                        file_good = True
                    else:
                        stdin_good = True
                    continue
                diff_count += 1
                if len(data) != len(oracle):
                    print("FAIL " + name + " [" + label + "]：长度不同 oracle=" + str(len(oracle)) + " impl=" + str(len(data)) + "（首个差异偏移 " + str(off) + "）")
                else:
                    print("FAIL " + name + " [" + label + "]：首个差异字节 " + str(off) + "（0x" + format(off, "x") + "）oracle=0x" + format(oracle[off], "02x") + " impl=0x" + format(data[off], "02x"))
                if off < min(len(oracle), len(data)):
                    print("  oracle[" + str(max(0, off - 8)) + ":" + str(off + 8) + "]=" + hex_context(oracle, off))
                    print("  impl  [" + str(max(0, off - 8)) + ":" + str(off + 8) + "]=" + hex_context(data, off))
                om = parse_elf(oracle)
                im = parse_elf(data)
                if om is not None and im is not None and om["meta"] is not None and im["meta"] is not None and om["meta"] != im["meta"]:
                    mo, _md = first_diff(om["meta"], im["meta"])
                    print("  .mortise 首个差异字节 " + str(mo) + "（oracle=" + str(len(om["meta"])) + " impl=" + str(len(im["meta"])) + "）")
            if file_good:
                file_ok += 1
            if stdin_good:
                stdin_ok += 1
            if not (file_good and stdin_good):
                continue
            op = parse_elf(oracle)
            ip = parse_elf(open(impl_obj, "rb").read())
            err = check_structure(op) or check_structure(ip)
            if err:
                diff_count += 1
                print("FAIL " + name + "：结构检查；" + err)
                continue
            assert op is not None and ip is not None
            if op["meta"] != ip["meta"]:
                diff_count += 1
                print("FAIL " + name + "：.mortise 段与 oracle 不一致")
                continue
            ok += 1
            aggregate["bytes"] += len(oracle)
            aggregate["sections"] += len(op["sections"])
            aggregate["symbols"] += op["syms"]
            aggregate["relocs"] += op["relocs"]
            aggregate["meta"] += len(op["meta"] or b"")
            for nm in op["names"]:
                if nm:
                    aggregate["names"][nm] = aggregate["names"].get(nm, 0) + 1
            print("PASS " + name + "：文件/stdin 逐字节一致 " + str(len(oracle)) + " B；符号 " + str(op["syms"]) + "；重定位 " + str(op["relocs"]) + "；.mortise " + str(len(op["meta"] or b"")) + " B")
        total = positive_expected
        print("比对结果(obj)：语料 " + str(len(selected)) + "；正例 " + str(ok) + "/" + str(total) + " 通过；C 拒绝 " + str(skipped) + "（负例）；文件 " + str(file_ok) + "/" + str(total) + "；stdin " + str(stdin_ok) + "/" + str(total) + "；差异 " + str(diff_count))
        if ok > 0:
            print("结构合计（oracle）：对象 " + str(ok) + "；字节 " + str(aggregate["bytes"]) + "；节头 " + str(aggregate["sections"]) + "；符号 " + str(aggregate["symbols"]) + "；重定位 " + str(aggregate["relocs"]) + "；.mortise " + str(aggregate["meta"]) + " B")
            if aggregate["names"]:
                print("节名覆盖：" + "；".join(nm + " " + str(cnt) for nm, cnt in sorted(aggregate["names"].items())))
        all_ok = diff_count == 0
        if args.keep or not all_ok:
            print("保留临时目录：" + tmp)
        return 0 if all_ok else 1
    finally:
        if not args.keep and locals().get("all_ok", False):
            shutil.rmtree(tmp, ignore_errors=True)


def run_cmd_impl(impl, args, stdin_bytes=None):
    try:
        return subprocess.run([impl] + args, input=stdin_bytes, capture_output=True, cwd=COMPILER, timeout=120)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([impl] + args, 124, b"", b"timeout")


def main():
    ap = argparse.ArgumentParser(description="自持汇编器 / ET_REL 写入对拍")
    ap.add_argument("--inventory", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl", default=DEFAULT_IMPL)
    ap.add_argument("--only", help="逗号分隔的夹具名，.mortise 后缀可选")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    ap.add_argument("--default", action="store_true", help="默认后端选项（GC / 优化 / ICF 开启）")
    args = ap.parse_args()

    global ACTIVE_FLAGS
    if args.default:
        ACTIVE_FLAGS = []
    if args.check:
        return cmd_check(args)
    return cmd_inventory(args)


if __name__ == "__main__":
    sys.exit(main())
