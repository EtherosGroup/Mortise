#!/usr/bin/env python3
"""阶段 C2 对拍：自持汇编器指令编码（C src/elf.c 为 oracle）

oracle：
    build/asm/harness（tests/elf_asm_harness.c + src/elf.c；--obj 走 mc_elf_assemble_obj）
impl：
    build/selfhost-elf <case.s> -o <out>                  文件模式
    build/selfhost-elf -o <out> < case.s                  stdin 模式
语料：
    fixtures  tests/asm/*.s：18 正例（ET_EXEC 逐字节）、1 对象（ET_REL 逐字节）、12 负例（双侧拒绝）
    encoding  tests/asm/encoding_cases.txt：逐行加序言与 # MORTISE_ASM_BEGIN/END 标记；1041 条
    parity    tests/asm/parity_cases.txt：判定与成功产物字节；44 条
    extra     tests/asm/selfhost_cases.txt：扩展指令与操作数形式；「!」行预期双侧拒绝；363 条
    matrix    由 C src/elf.c 表条目生成的操作数矩阵 + extra 行；C 拒绝项按双侧拒绝计
比较：接受项 ELF 逐字节；拒绝项双侧拒绝；差异报首个字节偏移、长度、十六进制窗口与诊断首行
--inventory：C/自持表条目与助记符差集、语料计数、矩阵候选数
用法：
    python3 tests/tools/selfhost-asm-diff.py --inventory
    python3 tests/tools/selfhost-asm-diff.py --check
    python3 tests/tools/selfhost-asm-diff.py --check --corpus fixtures,encoding --jobs 8
    python3 tests/tools/selfhost-asm-diff.py --check --only lgdt --keep
    python3 tests/tools/selfhost-asm-diff.py --check --verbose
退出码：0 全一致 / 1 有差异 / 2 用法或环境错误
"""

import argparse
import concurrent.futures
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COMPILER = os.path.abspath(os.path.join(HERE, "..", ".."))
ASM_DIR = os.path.join(COMPILER, "tests", "asm")
BIN = os.path.join(COMPILER, "build", "mortisec")
HARNESS = os.path.join(COMPILER, "build", "asm", "harness")
IMPL_SRC = os.path.join(COMPILER, "selfhost", "elf.mortise")
DEFAULT_IMPL = os.path.join(COMPILER, "build", "selfhost-elf")
SRC_ELF = os.path.join(COMPILER, "src", "elf.c")
CASES_ENCODING = os.path.join(ASM_DIR, "encoding_cases.txt")
CASES_PARITY = os.path.join(ASM_DIR, "parity_cases.txt")
CASES_EXTRA = os.path.join(ASM_DIR, "selfhost_cases.txt")

CORPORA = ("fixtures", "encoding", "parity", "extra", "matrix")

BASE_PROLOGUE = (
    "    .intel_syntax noprefix\n"
    "    .global _start\n"
    "_start:\n"
    "    .section .bss\n"
    "__lk:\n"
    "    .zero 8\n"
    "    .section .text\n"
)
PLAIN_PROLOGUE = (
    "    .intel_syntax noprefix\n"
    "    .global _start\n"
    "_start:\n"
)
EPILOGUE = "    mov edi, 0\n    mov eax, 60\n    syscall\n"
EXTRA_EPILOGUE = EPILOGUE + "target:\n    mov edi, 0\n    mov eax, 60\n    syscall\n"

CC = [
    "o", "no", "b", "c", "nae", "ae", "nb", "nc",
    "e", "z", "ne", "nz", "be", "na", "a", "nbe",
    "s", "ns", "p", "pe", "np", "po",
    "l", "nge", "ge", "nl", "le", "ng", "g", "nle",
]

C_TABLES = (
    ("sse_bin_ins", "sse_bin", "sseBin"),
    ("sse_imm_ins", "sse_imm", "sseImm"),
    ("sse_mov_ins", "sse_mov", "sseMov"),
    ("sse_store_ins", "sse_store", "sseStore"),
    ("sse_ext_ins", "sse_ext", "sseExt"),
    ("sse_gpr_ins", "sse_gpr", "sseGpr"),
    ("sse_gpr_ins", "sse_cvtreg", "sseCvtReg"),
    ("sse_gpr_ins", "sse_cvt2xmm", "sseCvt2Xmm"),
    ("sse_gpr_ins", "sse_msk", "sseMsk"),
    ("sse_shift_ins", "sse_shift", "sseShift"),
    ("vex_nds_ins", "vex_nds3", "vexNds3"),
    ("vex_nds_ins", "vex_nds4", "vexNds4"),
    ("vex_nd_ins", "vex_nd3", "vexNd3"),
    ("vex_nd_ins", "vex_nd2", "vexNd2"),
    ("vex_mov_ins", "vex_mov", "vexMov"),
    ("vex_cvt_ins", "vex_cvt", "vexCvt"),
)


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def run_cmd(argv, input_bytes=None, timeout=180):
    try:
        p = subprocess.run(
            argv, input=input_bytes, capture_output=True, cwd=COMPILER, timeout=timeout
        )
        return p.returncode, p.stdout, p.stderr
    except FileNotFoundError:
        die("找不到可执行文件：" + argv[0])
    except subprocess.TimeoutExpired:
        return "timeout", b"", "超时".encode("utf-8")


