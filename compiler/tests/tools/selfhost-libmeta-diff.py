#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""selfhost-libmeta-diff.py —— .mortise 元数据读取与行解析对拍

用法:
  cd compiler
  python3 tests/tools/selfhost-libmeta-diff.py --record
  python3 tests/tools/selfhost-libmeta-diff.py --check --impl build/selfhost-libmeta

选项:
  --record             按依赖顺序用 mortisec --obj 构语料并录 oracle 输出
  --check              运行自举读取器并与已录 oracle 比对
  --impl PATH          自举读取器可执行文件（--check 必填）
  --compiler PATH      oracle 编译器（默认 compiler/build/mortisec）
  --outdir DIR         语料对象与录制输出目录（默认 /tmp/selfhost-libmeta-oracle）
  --only STEMS         逗号分隔的夹具名单（带不带 .mortise 均可）
  --limit N            最多选取 N 个夹具
  --verbose            逐夹具打印结果

对照口径:
  oracle = readelf -p .mortise <obj> 的逐行文本；另用 Python 读 ELF 取原始 .mortise
  字节复核 readelf 结果（不一致按环境错误报告）
  --dump 输出按行打印节内容（NUL 换行），与 readelf 行文本逐字节比对
  --summary 输出记录计数与头/路径/依赖摘要，与 Python 按 C 版 lib.c 口径推导的摘要逐字节比对
  语料 = compiler/tests/lib/lib_*.mortise 中有 library namespace 的库单元
        + compiler/tests/libmeta/*.mortise（calign / fsec / var / exp / ext /
          eninit / ann / aparam / aext / cgopt 覆盖库）
        + compiler/tests/static/lib/lib_*.mortise（smth 静态方法覆盖库）
        + stdlib/mortise/arch/x86_64.mortise（asmfn 覆盖库）
  构建按 import 直接依赖传 --lib，传递依赖经 --libdir 解析

退出码:
  0 全部通过
  1 存在差异
  2 用法或环境错误
"""

import argparse
import os
import re
import struct
import subprocess
import sys
import time
from pathlib import Path

COMPILER = Path(__file__).resolve().parents[2]
REPO = Path(__file__).resolve().parents[3]
LIB_DIR = COMPILER / "tests" / "lib"
LM_DIR = COMPILER / "tests" / "libmeta"
STATIC_LIB_DIR = COMPILER / "tests" / "static" / "lib"
# 无对应源码夹具的 ABI 5 行覆盖：stdlib 的 asm/asmVoid 内建声明库（asmfn 行）
EXTRA_UNITS = [REPO / "stdlib" / "mortise" / "arch" / "x86_64.mortise"]
# 夹具 -> 额外构建选项（cgopt 行覆盖）
BUILD_FLAGS = {"lib_cover_bounds": ["--bounds-check"]}

KIND_ORDER = [
    "header",
    "eninit",
    "cgopt",
    "path",
    "unit",
    "dep",
    "fn",
    "asmfn",
    "var",
    "ext",
    "exp",
    "cls",
    "fld",
    "mth",
    "smth",
    "param",
    "vtb",
    "impl",
    "enumc",
    "calign",
    "fsec",
    "gparams",
    "ann",
    "aparam",
    "aext",
    "unknown",
]

CMD_KIND = {
    b"MORTISE": "header",
    b"eninit": "eninit",
    b"cgopt": "cgopt",
    b"path": "path",
    b"unit": "unit",
    b"dep": "dep",
    b"fn": "fn",
    b"asmfn": "asmfn",
    b"var": "var",
    b"ext": "ext",
    b"exp": "exp",
    b"cls": "cls",
    b"fld": "fld",
    b"mth": "mth",
    b"smth": "smth",
    b"param": "param",
    b"vtb": "vtb",
    b"impl": "impl",
    b"enumc": "enumc",
    b"calign": "calign",
    b"fsec": "fsec",
    b"gparams": "gparams",
    b"ann": "ann",
    b"aparam": "aparam",
    b"aext": "aext",
}


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def resolve_exe(value, default=None):
    raw = value if value else default
    if not raw:
        return None
    q = Path(raw)
    candidates = []
    if q.is_absolute():
        candidates.append(q)
    else:
        candidates.append(Path.cwd() / q)
        candidates.append(COMPILER / q)
    for c in candidates:
        if c.is_file():
            return c.resolve()
    return None


class Source:
    def __init__(self, path, canon, imports):
        self.path = path
        self.stem = path.stem
        self.canon = canon
        self.imports = imports

    def rel(self):
        return os.path.relpath(str(self.path), str(COMPILER))


def discover():
    """扫描库夹具；返回 (源列表, 跳过列表)"""
    sources = []
    skipped = []

    def add(p, note_skip):
        text = p.read_text(encoding="utf-8")
        m_ns = re.search(r"^library\s+namespace\s+(\w+)\s*;", text, re.M)
        if not m_ns:
            if note_skip:
                skipped.append((p.name, "非库单元（无 library namespace）"))
            return
        m_pkg = re.search(r"^package\s+([\w.]+)\s*;", text, re.M)
        canon = ((m_pkg.group(1) + ".") if m_pkg else "") + m_ns.group(1)
        imports = re.findall(r"^import\s+([\w.]+)::", text, re.M)
        sources.append(Source(p, canon, imports))

    for p in sorted(LIB_DIR.glob("lib_*.mortise")):
        add(p, True)
    if LM_DIR.is_dir():
        for p in sorted(LM_DIR.glob("*.mortise")):
            add(p, True)
    if STATIC_LIB_DIR.is_dir():
        for p in sorted(STATIC_LIB_DIR.glob("lib_*.mortise")):
            add(p, False)
    for p in EXTRA_UNITS:
        if p.is_file():
            add(p, False)
    return sources, skipped


def select(sources, only, limit):
    if only:
        want = set()
        for name in only:
            stem = name[:-8] if name.endswith(".mortise") else name
            want.add(stem)
        known = {s.stem for s in sources}
        unknown = want - known
        if unknown:
            die("未知夹具: " + ", ".join(sorted(unknown)))
        picked = [s for s in sources if s.stem in want]
    else:
        picked = list(sources)
    if limit and limit > 0:
        picked = picked[:limit]
    if not picked:
        die("语料为空")
    return picked


def run_cmd(cmd, cwd, timeout=120, verbose=False):
    if verbose:
        print("运行  " + " ".join(cmd))
    try:
        p = subprocess.run(
            cmd,
            cwd=str(cwd),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
        return p.returncode, p.stdout, p.stderr
    except FileNotFoundError:
        die("找不到可执行文件: " + cmd[0])
    except subprocess.TimeoutExpired:
        return "timeout", b"", "超时".encode("utf-8")


def build_corpus(picked, sources, objdir, compiler, verbose=False):
    """按 import 直接依赖拓扑构建对象；返回 stem -> 对象路径"""
    canon_map = {s.canon: s for s in sources}
    by_stem = {s.stem: s for s in sources}
    built = {}
    state = {}

    def build_one(src):
        if src.stem in built:
            return
        st = state.get(src.stem, 0)
        if st == 1:
            die("夹具依赖环: " + src.stem)
        state[src.stem] = 1
        deps = []
        for imp in src.imports:
            dep = canon_map.get(imp)
            if dep is None:
                die("import 无对应库夹具: " + src.stem + " -> " + imp)
            if dep.stem == src.stem:
                continue
            build_one(dep)
            deps.append(dep)
        # 去重保序
        seen = set()
        uniq = []
        for d in deps:
            if d.stem in seen:
                continue
            seen.add(d.stem)
            uniq.append(d)
        obj = objdir / (src.stem + ".o")
        cmd = [str(compiler), "--obj"] + BUILD_FLAGS.get(src.stem, [])
        for d in uniq:
            cmd += ["--lib", str(objdir / (d.stem + ".o"))]
        cmd += ["--libdir", str(objdir)]
        cmd += [src.rel(), "-o", str(obj)]
        rc, out, err = run_cmd(cmd, COMPILER, timeout=120, verbose=verbose)
        if rc != 0:
            die(
                "构建夹具失败: "
                + src.rel()
                + " rc="
                + str(rc)
                + "\n"
                + (err or out).decode("utf-8", "replace")
            )
        state[src.stem] = 2
        built[src.stem] = obj

    for s in picked:
        build_one(by_stem[s.stem])
    return built


def elf_section_bytes(path, name=b".mortise"):
    """独立读 ELF64 LE 节表取指定节原始字节；缺节返回 None"""
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        die("非 ELF64 little-endian 对象: " + str(path))
    (e_type,) = struct.unpack_from("<H", data, 16)
    if e_type not in (1, 3):
        die("非 ET_REL/ET_DYN 对象: " + str(path))
    (shoff,) = struct.unpack_from("<Q", data, 40)
    (shentsize, shnum, shstrndx) = struct.unpack_from("<HHH", data, 58)
    if shoff == 0 or shnum == 0 or shentsize < 64:
        die("节头表异常: " + str(path))
    if shoff > len(data) or shentsize * shnum > len(data) - shoff:
        die("节头表越界: " + str(path))
    if shstrndx >= shnum:
        die("节名表索引越界: " + str(path))
    so = shoff + shentsize * shstrndx
    (shstr_off,) = struct.unpack_from("<Q", data, so + 24)
    (shstr_sz,) = struct.unpack_from("<Q", data, so + 32)
    if shstr_off > len(data) or shstr_sz > len(data) - shstr_off:
        die("节名表越界: " + str(path))
    shstr = data[shstr_off : shstr_off + shstr_sz]
    for i in range(shnum):
        off_i = shoff + shentsize * i
        (nameoff,) = struct.unpack_from("<I", data, off_i)
        (off,) = struct.unpack_from("<Q", data, off_i + 24)
        (sz,) = struct.unpack_from("<Q", data, off_i + 32)
        if off > len(data) or sz > len(data) - off:
            continue
        if nameoff >= len(shstr):
            continue
        end = shstr.find(b"\0", nameoff)
        if end < 0:
            continue
        if shstr[nameoff:end] == name:
            return data[off : off + sz]
    return None


def raw_lines(raw):
    """按 C 版解析循环取 NUL 分隔行，遇空串终止"""
    out = []
    pos = 0
    n = len(raw)
    while pos < n and raw[pos] != 0:
        end = raw.find(b"\0", pos)
        if end < 0:
            end = n
        out.append(raw[pos:end])
        pos = end + 1
    return out


def readelf_lines(obj):
    """解析 readelf -p .mortise 的逐行文本"""
    env = dict(os.environ)
    env["LC_ALL"] = "C"
    try:
        p = subprocess.run(
            ["readelf", "--wide", "-p", ".mortise", str(obj)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            timeout=60,
        )
    except FileNotFoundError:
        die("缺少 readelf")
    if p.returncode != 0:
        die(
            "readelf 失败: "
            + str(obj)
            + "\n"
            + p.stderr.decode("utf-8", "replace")
        )
    seen = False
    lines = []
    for line in p.stdout.split(b"\n"):
        if line.startswith(b"String dump of section"):
            seen = True
            continue
        if not seen:
            continue
        m = re.match(rb"^\s*\[ *[0-9a-fA-F]+\]  (.*)$", line)
        if m:
            lines.append(m.group(1))
        elif line.strip():
            die("readelf 输出行无法解析: " + repr(line[:80]))
    if not seen:
        die("readelf 无 .mortise 节文本: " + str(obj))
    return lines


def split_toks(line):
    """按空格 / 制表符切分，空串忽略"""
    parts = re.split(rb"[ \t]+", line)
    return [p for p in parts if p != b""]


def expected_summary(lines, section_len):
    counts = {k: 0 for k in KIND_ORDER}
    abi = None
    arch = None
    endian = None
    path = None
    unit = None
    eninit = None
    bounds = 0
    deps = []
    dep_runtime = 0
    line_count = 0
    for raw in lines:
        tk = split_toks(raw)
        if not tk:
            continue
        line_count += 1
        cmd = tk[0]
        kind = CMD_KIND.get(cmd, "unknown")
        counts[kind] += 1
        if cmd == b"MORTISE":
            if len(tk) > 1:
                abi = tk[1]
            if len(tk) > 2:
                arch = tk[2]
            if len(tk) > 3:
                endian = tk[3]
        elif cmd == b"eninit":
            if len(tk) > 1:
                eninit = tk[1]
        elif cmd == b"cgopt":
            if b"bounds-check" in tk[1:]:
                bounds = 1
        elif cmd == b"path":
            v = tk[1] if len(tk) > 1 else None
            path = None if (v is None or v == b"-") else v
        elif cmd == b"unit":
            if len(tk) > 1:
                unit = tk[1]
        elif cmd == b"dep":
            v = tk[1] if len(tk) > 1 else None
            if v is None:
                pass
            elif v == b"runtime":
                dep_runtime += 1
            else:
                deps.append(v)
    def val(v):
        return v if v is not None else b"-"
    out = []
    out.append(b"section %d" % section_len)
    out.append(b"lines %d" % line_count)
    out.append(b"abi " + val(abi))
    out.append(b"arch " + val(arch))
    out.append(b"endian " + val(endian))
    out.append(b"path " + val(path))
    out.append(b"unit " + val(unit))
    out.append(b"eninit " + val(eninit))
    out.append(b"bounds-check %d" % bounds)
    out.append(b"deps %d" % len(deps))
    out.append(b"dep-runtime %d" % dep_runtime)
    for d in deps:
        out.append(b"dep-value " + d)
    for k in KIND_ORDER:
        out.append(b"kind " + k.encode() + b" " + str(counts[k]).encode())
    return b"\n".join(out) + b"\n"


def dump_bytes(lines):
    if not lines:
        return b""
    return b"".join(line + b"\n" for line in lines)


def expect_paths(outdir, stem):
    exp = Path(outdir) / "expect"
    return exp / (stem + ".dump"), exp / (stem + ".summary")


def cmd_record(args):
    compiler = resolve_exe(args.compiler, "build/mortisec")
    if compiler is None:
        die("找不到 oracle 编译器: " + (args.compiler or "build/mortisec"))
    sources, skipped = discover()
    picked = select(sources, args.only, args.limit)
    outdir = Path(args.outdir)
    objdir = outdir / "obj"
    expdir = outdir / "expect"
    objdir.mkdir(parents=True, exist_ok=True)
    expdir.mkdir(parents=True, exist_ok=True)
    started = time.time()
    built = build_corpus(picked, sources, objdir, compiler, args.verbose)
    for src in picked:
        obj = built[src.stem]
        raw = elf_section_bytes(obj)
        if raw is None:
            die("对象缺 .mortise 节: " + str(obj))
        rl = readelf_lines(obj)
        rawl = raw_lines(raw)
        if rl != rawl:
            die(
                "readelf 与原始节内容不一致: "
                + str(obj)
                + " (readelf "
                + str(len(rl))
                + " 行, raw "
                + str(len(rawl))
                + " 行)"
            )
        dp, sp = expect_paths(outdir, src.stem)
        dp.write_bytes(dump_bytes(rl))
        sp.write_bytes(expected_summary(rl, len(raw)))
        if args.verbose:
            print(
                "记录  "
                + src.stem
                + " 行 "
                + str(len(rl))
                + " 节字节 "
                + str(len(raw))
            )
    elapsed = time.time() - started
    print(
        "录制完成: "
        + str(len(picked))
        + " 个对象 -> "
        + str(outdir)
        + " 跳过 "
        + str(len(skipped))
        + " 耗时 "
        + f"{elapsed:.2f}"
        + " s"
    )
    for name, reason in skipped:
        print("  跳过 " + name + " 原因: " + reason)
    return 0


def first_diff(a, b):
    n = min(len(a), len(b))
    i = 0
    while i < n and a[i] == b[i]:
        i += 1
    line = a.count(b"\n", 0, i) + 1
    line_start = a.rfind(b"\n", 0, i) + 1
    return i, line, i - line_start


def line_bounds(data, line):
    lines = data.split(b"\n")
    if line < 1:
        line = 1
    if line > len(lines):
        line = len(lines)
    start = 0
    for k in range(line - 1):
        start += len(lines[k]) + 1
    end = start + len(lines[line - 1])
    return start, end


def clip_window(data, start, end, at, radius=60, limit=400):
    lo = max(start, at - radius)
    hi = min(end, at + radius)
    text = data[lo:hi].decode("utf-8", "replace")
    head = "..." if lo > start else ""
    tail = "..." if hi < end else ""
    if len(text) > limit:
        text = text[:limit]
        tail = tail or "..."
    return head + text + tail


def report_stream(label, oracle, impl):
    if oracle == impl:
        return
    off, line, col = first_diff(oracle, impl)
    print(
        "  "
        + label
        + " 首个差异: 第 "
        + str(line)
        + " 行 行内列 "
        + str(col)
        + " 字节 "
        + str(off)
    )
    o_start, o_end = line_bounds(oracle, line)
    i_start, i_end = line_bounds(impl, line)
    print("  oracle: " + clip_window(oracle, o_start, o_end, off))
    if i_start <= off <= i_end:
        print("  impl:   " + clip_window(impl, i_start, i_end, off))
    else:
        print("  impl:   " + clip_window(impl, i_start, i_end, i_start))
    if len(oracle) > len(impl) and oracle[: len(impl)] == impl:
        print("  oracle 更长: 多出 " + str(len(oracle) - len(impl)) + " 字节")
    elif len(impl) > len(oracle) and impl[: len(oracle)] == oracle:
        print("  impl 更长: 多出 " + str(len(impl) - len(oracle)) + " 字节")


def run_impl(impl, mode, obj, cwd):
    try:
        p = subprocess.run(
            [str(impl), mode, str(obj)],
            cwd=str(cwd),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=120,
        )
        return p.returncode, p.stdout, p.stderr
    except FileNotFoundError:
        die("找不到自举读取器: " + str(impl))
    except subprocess.TimeoutExpired:
        return "timeout", b"", "超时".encode("utf-8")


def cmd_check(args):
    if not args.impl:
        die("--check 需要 --impl")
    impl = resolve_exe(args.impl)
    if impl is None:
        die("找不到自举读取器: " + args.impl)
    sources, skipped = discover()
    picked = select(sources, args.only, args.limit)
    outdir = Path(args.outdir)
    objdir = outdir / "obj"
    started = time.time()
    passed = 0
    diffs = 0
    for src in picked:
        obj = objdir / (src.stem + ".o")
        dp, sp = expect_paths(outdir, src.stem)
        if not obj.is_file() or not dp.is_file() or not sp.is_file():
            die("录制文件缺失: " + str(obj) + "（先运行 --record）")
        exp_dump = dp.read_bytes()
        exp_sum = sp.read_bytes()
        d_rc, d_out, d_err = run_impl(impl, "--dump", obj, COMPILER)
        s_rc, s_out, s_err = run_impl(impl, "--summary", obj, COMPILER)
        ok = (
            d_rc == 0
            and d_err == b""
            and d_out == exp_dump
            and s_rc == 0
            and s_err == b""
            and s_out == exp_sum
        )
        if ok:
            passed += 1
            if args.verbose:
                print("通过  " + src.stem)
            continue
        diffs += 1
        print("差异  " + src.stem)
        if d_rc != 0:
            print("  --dump 退出码 " + str(d_rc))
        if d_err:
            print("  --dump stderr: " + d_err.decode("utf-8", "replace").rstrip())
        report_stream("--dump", exp_dump, d_out)
        if s_rc != 0:
            print("  --summary 退出码 " + str(s_rc))
        if s_err:
            print("  --summary stderr: " + s_err.decode("utf-8", "replace").rstrip())
        report_stream("--summary", exp_sum, s_out)
    elapsed = time.time() - started
    total = passed + diffs
    rate = (passed * 100.0 / total) if total else 0.0
    print(
        "比对结果: 通过 "
        + str(passed)
        + " / "
        + str(total)
        + " 差异 "
        + str(diffs)
        + " 跳过 "
        + str(len(skipped))
        + " 匹配率 "
        + f"{rate:.1f}"
        + "% 耗时 "
        + f"{elapsed:.2f}"
        + " s"
    )
    for name, reason in skipped:
        print("  跳过 " + name + " 原因: " + reason)
    return 0 if diffs == 0 else 1


def main(argv):
    parser = argparse.ArgumentParser(add_help=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--record", action="store_true")
    mode.add_argument("--check", action="store_true")
    parser.add_argument("--impl", default=None)
    parser.add_argument("--compiler", default=None)
    parser.add_argument("--outdir", default="/tmp/selfhost-libmeta-oracle")
    parser.add_argument("--only", default=None)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args(argv)
    if args.only:
        args.only = [s.strip() for s in args.only.split(",") if s.strip()]
    if args.record:
        return cmd_record(args)
    return cmd_check(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