def first_line(stderr):
    text = stderr.decode("utf-8", "replace").strip()
    if not text:
        return ""
    return text.splitlines()[0][:200]


def resolve_tool(value, default):
    raw = value if value else default
    if os.path.isabs(raw):
        return raw
    first = os.path.abspath(raw)
    if os.path.exists(first):
        return first
    second = os.path.join(COMPILER, raw)
    if os.path.exists(second):
        return second
    return first


def ensure_harness(path):
    need = not os.path.exists(path)
    if not need:
        mtime = os.path.getmtime(path)
        for rel in ("tests/elf_asm_harness.c", "src/elf.c"):
            if os.path.getmtime(os.path.join(COMPILER, rel)) > mtime:
                need = True
                break
    if not need:
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    argv = [
        "gcc", "-std=c11", "-O1", "-Isrc",
        "tests/elf_asm_harness.c", "src/elf.c", "-o", path,
    ]
    p = subprocess.run(argv, cwd=COMPILER, capture_output=True)
    if p.returncode != 0:
        die("无法构建 C 汇编夹具：" + first_line(p.stderr))
    print("构建 C 汇编夹具：" + path)


def family_names():
    out = set()
    for prefix in ("j", "set", "cmov"):
        for cc in CC:
            out.add(prefix + cc)
    return out


def read_lines(path, description):
    try:
        return open(path, encoding="utf-8").readlines()
    except OSError:
        die("缺少" + description + "：" + path)


def read_ins_cases(path, description):
    out = []
    for raw in read_lines(path, description):
        line = raw.split("#")[0].strip()
        if not line:
            continue
        known = line.startswith("!")
        ins = line[1:].strip() if known else line
        out.append((ins, known))
    return out


def wrap_ins(ins, marked=True, extra=False):
    text = BASE_PROLOGUE
    if marked:
        text += "# MORTISE_ASM_BEGIN\n"
    text += "    " + ins + "\n"
    if marked:
        text += "# MORTISE_ASM_END\n"
    text += EXTRA_EPILOGUE if extra else EPILOGUE
    return text


def parse_c_tables(src):
    tables = {}
    for struct, name, _sname in C_TABLES:
        m = re.search(
            r"static const struct " + struct + r" " + name + r"\[\] = \{(.*?)\n\};",
            src, re.S,
        )
        names = []
        if m:
            for line in m.group(1).splitlines():
                if line.strip().startswith("/*"):
                    continue
                names += re.findall(r'\{"([a-z0-9]+)"', line)
        tables[name] = names
    m = re.search(r"static const struct zero_ins zero_ops\[\] = \{(.*?)\n\};", src, re.S)
    tables["zero"] = re.findall(r'\{"([a-z0-9]+)"', m.group(1)) if m else []
    fma = []
    m = re.search(r"static int vex_emit_fma\(.*?\n\}", src, re.S)
    fams = re.findall(r'\{"([a-z]+)", 0x[0-9A-Fa-f]+', m.group(0)) if m else []
    for fam in fams:
        for off in ("132", "213", "231"):
            for suf in ("ps", "pd", "ss", "sd"):
                if fam in ("fmaddsub", "fmsubadd") and suf in ("ss", "sd"):
                    continue
                fma.append("v" + fam + off + suf)
    tables["fma"] = fma
    return tables


def parse_s_tables(src):
    tables = {}
    for _struct, cname, sname in C_TABLES:
        cap = sname[0].upper() + sname[1:]
        m = re.search(
            r"this\." + sname + r" = new SseEnt\[cap\];\n\s*k = 0;\n(.*?)this\.n" + cap + r" = k;",
            src, re.S,
        )
        tables[cname] = (
            re.findall(r'addEnt\(this\.' + sname + r', k, "([a-z0-9]+)"', m.group(1))
            if m else []
        )
    return tables


def parse_c_mnemonics(src, tables):
    start = src.find("static int asm_vex(")
    end = src.find("/* ---------- 两遍主流程 ---------- */")
    region = src[start:end] if start >= 0 and end > start else ""
    names = set(re.findall(r'strcmp\(op,\s*"([a-z0-9]+)"\)', region))
    for _struct, name, _sname in C_TABLES:
        names.update(tables.get(name, []))
    names.update(tables.get("zero", []))
    names.update(tables.get("fma", []))
    names.update("v" + n for n in tables.get("sse_shift", []))
    names |= family_names()
    names.discard("lock")
    return names


def parse_s_mnemonics(src, s_tables, c_tables):
    start = src.find("public void processLineInner")
    end = src.find("public void layout()")
    region = src[start:end] if start >= 0 and end > start else ""
    names = set(re.findall(r'eqC\(op, "([a-z0-9]+)"\)', region))
    for _struct, cname, _sname in C_TABLES:
        names.update(s_tables.get(cname, []))
    names.update(c_tables.get("fma", []))
    names.update("v" + n for n in s_tables.get("sse_shift", []))
    names |= family_names()
    names.discard("lock")
    return names


def table_forms(tables):
    out = []
    seen = set()

    def add(ins):
        if ins not in seen:
            seen.add(ins)
            out.append(ins)

    def tab(key, patterns):
        for name in tables.get(key, []):
            for pat in patterns:
                add(name + " " + pat)

    tab("sse_bin", [
        "xmm1, xmm2", "xmm9, xmm10", "xmm1, [rax]", "xmm8, [r8+8]",
        "xmm1, xmm2, xmm0", "xmm1, xmm2, xmm3", "ymm1, ymm2",
    ])
    tab("sse_imm", [
        "xmm1, xmm2, 5", "xmm9, xmm10, 200", "xmm1, [rax], 5",
        "xmm8, [r8+8], 5", "xmm1, xmm2, -1",
    ])
    tab("sse_mov", [
        "xmm1, xmm2", "xmm9, xmm10", "xmm1, [rax]", "xmm8, [r8+8]",
        "[rax], xmm1", "[r8+8], xmm10", "ymm1, ymm2",
    ])
    tab("sse_store", ["[rax], xmm1", "[r8+8], xmm10", "[rip + __lk], xmm1"])
    tab("sse_ext", ["[rax]", "[r8+8]", "[rip + __lk]"])
    tab("sse_gpr", [
        "eax, ebx", "rax, r8", "ax, bx", "r9d, [r12+8]",
        "r10, [r13+8]", "eax, [rax]",
    ])
    tab("sse_cvtreg", ["eax, xmm1", "rax, xmm10", "eax, [rax]", "r8, [r12+8]"])
    tab("sse_cvt2xmm", ["xmm1, eax", "xmm9, rax", "xmm1, [rax]", "xmm1, [r8+8]"])
    tab("sse_msk", ["eax, xmm1", "rax, xmm10", "r8d, xmm9"])
    tab("sse_shift", [
        "xmm1, xmm2", "xmm9, xmm10", "xmm1, [rax]", "xmm1, 3",
        "xmm9, 200", "xmm1, xmm2, 5",
    ])
    tab("vex_nds3", [
        "xmm1, xmm2, xmm3", "xmm9, xmm10, xmm11", "xmm1, xmm2, [rax]",
        "xmm8, xmm9, [r8+8]", "ymm1, ymm2, ymm3", "ymm9, ymm10, ymm11",
        "ymm1, ymm2, [rax]",
    ])
    tab("vex_nds4", [
        "xmm1, xmm2, xmm3, 5", "xmm9, xmm10, xmm11, 200",
        "xmm1, xmm2, [rax], 5", "ymm1, ymm2, ymm3, 5",
        "ymm9, ymm10, ymm11, 200", "ymm1, ymm2, [rax], 5",
        "ymm1, ymm2, xmm3, 5", "ymm1, ymm2, [rax], 5",
    ])
    tab("vex_nd3", [
        "xmm1, xmm2, 5", "xmm9, xmm10, 5", "xmm1, [rax], 5",
        "ymm1, ymm2, 5", "ymm9, ymm10, 5",
    ])
    tab("vex_nd2", [
        "xmm1, xmm2", "xmm9, xmm10", "xmm1, [rax]", "xmm8, [r8+8]",
        "ymm1, ymm2", "ymm1, [rax]",
    ])
    tab("vex_mov", [
        "xmm1, xmm2", "xmm9, xmm10", "xmm1, [rax]", "xmm8, [r8+8]",
        "[rax], xmm1", "[r8+8], xmm10", "ymm1, ymm2", "ymm9, ymm10",
        "ymm1, [rax]", "[rax], ymm1", "[r8+8], ymm10",
    ])
    tab("vex_cvt", [
        "xmm1, xmm2", "xmm9, xmm10", "xmm1, [rax]", "xmm8, [r8+8]",
        "ymm1, ymm2", "ymm1, [rax]", "xmm1, rax", "xmm1, eax",
        "rax, xmm1", "eax, xmm1", "r8, xmm10", "r8d, xmm10",
        "xmm1, [r8+8]",
    ])
    for r in ("eax", "r8d"):
        for p in (
            "xmm1, %s" % r, "xmm9, %s" % r, "xmm1, [rax]", "[rax], xmm1",
            "%s, xmm1" % r, "r8, xmm10",
        ):
            add("movd " + p)
    for r in ("rax", "r8"):
        for p in (
            "xmm1, %s" % r, "xmm9, %s" % r, "xmm1, [rax]", "[rax], xmm1",
            "%s, xmm1" % r, "r8, xmm10",
        ):
            add("movq " + p)
    add("movq xmm1, xmm2")
    add("movd xmm1, xmm2")
    for name in ("pextrb", "pextrw", "pextrd", "pextrq"):
        for p in (
            "eax, xmm1, 3", "[rax], xmm1, 3", "r8d, xmm10, 4",
            "r8, xmm10, 4", "[r8+8], xmm10, 4",
        ):
            add(name + " " + p)
    for name in ("pinsrb", "pinsrw", "pinsrd", "pinsrq"):
        for p in (
            "xmm1, eax, 3", "xmm1, [rax], 3", "xmm9, r8d, 4",
            "xmm9, r8, 4", "xmm10, [r8+8], 4",
        ):
            add(name + " " + p)
    for name in ("vmovss", "vmovsd"):
        for p in (
            "xmm1, xmm2, xmm3", "xmm9, xmm10, xmm11", "xmm1, [rax]",
            "[rax], xmm1", "xmm8, [r8+8]", "[r8+8], xmm10",
            "xmm1, xmm2", "xmm1, xmm2, [rax]",
        ):
            add(name + " " + p)
    for name in ("vbroadcastss", "vbroadcastsd", "vpbroadcastb",
                 "vpbroadcastw", "vpbroadcastd", "vpbroadcastq"):
        for p in ("xmm1, [rax]", "xmm9, [r8+8]", "ymm1, [rax]",
                  "ymm9, [r8+8]", "xmm1, xmm2", "ymm1, xmm2", "xmm1, rax"):
            add(name + " " + p)
    for name in ("vmovmskps", "vmovmskpd", "vpmovmskb"):
        for p in ("eax, xmm1", "rax, xmm10", "r8d, xmm9", "eax, ymm1", "rax, ymm10"):
            add(name + " " + p)
    for name in ("vextractf128", "vextracti128"):
        for p in ("xmm1, ymm2, 3", "xmm9, ymm10, 4", "[rax], ymm2, 3",
                  "[r8+8], ymm10, 4", "ymm1, ymm2, 3"):
            add(name + " " + p)
    for name in ("vpermilps", "vpermilpd"):
        for p in (
            "xmm1, xmm2, 5", "xmm9, xmm10, 200", "xmm1, [rax], 5",
            "ymm1, ymm2, 5", "ymm1, [rax], 5", "xmm1, xmm2, xmm3",
            "xmm9, xmm10, xmm11", "ymm1, ymm2, ymm3", "ymm1, ymm2, [rax]",
        ):
            add(name + " " + p)
    for name in ("vblendvps", "vblendvpd"):
        for p in (
            "xmm1, xmm2, xmm3, xmm0", "xmm9, xmm10, xmm11, xmm0",
            "xmm1, xmm2, [rax], xmm0", "ymm1, ymm2, ymm3, ymm0",
            "ymm9, ymm10, ymm11, ymm0", "ymm1, ymm2, [rax], ymm0",
        ):
            add(name + " " + p)
    for name in ("vpextrb", "vpextrw", "vpextrd", "vpextrq"):
        for p in ("eax, xmm1, 3", "[rax], xmm1, 3", "r8d, xmm10, 4",
                  "r8, xmm10, 4", "rax, xmm1, 3"):
            add(name + " " + p)
    for name in ("vpinsrb", "vpinsrw", "vpinsrd", "vpinsrq"):
        for p in ("xmm1, eax, 3", "xmm1, [rax], 3", "xmm9, r8d, 4",
                  "xmm9, r8, 4", "xmm10, [r8+8], 4", "ymm1, eax, 3"):
            add(name + " " + p)
    for name in ("vldmxcsr", "vstmxcsr"):
        for p in ("[rax]", "[r8+8]", "[rip + __lk]"):
            add(name + " " + p)
    for name in tables.get("sse_shift", []):
        for p in (
            "xmm1, xmm2, 5", "xmm9, xmm10, 200", "xmm1, [rax], 5",
            "ymm1, ymm2, 5", "ymm9, ymm10, 200", "ymm1, [rax], 5",
            "xmm1, xmm2, xmm3", "xmm9, xmm10, xmm11", "ymm1, ymm2, xmm3",
            "ymm1, ymm2, [rax]",
        ):
            add("v" + name + " " + p)
    for name in tables.get("fma", []):
        for p in (
            "xmm1, xmm2, xmm3", "ymm1, ymm2, ymm3", "xmm1, xmm2, [rax]",
            "xmm9, xmm10, xmm11", "ymm1, ymm2, [rax]",
        ):
            add(name + " " + p)
    return out


def matrix_cases(c_tables, extra):
    out = []
    seen = set()
    for ins in table_forms(c_tables):
        if ins not in seen:
            seen.add(ins)
            out.append(ins)
    for ins, _neg in extra:
        if ins not in seen:
            seen.add(ins)
            out.append(ins)
    return out


def first_diff(a, b):
    n = min(len(a), len(b))
    for i in range(n):
        if a[i] != b[i]:
            return i, a[i], b[i]
    if len(a) != len(b):
        return n, None, None
    return -1, None, None


def hex_context(data, off, radius=8):
    lo = max(0, off - radius)
    hi = min(len(data), off + radius)
    return " ".join("%02x" % x for x in data[lo:hi])


def byte_fail_lines(label, mode, oracle, data):
    off, x, y = first_diff(oracle, data)
    lines = []
    if x is None:
        lines.append(
            "FAIL %s [%s]：长度不同 oracle=%d impl=%d（首个差异偏移 0x%x）"
            % (label, mode, len(oracle), len(data), off)
        )
    else:
        lines.append(
            "FAIL %s [%s]：首个差异字节 0x%x；oracle=0x%02x impl=0x%02x"
            % (label, mode, off, x, y)
        )
        lines.append("  oracle[%d:%d]=%s" % (max(0, off - 8), off + 8, hex_context(oracle, off)))
        lines.append("  impl  [%d:%d]=%s" % (max(0, off - 8), off + 8, hex_context(data, off)))
    return lines


def corpus_cases(corpus, args, c_tables):
    out = []
    if corpus == "fixtures":
        for path in sorted(glob.glob(os.path.join(ASM_DIR, "*.s"))):
            name = os.path.basename(path)[:-2]
            base = path[:-2]
            obj = os.path.exists(base + ".obj")
            reject = os.path.exists(base + ".err")
            try:
                text = open(path, encoding="utf-8").read()
            except OSError:
                die("读取夹具失败：" + path)
            out.append({
                "label": name,
                "ins": name,
                "text": text,
                "obj": obj,
                "expect": "reject" if reject else "accept",
                "kind": "ET_REL" if obj else ("负例" if reject else "ET_EXEC"),
            })
    elif corpus == "encoding":
        for idx, (ins, known) in enumerate(
            read_ins_cases(CASES_ENCODING, "编码用例表"), 1
        ):
            out.append({
                "label": "encoding[%d]" % idx,
                "ins": ins,
                "text": wrap_ins(ins, marked=True, extra=False),
                "obj": False,
                "expect": "oracle",
                "kind": "known" if known else "",
            })
    elif corpus == "parity":
        for idx, (ins, known) in enumerate(
            read_ins_cases(CASES_PARITY, "判定用例表"), 1
        ):
            text = PLAIN_PROLOGUE + "    " + ins + "\n" + EPILOGUE
            out.append({
                "label": "parity[%d]" % idx,
                "ins": ins,
                "text": text,
                "obj": False,
                "expect": "oracle",
                "kind": "known" if known else "",
            })
    elif corpus == "extra":
        for idx, (ins, neg) in enumerate(
            read_ins_cases(CASES_EXTRA, "扩展用例表"), 1
        ):
            out.append({
                "label": "extra[%d]" % idx,
                "ins": ins,
                "text": wrap_ins(ins, marked=True, extra=True),
                "obj": False,
                "expect": "reject" if neg else "accept",
                "kind": "负例" if neg else "",
            })
    elif corpus == "matrix":
        extra = read_ins_cases(CASES_EXTRA, "扩展用例表")
        for idx, ins in enumerate(matrix_cases(c_tables, extra), 1):
            out.append({
                "label": "matrix[%d]" % idx,
                "ins": ins,
                "text": wrap_ins(ins, marked=True, extra=True),
                "obj": False,
                "expect": "oracle",
                "kind": "",
            })
    if args.only:
        wants = [x.strip().lower() for x in args.only.split(",") if x.strip()]
        out = [
            c for c in out
            if any(w in (c["label"] + " " + c["ins"]).lower() for w in wants)
        ]
    if args.limit:
        out = out[: args.limit]
    return out


def run_case(case, args, tmp, idx):
    base = os.path.join(tmp, "c%05d" % idx)
    s_path = base + ".s"
    oracle_path = base + ".oracle"
    with open(s_path, "w", encoding="utf-8") as fh:
        fh.write(case["text"])
    asm_bytes = case["text"].encode("utf-8")
    obj_flags = ["--obj"] if case.get("obj") else []
    rc_c, _out_c, err_c = run_cmd([args.harness] + obj_flags + [s_path, oracle_path])
    c_ok = rc_c == 0
    oracle = None
    if c_ok:
        if not os.path.exists(oracle_path):
            return {
                "status": "fail", "c_ok": True, "file_ok": False, "stdin_ok": None,
                "label": case["label"], "kind": case["kind"],
                "lines": ["FAIL %s：C 夹具退出 0 但未写出产物" % case["label"]],
            }
        oracle = open(oracle_path, "rb").read()

    modes = []
    file_out = base + ".impl"
    rc_f, _out_f, err_f = run_cmd(
        [args.impl_path] + obj_flags + [s_path, "-o", file_out]
    )
    modes.append(("文件", rc_f, err_f, file_out))
    stdin_out = base + ".stdin"
    if not args.no_stdin:
        rc_s, _out_s, err_s = run_cmd(
            [args.impl_path] + obj_flags + ["-o", stdin_out], input_bytes=asm_bytes
        )
        modes.append(("stdin", rc_s, err_s, stdin_out))

    lines = []
    mode_ok = {}
    for mode, rc, err, out_path in modes:
        i_ok = rc == 0
        if c_ok:
            if not i_ok:
                lines.append(
                    "FAIL %s [%s]：C 接受 / 自持拒绝；退出码 %s；%s"
                    % (case["label"], mode, rc, first_line(err))
                )
                mode_ok[mode] = False
                continue
            if not os.path.exists(out_path):
                lines.append("FAIL %s [%s]：自持未写出产物" % (case["label"], mode))
                mode_ok[mode] = False
                continue
            data = open(out_path, "rb").read()
            if data == oracle:
                mode_ok[mode] = True
            else:
                lines.extend(byte_fail_lines(case["label"], mode, oracle, data))
                mode_ok[mode] = False
        else:
            if i_ok:
                lines.append(
                    "FAIL %s [%s]：C 拒绝 / 自持接受；C 诊断：%s"
                    % (case["label"], mode, first_line(err_c))
                )
                mode_ok[mode] = False
            else:
                mode_ok[mode] = True
    all_ok = all(mode_ok.values())
    expect = case["expect"]
    if expect == "reject":
        if c_ok:
            lines.insert(0, "FAIL %s：C 接受，负例预期双侧拒绝" % case["label"])
            all_ok = False
    elif expect == "accept":
        if not c_ok:
            lines.insert(
                0, "FAIL %s：C 拒绝（普通行预期双侧接受）；C 诊断：%s"
                % (case["label"], first_line(err_c))
            )
            all_ok = False
    if not all_ok:
        status = "fail"
    elif c_ok:
        status = "bytes"
    else:
        status = "reject"
    return {
        "status": status,
        "c_ok": c_ok,
        "file_ok": mode_ok.get("文件", False),
        "stdin_ok": mode_ok.get("stdin") if not args.no_stdin else None,
        "label": case["label"],
        "kind": case["kind"],
        "lines": lines,
    }


def corpus_summary(corpus, results, args):
    total = len(results)
    fails = sum(1 for r in results if r["status"] == "fail")
    c_accept = sum(1 for r in results if r["c_ok"])
    bytes_ok = sum(1 for r in results if r["status"] == "bytes")
    reject_ok = sum(1 for r in results if r["status"] == "reject")
    file_bytes = sum(1 for r in results if r["c_ok"] and r["file_ok"])
    stdin_bytes = sum(1 for r in results if r["c_ok"] and r["stdin_ok"])
    file_rej = sum(1 for r in results if (not r["c_ok"]) and r["file_ok"])
    stdin_rej = sum(1 for r in results if (not r["c_ok"]) and r["stdin_ok"])
    if corpus == "fixtures":
        execs = [r for r in results if r["kind"] == "ET_EXEC"]
        objs = [r for r in results if r["kind"] == "ET_REL"]
        negs = [r for r in results if r["kind"] == "负例"]
        ex_ok = sum(1 for r in execs if r["status"] == "bytes")
        ob_ok = sum(1 for r in objs if r["status"] == "bytes")
        ng_ok = sum(1 for r in negs if r["status"] == "reject")
        return (
            "比对结果(fixtures)：夹具 %d；ET_EXEC %d/%d；ET_REL %d/%d；负例 %d/%d；差异 %d"
            % (total, ex_ok, len(execs), ob_ok, len(objs), ng_ok, len(negs), fails)
        )
    if args.no_stdin:
        return (
            "比对结果(%s)：用例 %d；接受 %d/%d（文件 %d/%d）；双侧拒绝 %d；差异 %d"
            % (corpus, total, bytes_ok, c_accept, file_bytes, c_accept,
               reject_ok, fails)
        )
    return (
        "比对结果(%s)：用例 %d；接受 %d/%d（文件 %d/%d；stdin %d/%d）；双侧拒绝 %d；差异 %d"
        % (corpus, total, bytes_ok, c_accept, file_bytes, c_accept,
           stdin_bytes, c_accept, reject_ok, fails)
    )


def cmd_inventory(args):
    src = open(SRC_ELF, encoding="utf-8").read()
    asm = open(IMPL_SRC, encoding="utf-8").read()
    ct = parse_c_tables(src)
    st = parse_s_tables(asm)
    cm = parse_c_mnemonics(src, ct)
    sm = parse_s_mnemonics(asm, st, ct)
    print("C 指令表（src/elf.c）与自持表（selfhost/elf.mortise）条目：")
    total_c = total_s = 0
    table_diffs = 0
    for _struct, cname, sname in C_TABLES:
        a = ct.get(cname, [])
        b = st.get(cname, [])
        total_c += len(a)
        total_s += len(b)
        only_c = sorted(set(a) - set(b))
        only_s = sorted(set(b) - set(a))
        order = "一致" if a == b else ("集合一致" if not only_c and not only_s else "有差")
        if a != b:
            table_diffs += 1
        print("  %-12s C %3d  自持 %3d  %s" % (cname, len(a), len(b), order))
        if only_c:
            print("    C 独有：" + " ".join(only_c))
        if only_s:
            print("    自持独有：" + " ".join(only_s))
    z_c = ct.get("zero", [])
    f_c = ct.get("fma", [])
    z_s = [n for n in z_c if n in sm]
    f_s = [n for n in f_c if n in sm]
    print("  zero_ops     C %3d  自持 %3d（按 eqC 分派）" % (len(z_c), len(z_s)))
    print("  fma          C %3d  自持 %3d（按前缀分派）" % (len(f_c), len(f_s)))
    print("表条目合计：C %d；自持 %d；序/集合差异表 %d" % (total_c, total_s, table_diffs))
    print("助记符：C %d；自持 %d；C 有自持无 %d；自持多出 %d"
          % (len(cm), len(sm), len(cm - sm), len(sm - cm)))
    if cm - sm:
        print("  C 有自持无：" + " ".join(sorted(cm - sm)))
    if sm - cm:
        print("  自持多出：" + " ".join(sorted(sm - cm)))
    fixture_count = len(glob.glob(os.path.join(ASM_DIR, "*.s")))
    enc = read_ins_cases(CASES_ENCODING, "编码用例表")
    par = read_ins_cases(CASES_PARITY, "判定用例表")
    ext = read_ins_cases(CASES_EXTRA, "扩展用例表")
    matrix = matrix_cases(ct, ext)
    print("语料：fixtures %d；encoding %d；parity %d；extra %d；matrix %d"
          % (fixture_count, len(enc), len(par), len(ext), len(matrix)))
    print("extra 负例（!）：%d；encoding 已知行（!）：%d；parity 已知行（!）：%d"
          % (sum(1 for _i, n in ext if n), sum(1 for _i, n in enc if n), sum(1 for _i, n in par if n)))
    return 0


def cmd_check(args):
    if not os.path.exists(args.bin_path):
        die("找不到 C 编译器：" + args.bin_path)
    if not os.path.exists(args.impl_path):
        die("找不到自持实现：" + args.impl_path)
    if not os.path.exists(SRC_ELF):
        die("找不到 C 汇编器源：" + SRC_ELF)
    corpora = [x.strip() for x in args.corpus.split(",") if x.strip()]
    unknown = [x for x in corpora if x not in CORPORA]
    if unknown:
        die("未知语料：" + " ".join(unknown))
    ensure_harness(args.harness_path)
    if not os.path.exists(args.harness_path):
        die("找不到 C 汇编夹具：" + args.harness_path)

    src = open(SRC_ELF, encoding="utf-8").read()
    c_tables = parse_c_tables(src)
    tmp = tempfile.mkdtemp(prefix="selfhost-asm-diff-")
    print("C 汇编夹具：" + args.harness_path)
    print("自持实现：" + args.impl_path)
    print("语料：" + "、".join(corpora) + "；并发 %d" % args.jobs)
    print("临时目录：" + tmp)
    total_cases = 0
    total_fail = 0
    all_ok = True
    for corpus in corpora:
        cases = corpus_cases(corpus, args, c_tables)
        if not cases:
            print("语料 %s 筛选后为空" % corpus)
            all_ok = False
            continue
        total_cases += len(cases)
        if args.jobs > 1:
            with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
                results = list(ex.map(
                    lambda p: run_case(p[1], args, tmp, p[0]),
                    enumerate(cases),
                ))
        else:
            results = [run_case(c, args, tmp, i) for i, c in enumerate(cases)]
        fails = [r for r in results if r["status"] == "fail"]
        total_fail += len(fails)
        if corpus == "fixtures":
            for r in results:
                if r["status"] == "fail":
                    for ln in r["lines"]:
                        print(ln)
                elif r["status"] == "bytes":
                    print("PASS %s：%s 逐字节一致" % (r["label"], r["kind"]))
                else:
                    print("PASS %s：双侧拒绝" % r["label"])
        else:
            for r in fails:
                for ln in r["lines"]:
                    print(ln)
            if args.verbose:
                for r in results:
                    if r["status"] == "bytes":
                        print("PASS %s：逐字节一致" % r["label"])
                    elif r["status"] == "reject":
                        print("PASS %s：双侧拒绝" % r["label"])
        if fails:
            all_ok = False
        print(corpus_summary(corpus, results, args))
    print("总结果：用例 %d；差异 %d；语料 %s" % (total_cases, total_fail, ",".join(corpora)))
    if args.keep or not all_ok:
        print("保留临时目录：" + tmp)
    else:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0 if all_ok else 1


def main():
    ap = argparse.ArgumentParser(description="自持汇编器指令编码对拍（C src/elf.c 为 oracle）")
    ap.add_argument("--inventory", action="store_true", help="表/助记符差集与语料计数")
    ap.add_argument("--check", action="store_true", help="执行对拍")
    ap.add_argument("--impl", default=DEFAULT_IMPL, help="自持 elf 原型路径")
    ap.add_argument("--bin", default=BIN, help="C 编译器路径（环境自检）")
    ap.add_argument("--harness", default=HARNESS, help="C 汇编夹具路径（缺省自动构建）")
    ap.add_argument("--corpus", default=",".join(CORPORA), help="逗号分隔语料（默认全部）")
    ap.add_argument("--only", help="逗号分隔子串筛选（标签或指令文本）")
    ap.add_argument("--limit", type=int, default=0, help="每个语料最多用例数")
    ap.add_argument("--jobs", type=int, default=8, help="并发用例数（默认 8）")
    ap.add_argument("--verbose", action="store_true", help="逐条打印通过项")
    ap.add_argument("--no-stdin", action="store_true", help="只跑文件模式")
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    args = ap.parse_args()
    if args.jobs < 1:
        die("--jobs 需要正整数")
    args.impl_path = resolve_tool(args.impl, DEFAULT_IMPL)
    args.bin_path = resolve_tool(args.bin, BIN)
    args.harness_path = resolve_tool(args.harness, HARNESS)
    if args.check:
        return cmd_check(args)
    return cmd_inventory(args)


if __name__ == "__main__":
    sys.exit(main())
