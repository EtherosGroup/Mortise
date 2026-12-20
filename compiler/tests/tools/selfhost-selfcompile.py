#!/usr/bin/env python3
"""阶段 D 自举就绪度探针：自持 codegen 编译 9 个自持原型

oracle:
    build/mortisec --emit --no-gc --no-opt --no-icf --stdlib ../stdlib/mortise selfhost/<name>.mortise
impl:
    build/selfhost-codegen --emit --no-gc --no-opt --no-icf --stdlib ../stdlib/mortise selfhost/<name>.mortise
对照:
    stdout 字节 / stderr 字节 / 退出码；direct 路径 emit 成功时逐字节对拍并报首个差异
    9 个源均有 import mortise.io.fs::* 与 mortise.lang.system::*，C 版 --stdlib 为 import 必需输入
    C 版 --no-gc 保留全部输入，oracle 输出含整个标准库；check 的 --stdlib 仅由 direct 与 oracle 携带
    自持 CLI 接受 --stdlib 并跳过参数；import 不做解析，direct 首错即 import 行

变体（仅诊断，不参与对拍）:
    skip        import 行置空，行号保持
    peel        import 行置空；T& 改值拷贝；窄类型转换改为受支持转换；非等价改写，用于暴露码生阶段首阻断
    expand      import 行置空；fs/system 作为附加输入；包/库声明行置空、顶格 public/private 去修饰
                原样库源在 library namespace 行失败；预处理后首错为库内 (ssize) 转换
    feed-libs   import 行置空；原样 fs/system 作为附加输入

用法:
    cd compiler
    python3 tests/tools/selfhost-selfcompile.py --inventory
    python3 tests/tools/selfhost-selfcompile.py --check --only icf,lexer --limit 2
    python3 tests/tools/selfhost-selfcompile.py --check --variant direct,skip --keep
    python3 tests/tools/selfhost-selfcompile.py --features
    python3 tests/tools/selfhost-selfcompile.py --check --json

选项:
    --inventory        9 源特性库存；缺省模式
    --check            逐源编译探针
    --features         最小特性能力矩阵：C 与自持同源对拍
    --only LIST        逗号分隔名称或组名；check/inventory 取源名，features 取用例名或族名
    --limit N          最多 N 项
    --variant LIST     诊断变体 all / direct / skip / peel / expand / feed-libs / 逗号列表；direct 始终执行
    --oracle PATH      C 版 mortisec（默认 build/mortisec）
    --selfhost PATH    自持 codegen（默认 build/selfhost-codegen）
    --stdlib DIR       标准库目录（默认 ../stdlib/mortise，相对 compiler 目录）
    --timeout SEC      单次子进程超时（默认 300）
    --json             结构化 JSON 输出
    --keep             保留临时目录

前置:
    cd compiler && make -j8
    ./build/mortisec --elf --stdlib ../stdlib/mortise selfhost/codegen.mortise -o build/selfhost-codegen

退出码:
    0   check：选中源全部 oracle 成功、direct emit 成功、逐字节一致；inventory 完成；features：全部用例 C 版通过
    1   check：存在未自编译源或差异；features：存在 C 版拒绝的用例
    2   用法或环境错误
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve()
ROOT = HERE.parents[2]
REPO = ROOT.parent
DEFAULT_SELFHOST = "build/selfhost-codegen"
DEFAULT_STDLIB = "../stdlib/mortise"
FLAGS = ["--emit", "--no-gc", "--no-opt", "--no-icf"]
SOURCE_ORDER = ["lexer", "parser", "symbols", "sema", "icf", "opt", "elf", "libmeta", "codegen"]
DIAG_VARIANTS = ["skip", "peel", "expand", "feed-libs"]
LIB_FILES = [("fs", "io/fs.mortise"), ("system", "lang/system.mortise")]

FEATURE_CASES = [
    ("baseline", "baseline", "s32 main(char** args) { return 0; }", False),
    ("package", "package", "package p; s32 main(char** args) { return 0; }", False),
    ("global", "global", "global s32 g = 0; s32 main(char** args) { g = 1; return g; }", False),
    ("interface_impl", "class",
     "interface Shape { s32 area(); } class Square implements Shape { self s32 side; Square(s32 s) { this.side = s; } override Shape::area s32 area() { return this.side * this.side; } } s32 main(char** args) { Shape s = new Square(5); return s.area(); }", False),
    ("foreach_char_param", "array",
     's32 sum(char[] s) { s32 n = 0; foreach (char c in s) { n = n + (s32)c; } return n; } s32 main(char** args) { return sum("AB"); }', False),
    ("arrlen_helper", "array",
     's32 arrLen(char[] s) { s32 n = 0; foreach (char c in s) { n = n + 1; } return n; } s32 main(char** args) { return arrLen("ABC"); }', False),
    ("asm_static", "asm",
     "class A { static #asm public s32 add(s32 a, s32 b) { mov eax, edi; add eax, esi; ret } } s32 main(char** args) { return A.add(3, 4); }", False),
    ("usize_local", "integer", "s32 main(char** args) { usize n = 3; n = n + 1; return (s32)n; }", False),
    ("ssize_local", "integer", "s32 main(char** args) { ssize r = 3; if (r <= 0) { return 1; } return (s32)r; }", False),
    ("ref_param", "ref",
     "class C { public s32 v; public C() { this.v = 3; } } s32 get(C& r) { return r.v; } s32 main(char** args) { C c = new C(); return get(c); }", False),
    ("ref_local", "ref",
     "class C { public s32 v; public C() { this.v = 3; } } s32 main(char** args) { C c = new C(); C& r = c; return r.v; }", False),
    ("heap_array_char", "array", "s32 main(char** args) { char[] a = new char[4]; a[0] = 65; return a[0]; }", False),
    ("heap_array_s32", "array", "s32 main(char** args) { s32[] a = new s32[4]; a[0] = 65; return a[0]; }", False),
    ("heap_array_class", "array",
     "class C { public s32 v; public C() { this.v = 7; } } s32 main(char** args) { C[] a = new C[2]; a[0] = new C(); return a[0].v; }", False),
    ("array_literal", "array", "s32 main(char** args) { s32[] a = new s32[]{1, 2, 3}; return a[0]; }", False),
    ("fixed_array", "array", "s32 main(char** args) { s32[4] a; a[0] = 5; return a[0]; }", False),
    ("sys_write", "sys", 's32 main(char** args) { sys::write(1, "hi", 2); return 0; }', False),
    ("sys_read", "sys", 's32 f(char[] a) { return (s32)sys::read(0, a); } s32 main(char** args) { return f("hi"); }', False),
    ("sys_open", "sys", 's32 main(char** args) { s32 fd = sys::open("x", 0); return fd; }', False),
    ("class_ptr_deref", "class",
     "class C { public s32 v; public C() { this.v = 3; } } s32 main(char** args) { C c = new C(); C* p = &c; return (*p).v; }", False),
    ("cast_u8", "integer", "s32 main(char** args) { char c = 65; return (s32)(u8)c; }", False),
    ("cast_u32", "integer", "s32 main(char** args) { s64 x = 1; return (s32)(u32)x; }", False),
    ("cast_usize", "integer", "s32 main(char** args) { s64 x = 1; return (s32)(usize)x; }", False),
    ("u32_local", "integer", "s32 main(char** args) { u32 x = 1; x = x | 2; return (s32)x; }", False),
    ("u8_local", "integer", "s32 main(char** args) { u8 b = 65; return (s32)b; }", False),
    ("u32_field", "integer",
     "class C { public u32 m; public C() { this.m = 0; } } s32 main(char** args) { C c = new C(); c.m = c.m | 1; return (s32)c.m; }", False),
    ("try_catch", "exception", "s32 main(char** args) { try { throw 7; } catch (s32 e) { return e; } return 0; }", False),
    ("enum", "enum", "enum E { A = 0, B = 1 } s32 main(char** args) { return 0; }", False),
    ("generic_fn", "generic", "T id<T>(T x) { return x; } s32 main(char** args) { return id(5); }", False),
    ("annotation", "annotation", "annotation A { } @A s32 main(char** args) { return 0; }", False),
    ("namespace", "namespace", "namespace N; s32 main(char** args) { return 0; }", False),
    ("import", "import", "import mortise.io.fs::*; s32 main(char** args) { return 0; }", True),
]

CAST_RE = re.compile(r"\((u8|u16|u32|s8|s16|usize|ssize|f32)\)")
NTYPE_RE = re.compile(r"\b(u8|u16|u32|s8|s16|usize|ssize|f32)\b")
REF_RE = re.compile(r"\b[A-Za-z_][A-Za-z0-9_]*&")
NEW_ARR_RE = re.compile(r"\bnew\s+[A-Za-z_][A-Za-z0-9_]*\s*\[(?!\s*\]\s*\{)")
ARR_LIT_RE = re.compile(r"\bnew\s+[A-Za-z_][A-Za-z0-9_]*\s*\[\s*\]\s*\{")
FIXED_ARR_RE = re.compile(
    r"\b(?:var|field|global)\s+(?:public\s+|private\s+|static\s+|self\s+)*[A-Za-z_][A-Za-z0-9_]*\[\d+\]"
    r"|\b(?:s32|s64|u64|u32|u16|u8|s16|s8|bool|char|f32|f64|usize|ssize|void)\s*\[\d+\]\s+[A-Za-z_][A-Za-z0-9_]*"
    r"|\b[A-Z][A-Za-z0-9_]*\[\d+\]\s+[A-Za-z_][A-Za-z0-9_]*")
SYS_RE = re.compile(r"\bsys::([A-Za-z_][A-Za-z0-9_]*)")
CLS_PTR_RE = re.compile(r"\b[A-Z][A-Za-z0-9_]*\*+")
DEREF_RE = re.compile(r"\(\*[A-Za-z_]")
IMPORT_RE = re.compile(r"^import\s+([^;]+);", re.M)
PACKAGE_RE = re.compile(r"^package\s", re.M)
LIBRARY_RE = re.compile(r"^library\s+namespace\b", re.M)
CLASS_RE = re.compile(r"^(?:(?:public|private|copy|abstract)\s+)*class\b", re.M)
IFACE_RE = re.compile(r"^(?:(?:public|private|abstract)\s+)*interface\b", re.M)
GLOBAL_RE = re.compile(r"^global\s", re.M)
ENUM_RE = re.compile(r"^enum\b", re.M)
LITERAL_RE = re.compile(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'')
IMPORT_HELPER_DEF_RE = re.compile(r"^public\s+(?:[\w\[\]*]+\s+)+([A-Za-z_][A-Za-z0-9_]*)\s*\(", re.M)
TOP_FUNC_RE = re.compile(r"^\s*func\s+(?:[\w\[\]*]+\s+)+([A-Za-z_][A-Za-z0-9_]*)\s*\(", re.M)
SIG_LINE_RE = re.compile(r"^\s*(?:func|method|constructor)\b")
PARSE_ERR_RE = re.compile(r"^(?P<file>.*): parse error: (?P<msg>.*?) \(line (?P<line>\d+) col (?P<col>\d+)\)\s*$")
LEX_ERR_RE = re.compile(r"^(?P<file>.*): lex error: line (?P<line>\d+) col (?P<col>\d+): (?P<msg>.*)$")
EMIT_ERR_RE = re.compile(r"^error: (?P<msg>.*?)(?: \(line (?P<line>\d+)\))?\s*$")
ORACLE_ERR_RE = re.compile(r"^(?P<kind>\w+) error: (?:line (?P<line>\d+) col (?P<col>\d+): )?(?P<msg>.*)$")


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def read_lines(path):
    return Path(path).read_text(encoding="utf-8", errors="replace").split("\n")


def strip_literals_line(line):
    return LITERAL_RE.sub('""', line)


def resolve_exe(raw):
    p = Path(raw)
    cands = [p] if p.is_absolute() else [Path.cwd() / p, ROOT / p]
    for c in cands:
        if c.is_file() and os.access(c, os.X_OK):
            return c.resolve()
    return None


def resolve_stdlib(raw):
    p = Path(raw)
    cands = [p] if p.is_absolute() else [ROOT / p, Path.cwd() / p]
    for c in cands:
        if c.is_dir():
            resolved = c.resolve()
            if p.is_absolute():
                return resolved, raw
            same = (ROOT / p).resolve() == resolved
            return resolved, (raw if same else str(resolved))
    return None, None


def run_cmd(cmd, timeout, cwd=ROOT):
    start = time.monotonic()
    try:
        p = subprocess.run([str(x) for x in cmd], cwd=str(cwd), stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=timeout)
        return {"rc": p.returncode, "stdout": p.stdout, "stderr": p.stderr,
                "elapsed": time.monotonic() - start, "timeout": False, "oserror": None}
    except subprocess.TimeoutExpired as exc:
        return {"rc": None, "stdout": exc.stdout or b"", "stderr": exc.stderr or b"",
                "elapsed": time.monotonic() - start, "timeout": True, "oserror": None}
    except OSError as exc:
        return {"rc": None, "stdout": b"", "stderr": b"", "elapsed": time.monotonic() - start,
                "timeout": False, "oserror": str(exc)}


def first_line(data):
    text = data.decode("utf-8", errors="replace") if isinstance(data, bytes) else data
    for line in text.splitlines():
        if line.strip():
            return line.strip()
    return ""


def map_file(name, file_map):
    if not name:
        return None
    if name in file_map:
        return file_map[name]
    norm = os.path.normpath(name)
    if norm in file_map:
        return file_map[norm]
    p = Path(name)
    ap = p if p.is_absolute() else (ROOT / p)
    for cand in (str(ap), str(ap.resolve())):
        if cand in file_map:
            return file_map[cand]
    return name


def build_file_map(entries):
    out = {}
    for actual, display in entries:
        if actual is None:
            continue
        for key in (str(actual), os.path.normpath(str(actual))):
            out[key] = display
        try:
            out[str(Path(actual).resolve())] = display
        except OSError:
            pass
    return out


def parse_selfhost_error(run, file_map):
    if run.get("timeout"):
        return {"phase": "timeout", "file": None, "line": None, "col": None,
                "message": "timeout", "raw": "timeout"}
    if run.get("oserror"):
        return {"phase": "oserror", "file": None, "line": None, "col": None,
                "message": run["oserror"], "raw": run["oserror"]}
    line = first_line(run.get("stderr", b""))
    if not line:
        if run.get("rc") != 0:
            return {"phase": "other", "file": None, "line": None, "col": None,
                    "message": "exit %s" % run.get("rc"), "raw": "exit %s" % run.get("rc")}
        return None
    m = PARSE_ERR_RE.match(line)
    if m:
        return {"phase": "parse", "file": map_file(m.group("file"), file_map),
                "line": int(m.group("line")), "col": int(m.group("col")),
                "message": m.group("msg"), "raw": line}
    m = LEX_ERR_RE.match(line)
    if m:
        return {"phase": "lex", "file": map_file(m.group("file"), file_map),
                "line": int(m.group("line")), "col": int(m.group("col")),
                "message": m.group("msg"), "raw": line}
    m = EMIT_ERR_RE.match(line)
    if m:
        line_no = int(m.group("line")) if m.group("line") else None
        return {"phase": "emit", "file": None, "line": line_no, "col": None,
                "message": m.group("msg"), "raw": line}
    if line.startswith("usage:"):
        return {"phase": "usage", "file": None, "line": None, "col": None,
                "message": line, "raw": line}
    return {"phase": "other", "file": None, "line": None, "col": None,
            "message": line, "raw": line}


def parse_oracle_error(run):
    if run.get("timeout"):
        return {"phase": "timeout", "file": None, "line": None, "col": None,
                "message": "timeout", "raw": "timeout"}
    if run.get("oserror"):
        return {"phase": "oserror", "file": None, "line": None, "col": None,
                "message": run["oserror"], "raw": run["oserror"]}
    line = first_line(run.get("stderr", b""))
    if not line:
        return {"phase": "other", "file": None, "line": None, "col": None,
                "message": "exit %s" % run.get("rc"), "raw": "exit %s" % run.get("rc")}
    m = ORACLE_ERR_RE.match(line)
    if m:
        return {"phase": m.group("kind"), "file": None,
                "line": int(m.group("line")) if m.group("line") else None,
                "col": int(m.group("col")) if m.group("col") else None,
                "message": m.group("msg"), "raw": line}
    return {"phase": "oracle", "file": None, "line": None, "col": None,
            "message": line, "raw": line}


def first_diff(a, b):
    if a == b:
        return None
    n = min(len(a), len(b))
    off = n
    for i in range(n):
        if a[i] != b[i]:
            off = i
            break
    return {"offset": off, "line": a[:off].count(b"\n") + 1,
            "oracle_byte": a[off] if off < len(a) else None,
            "impl_byte": b[off] if off < len(b) else None,
            "oracle_len": len(a), "impl_len": len(b)}


def compare_outputs(oracle, impl):
    diff = first_diff(oracle["stdout"], impl["stdout"])
    stderr_same = oracle["stderr"] == impl["stderr"]
    rc_same = oracle["rc"] == impl["rc"]
    return {"same": diff is None and stderr_same and rc_same,
            "stdout_same": diff is None, "stderr_same": stderr_same, "rc_same": rc_same,
            "first_diff": diff,
            "oracle_stdout_lines": oracle["stdout"].count(b"\n"),
            "impl_stdout_lines": impl["stdout"].count(b"\n"),
            "oracle_stdout_bytes": len(oracle["stdout"]),
            "impl_stdout_bytes": len(impl["stdout"])}


def load_helper_names(stdlib_path):
    names = set()
    for _, rel in LIB_FILES:
        p = stdlib_path / rel
        if not p.is_file():
            continue
        for line in read_lines(p):
            m = IMPORT_HELPER_DEF_RE.match(line)
            if m:
                names.add(m.group(1))
    return names


def top_func_names(ast_text):
    return set(TOP_FUNC_RE.findall(ast_text))


def count_calls(text, name):
    return len(re.findall(r"(?<![.\w])" + re.escape(name) + r"\s*\(", text))


def scan_ast(ast_text, helper_names=None):
    lines = [strip_literals_line(l) for l in ast_text.split("\n")]
    text = "\n".join(lines)
    imports = [m.strip() for m in IMPORT_RE.findall(text)]
    refs = 0
    ref_params = 0
    ref_locals = 0
    ref_fields = 0
    for line in lines:
        n = len(REF_RE.findall(line))
        if not n:
            continue
        refs += n
        if SIG_LINE_RE.match(line):
            ref_params += n
        elif re.search(r"\bvar\s", line):
            ref_locals += n
        elif re.search(r"\bfield\s", line):
            ref_fields += n
    no_cast = CAST_RE.sub(" ", text)
    casts = Counter(CAST_RE.findall(text))
    ntypes = Counter(NTYPE_RE.findall(no_cast))
    out = {
        "imports": imports,
        "packages": len(PACKAGE_RE.findall(text)),
        "library_decls": len(LIBRARY_RE.findall(text)),
        "refs": refs,
        "ref_params": ref_params,
        "ref_locals": ref_locals,
        "ref_fields": ref_fields,
        "ref_other": refs - ref_params - ref_locals - ref_fields,
        "heap_arrays": len(NEW_ARR_RE.findall(text)),
        "array_literals": len(ARR_LIT_RE.findall(text)),
        "fixed_arrays": len(FIXED_ARR_RE.findall(text)),
        "sys": dict(Counter(SYS_RE.findall(text))),
        "narrow_casts": dict(casts),
        "narrow_types": dict(ntypes),
        "class_ptrs": dict(Counter(CLS_PTR_RE.findall(text))),
        "derefs": len(DEREF_RE.findall(text)),
        "foreach": len(re.findall(r"\bforeach\b", text)),
        "classes": len(CLASS_RE.findall(text)),
        "interfaces": len(IFACE_RE.findall(text)),
        "implements": len(re.findall(r"\bimplements\b", text)),
        "extends": len(re.findall(r"\bextends\b", text)),
        "override": len(re.findall(r"\boverride\b", text)),
        "globals": len(GLOBAL_RE.findall(text)),
        "try": len(re.findall(r"\btry\b", text)),
        "throw": len(re.findall(r"\bthrow\b", text)),
        "catch": len(re.findall(r"\bcatch\b", text)),
        "finally": len(re.findall(r"\bfinally\b", text)),
        "enums": len(ENUM_RE.findall(text)),
        "annotations": len(re.findall(r"@[A-Za-z_]", text)),
        "asm": len(re.findall(r"#asm|\basm\s*\{", text)),
        "generics": len(re.findall(r"\b[A-Za-z_][A-Za-z0-9_]*<[A-Z][A-Za-z0-9_, ]*>", text)),
        "copy_classes": len(re.findall(r"^copy\s+class\b", text, re.M)),
        "static": len(re.findall(r"\bstatic\b", text)),
    }
    if helper_names is not None:
        local_funcs = top_func_names(ast_text)
        local_helpers = sorted((helper_names - {"arrLen"}) & local_funcs)
        arrlen_local = "arrLen" in local_funcs
        helpers = Counter()
        for name in sorted(helper_names - local_funcs):
            c = count_calls(text, name)
            if c:
                helpers[name] = c
        out["helpers"] = dict(helpers)
        out["local_helpers"] = local_helpers
        out["arrlen_calls"] = count_calls(text, "arrLen")
        out["arrlen_local"] = arrlen_local
    return out


def count_narrow(counter):
    return sum(counter.values())


def fmt_names(map_counts):
    if not map_counts:
        return "-"
    return ", ".join("%s x%d" % (k, map_counts[k]) for k in sorted(map_counts))


def fmt_bracket(names):
    if not names:
        return "-"
    return "[" + ", ".join(names) + "]"


def fmt_int(n):
    return "{:,}".format(n)


def line_at(display_file, line):
    if not display_file or line is None:
        return ""
    if display_file.startswith("selfhost/"):
        p = ROOT / display_file
    elif display_file.startswith("stdlib/"):
        p = REPO / display_file
    else:
        p = Path(display_file)
        if not p.is_absolute():
            p = ROOT / p
    try:
        lines = read_lines(p)
    except OSError:
        return ""
    if 1 <= line <= len(lines):
        return lines[line - 1]
    return ""


def line_from_source(name, line):
    if line is None:
        return ""
    try:
        lines = read_lines(ROOT / "selfhost" / (name + ".mortise"))
    except OSError:
        return ""
    if 1 <= line <= len(lines):
        return lines[line - 1]
    return ""


def classify_error(err, line_text, helper_names=None, local_helpers=None):
    if err is None:
        return None
    helpers = helper_names or set()
    locals_ = set(local_helpers or [])
    msg = err.get("message") or ""
    line = line_text or ""
    phase = err.get("phase") or ""
    m = re.search(r"undefined function '([^']+)'", msg)
    if m:
        fn = m.group(1)
        if fn in helpers and fn not in locals_:
            return "import-helper"
        if fn == "arrLen":
            return "arrLen"
        return "undefined-function"
    if "no 'main' function" in msg or "'main' must return" in msg:
        return "main-shape"
    if "cannot read file" in msg:
        return "io"
    if phase == "lex":
        return "lex-error"
    stripped = line.strip()
    if re.match(r"^import\b", stripped):
        return "import"
    if re.match(r"^library\s+namespace\b", stripped):
        return "library-namespace"
    if re.match(r"^(?:public|private)\s", line):
        return "top-level-modifier"
    if re.match(r"^namespace\b", stripped):
        return "namespace"
    if re.match(r"^enum\b", stripped):
        return "enum"
    if re.match(r"^annotation\b", stripped) or re.search(r"@[A-Za-z_]", line):
        return "annotation"
    if re.search(r"\b[A-Za-z_][A-Za-z0-9_]*&\s+[A-Za-z_]", line):
        return "ref-type"
    if CAST_RE.search(line):
        return "narrow-cast"
    if ARR_LIT_RE.search(line):
        return "array-literal"
    if FIXED_ARR_RE.search(line):
        return "fixed-array"
    if NEW_ARR_RE.search(line):
        return "heap-array"
    if SYS_RE.search(line):
        return "sys-builtin"
    if re.search(r"\(\*[A-Za-z_]", line) or "->" in line:
        return "class-pointer"
    if re.search(r"\barrLen\s*\(", line):
        return "arrLen"
    if re.search(r"\b(?:try|throw|catch|finally)\b", line):
        return "exception"
    if re.search(r"\benum\b", line):
        return "enum"
    if re.search(r"#asm|\basm\s*\{", line):
        return "asm"
    if re.search(r"\b[A-Za-z_][A-Za-z0-9_]*<[A-Z][A-Za-z0-9_, ]*>", line):
        return "generic"
    if re.search(r"^copy\s+class\b|\bextends\b|\boverride\b|\bsuper\b", line):
        return "inheritance"
    if re.search(r"\bstatic\b", line):
        return "static"
    if re.search(r"\bforeach\b", line):
        return "foreach"
    if phase in ("parse",):
        return "parse-error"
    if phase in ("emit",):
        return "emit-error"
    if phase in ("timeout", "oserror"):
        return phase
    return "other"


def blank_imports(lines):
    return "\n".join("" if re.match(r"^\s*import\b", l) else l for l in lines)


def peel_source(lines):
    text = blank_imports(lines)
    text = re.sub(r"\b([A-Za-z_][A-Za-z0-9_]*)&\s+([A-Za-z_])", r"\1 \2", text)
    cast_map = {"(u8)": "(char)", "(s8)": "(char)", "(u16)": "(s32)", "(s16)": "(s32)",
                "(u32)": "(s32)", "(usize)": "(s64)", "(ssize)": "(s64)", "(f32)": "(f64)"}
    for old, new in cast_map.items():
        text = text.replace(old, new)
    return text


def preprocess_library(lines):
    out = []
    for line in lines:
        st = line.strip()
        if re.match(r"^(?:package|import)\b", st) or re.match(r"^library\s+namespace\b", st):
            out.append("")
            continue
        if line.startswith("public ") or line.startswith("private "):
            line = line.split(" ", 1)[1]
        out.append(line)
    return "\n".join(out)


def display_stdlib_path(stdlib_path, rel):
    p = stdlib_path / rel
    try:
        return p.resolve().relative_to(REPO).as_posix()
    except ValueError:
        return str(p.resolve())


def error_location(err, fallback_source):
    if not err:
        return "-"
    f = err.get("file") or fallback_source
    line = err.get("line")
    col = err.get("col")
    if f is None:
        return "-"
    if line is None:
        return f
    if col is None:
        return "%s:%d" % (f, line)
    return "%s:%d:%d" % (f, line, col)


def compare_text(compare):
    if compare is None:
        return "not reached"
    if compare["same"]:
        return "same  stdout %s B / %s 行  rc %s  stderr %s" % (
            fmt_int(compare["oracle_stdout_bytes"]), fmt_int(compare["oracle_stdout_lines"]),
            "same" if compare["rc_same"] else "diff", "same" if compare["stderr_same"] else "diff")
    parts = []
    d = compare["first_diff"]
    if d:
        parts.append("stdout 首差 字节 %s / 行 %s  oracle=%s impl=%s  (长度 %s / %s)" % (
            fmt_int(d["offset"]), fmt_int(d["line"]),
            ("0x%02x" % d["oracle_byte"]) if d["oracle_byte"] is not None else "EOF",
            ("0x%02x" % d["impl_byte"]) if d["impl_byte"] is not None else "EOF",
            fmt_int(d["oracle_len"]), fmt_int(d["impl_len"])))
    if not compare["rc_same"]:
        parts.append("rc diff")
    if not compare["stderr_same"]:
        parts.append("stderr diff")
    return "diff  " + "  ".join(parts)


def make_source_entry(name, inv, src_path, src_lines):
    entry = {"name": name, "path": "selfhost/%s.mortise" % name,
             "lines": len(src_lines) - 1 if src_lines and src_lines[-1] == "" else len(src_lines),
             "bytes": src_path.stat().st_size if src_path.is_file() else 0}
    if inv is not None:
        entry["inventory"] = inv
    return entry


def inventory_summary(entries):
    totals = Counter()
    present = Counter()
    for e in entries:
        inv = e.get("inventory") or {}
        for key in ("refs", "heap_arrays", "array_literals", "fixed_arrays", "derefs",
                    "foreach", "classes", "interfaces", "implements", "globals",
                    "try", "throw", "catch", "finally", "enums", "annotations", "asm",
                    "generics", "copy_classes", "static"):
            totals[key] += inv.get(key, 0)
            if inv.get(key, 0):
                present[key] += 1
        totals["imports"] += len(inv.get("imports", []))
        if inv.get("imports"):
            present["imports"] += 1
        totals["sys"] += sum(inv.get("sys", {}).values())
        if inv.get("sys"):
            present["sys"] += 1
        totals["narrow_casts"] += count_narrow(inv.get("narrow_casts", {}))
        if inv.get("narrow_casts"):
            present["narrow_casts"] += 1
        totals["narrow_types"] += count_narrow(inv.get("narrow_types", {}))
        if inv.get("narrow_types"):
            present["narrow_types"] += 1
        totals["class_ptrs"] += sum(inv.get("class_ptrs", {}).values())
        if inv.get("class_ptrs"):
            present["class_ptrs"] += 1
        totals["helpers"] += sum(inv.get("helpers", {}).values())
        if inv.get("helpers"):
            present["helpers"] += 1
    return {"totals": dict(totals), "present": dict(present)}


def print_inventory(entries, libraries, args):
    print("自持自编译库存：%d 源（compiler/selfhost）" % len(entries))
    print("构造计量来自 C 版 --parse（仅语法；字符串/字符字面量剔除）；行/字节取源文件")
    print()
    for e in entries:
        inv = e.get("inventory") or {}
        print("%-8s %s  %s 行  %s import" % (e["name"], e["path"], fmt_int(e["lines"]), len(inv.get("imports", []))))
        if inv.get("imports"):
            print("  import : " + ", ".join(inv["imports"]))
        sys_part = "%d %s" % (sum(inv.get("sys", {}).values()), fmt_bracket(sorted(inv.get("sys", {}))))
        ncast = count_narrow(inv.get("narrow_casts", {}))
        ntype = count_narrow(inv.get("narrow_types", {}))
        print("  gaps   : ref %s (param %s, local %s, field %s) / new[] %s / sys:: %s / narrow-cast %s [%s] / narrow-type %s [%s] / clsptr %s [%s] / deref %s / helper %s / foreach %s / class %s / iface %s / global %s" % (
            fmt_int(inv.get("refs", 0)), fmt_int(inv.get("ref_params", 0)),
            fmt_int(inv.get("ref_locals", 0)), fmt_int(inv.get("ref_fields", 0)),
            fmt_int(inv.get("heap_arrays", 0)), sys_part, ncast,
            fmt_names(inv.get("narrow_casts", {})), ntype,
            fmt_names(inv.get("narrow_types", {})),
            sum(inv.get("class_ptrs", {}).values()), fmt_names(inv.get("class_ptrs", {})),
            inv.get("derefs", 0), sum(inv.get("helpers", {}).values()),
            inv.get("foreach", 0), inv.get("classes", 0), inv.get("interfaces", 0),
            inv.get("globals", 0)))
        if inv.get("helpers"):
            print("  helper : " + fmt_names(inv["helpers"]))
        locals_ = list(inv.get("local_helpers", []))
        if inv.get("arrlen_local"):
            locals_.append("arrLen")
        if locals_:
            print("  local  : " + ", ".join(sorted(locals_)))
    s = inventory_summary(entries)
    t = s["totals"]
    print()
    print("合计（选中 %d 源）: import %s / ref %s / new[] %s / sys:: %s / narrow-cast %s / narrow-type %s / clsptr %s / helper %s / foreach %s / class %s / iface %s / global %s" % (
        len(entries), fmt_int(t.get("imports", 0)), fmt_int(t.get("refs", 0)),
        fmt_int(t.get("heap_arrays", 0)), fmt_int(t.get("sys", 0)),
        fmt_int(t.get("narrow_casts", 0)), fmt_int(t.get("narrow_types", 0)),
        fmt_int(t.get("class_ptrs", 0)), fmt_int(t.get("helpers", 0)),
        fmt_int(t.get("foreach", 0)), fmt_int(t.get("classes", 0)),
        fmt_int(t.get("interfaces", 0)), fmt_int(t.get("globals", 0))))
    print("未出现（选中 %d 源）: try %s / throw %s / catch %s / finally %s / enum %s / generic %s / annotation %s / #asm %s / extends %s / override %s / static %s / copy-class %s / fixed[] %s / array-literal %s" % (
        len(entries), t.get("try", 0), t.get("throw", 0), t.get("catch", 0), t.get("finally", 0),
        t.get("enums", 0), t.get("generics", 0), t.get("annotations", 0), t.get("asm", 0),
        t.get("extends", 0), t.get("override", 0), t.get("static", 0),
        t.get("copy_classes", 0), t.get("fixed_arrays", 0), t.get("array_literals", 0)))
    if libraries:
        print()
        print("导入库（fs/system；import 展开候选源）:")
        for lib in libraries:
            inv = lib["inventory"]
            print("  %-42s %s 行  library %s / package %s  顶格 public/private %s/%s  ref %s / new[] %s / sys:: %s %s / narrow-cast %s [%s] / narrow-type %s [%s] / fixed[] %s / class %s / foreach %s" % (
                lib["display"], fmt_int(lib["lines"]), inv.get("library_decls", 0),
                inv.get("packages", 0), lib.get("top_public", 0), lib.get("top_private", 0),
                inv.get("refs", 0), inv.get("heap_arrays", 0),
                sum(inv.get("sys", {}).values()),
                fmt_bracket(sorted(inv.get("sys", {}))),
                count_narrow(inv.get("narrow_casts", {})),
                fmt_names(inv.get("narrow_casts", {})),
                count_narrow(inv.get("narrow_types", {})),
                fmt_names(inv.get("narrow_types", {})),
                inv.get("fixed_arrays", 0), inv.get("classes", 0),
                inv.get("foreach", 0)))
    print()


def inspect_libraries(oracle, stdlib_path, timeout):
    out = []
    for _, rel in LIB_FILES:
        p = stdlib_path / rel
        display = display_stdlib_path(stdlib_path, rel)
        lines = read_lines(p)
        r = run_cmd([oracle, "--parse", str(p.resolve())], timeout)
        if r["timeout"] or r["oserror"] or r["rc"] != 0:
            die("错误：C 版 --parse 库源失败：%s：%s" % (display, first_line(r["stderr"]) or "exit %s" % r["rc"]))
        inv = scan_ast(r["stdout"].decode("utf-8", errors="replace"), None)
        out.append({"display": display, "path": str(p.resolve()),
                    "lines": len(lines) - 1 if lines and lines[-1] == "" else len(lines),
                    "top_public": sum(1 for l in lines if l.startswith("public ")),
                    "top_private": sum(1 for l in lines if l.startswith("private ")),
                    "inventory": inv})
    return out


def run_inventory(args, oracle, stdlib_path, helper_names):
    entries = []
    for name in select_sources(args.only, args.limit):
        src_path = ROOT / "selfhost" / (name + ".mortise")
        src_lines = read_lines(src_path)
        r = run_cmd([oracle, "--parse", "selfhost/%s.mortise" % name], args.timeout)
        if r["timeout"] or r["oserror"] or r["rc"] != 0:
            die("错误：C 版 --parse 失败：%s：%s" % (name, first_line(r["stderr"]) or "exit %s" % r["rc"]))
        inv = scan_ast(r["stdout"].decode("utf-8", errors="replace"), helper_names)
        entries.append(make_source_entry(name, inv, src_path, src_lines))
    libraries = inspect_libraries(oracle, stdlib_path, args.timeout)
    if args.json:
        print(json.dumps({"mode": "inventory", "sources": entries, "libraries": libraries,
                          "summary": inventory_summary(entries)}, ensure_ascii=False, indent=2))
    else:
        print_inventory(entries, libraries, args)
    return 0


def select_sources(only, limit):
    names = list(SOURCE_ORDER)
    if only:
        keys = [k.strip().removesuffix(".mortise") for k in only.split(",") if k.strip()]
        unknown = [k for k in keys if k not in names]
        if unknown:
            die("错误：未知源：%s（可选：%s）" % (", ".join(unknown), ", ".join(SOURCE_ORDER)))
        names = [n for n in names if n in keys]
    if limit and limit > 0:
        names = names[:limit]
    if not names:
        die("错误：选中的源为空")
    return names


def parse_variants(raw):
    if raw is None or raw == "all":
        return list(DIAG_VARIANTS)
    keys = [k.strip() for k in raw.split(",") if k.strip()]
    known = {"all", "direct"} | set(DIAG_VARIANTS)
    unknown = [k for k in keys if k not in known]
    if unknown:
        die("错误：未知变体：%s（可选：all, direct, %s）" % (", ".join(unknown), ", ".join(DIAG_VARIANTS)))
    if "all" in keys:
        return list(DIAG_VARIANTS)
    return [k for k in DIAG_VARIANTS if k in keys]


def probe_source(name, oracle, selfhost, stdlib_arg, stdlib_path, variants, tmp, helper_names, timeout):
    src_rel = "selfhost/%s.mortise" % name
    src_path = ROOT / src_rel
    src_lines = read_lines(src_path)
    src_map = build_file_map([(src_rel, src_rel), (src_path.resolve(), src_rel)])
    r = run_cmd([oracle, "--parse", src_rel], timeout)
    if r["timeout"] or r["oserror"] or r["rc"] != 0:
        die("错误：C 版 --parse 失败：%s：%s" % (name, first_line(r["stderr"]) or "exit %s" % r["rc"]))
    inv = scan_ast(r["stdout"].decode("utf-8", errors="replace"), helper_names)
    locals_ = inv.get("local_helpers", []) + (["arrLen"] if inv.get("arrlen_local") else [])

    oracle_run = run_cmd([oracle] + FLAGS + ["--stdlib", stdlib_arg, src_rel], timeout)
    oracle_ok = oracle_run["rc"] == 0 and not oracle_run["timeout"] and not oracle_run["oserror"]
    oracle_err = None if oracle_ok else parse_oracle_error(oracle_run)

    direct_run = run_cmd([selfhost] + FLAGS + ["--stdlib", stdlib_arg, src_rel], timeout)
    direct_ok = direct_run["rc"] == 0 and not direct_run["timeout"] and not direct_run["oserror"]
    direct_err = None if direct_ok else parse_selfhost_error(direct_run, src_map)
    direct_line = line_from_source(name, direct_err.get("line")) if direct_err else ""
    direct_tag = classify_error(direct_err, direct_line, helper_names, locals_) if direct_err else None
    compare = compare_outputs(oracle_run, direct_run) if (oracle_ok and direct_ok) else None
    if direct_ok and oracle_ok and not compare["same"]:
        direct_tag = "byte-diff"
    direct_blocker = None
    if not oracle_ok:
        direct_blocker = "oracle-error"
    if not direct_ok:
        direct_blocker = direct_tag or "direct-fail"
    elif oracle_ok and compare and not compare["same"]:
        direct_blocker = "byte-diff"
    ready = bool(oracle_ok and direct_ok and compare and compare["same"])

    result = {
        "name": name, "path": src_rel, "lines": len(src_lines) - 1 if src_lines and src_lines[-1] == "" else len(src_lines),
        "bytes": src_path.stat().st_size, "inventory": inv,
        "oracle": {"ok": oracle_ok, "rc": oracle_run["rc"], "stdout_lines": oracle_run["stdout"].count(b"\n"),
                   "stdout_bytes": len(oracle_run["stdout"]), "elapsed": oracle_run["elapsed"],
                   "error": oracle_err},
        "direct": {"ok": direct_ok, "rc": direct_run["rc"], "stdout_lines": direct_run["stdout"].count(b"\n"),
                   "stdout_bytes": len(direct_run["stdout"]), "elapsed": direct_run["elapsed"],
                   "error": direct_err, "tag": direct_tag},
        "compare": compare, "blocker": direct_blocker, "ready": ready, "variants": {},
    }

    for v in variants:
        if v == "skip":
            text = blank_imports(src_lines)
            d = tmp / "skip"
            d.mkdir(parents=True, exist_ok=True)
            p = d / (name + ".mortise")
            p.write_text(text, encoding="utf-8")
            fmap = build_file_map([(p, src_rel)])
            run = run_cmd([selfhost] + FLAGS + [str(p)], timeout)
            err = parse_selfhost_error(run, fmap) if run["rc"] != 0 or run["timeout"] or run["oserror"] else None
            line_text = line_from_source(name, err.get("line")) if err else ""
            tag = classify_error(err, line_text, helper_names, locals_) if err else None
        elif v == "peel":
            text = peel_source(src_lines)
            d = tmp / "peel"
            d.mkdir(parents=True, exist_ok=True)
            p = d / (name + ".mortise")
            p.write_text(text, encoding="utf-8")
            fmap = build_file_map([(p, src_rel)])
            run = run_cmd([selfhost] + FLAGS + [str(p)], timeout)
            err = parse_selfhost_error(run, fmap) if run["rc"] != 0 or run["timeout"] or run["oserror"] else None
            line_text = line_from_source(name, err.get("line")) if err else ""
            tag = classify_error(err, line_text, helper_names, locals_) if err else None
        elif v == "expand":
            d = tmp / "expand"
            d.mkdir(parents=True, exist_ok=True)
            entries = []
            inputs = []
            for lib_name, rel in LIB_FILES:
                lp = stdlib_path / rel
                display = display_stdlib_path(stdlib_path, rel)
                pre = d / (lib_name + ".mortise")
                pre.write_text(preprocess_library(read_lines(lp)), encoding="utf-8")
                entries.append((pre, display))
                inputs.append(str(pre))
            sp = d / (name + ".mortise")
            sp.write_text(blank_imports(src_lines), encoding="utf-8")
            entries.append((sp, src_rel))
            fmap = build_file_map(entries)
            run = run_cmd([selfhost] + FLAGS + inputs + [str(sp)], timeout)
            err = parse_selfhost_error(run, fmap) if run["rc"] != 0 or run["timeout"] or run["oserror"] else None
            line_text = line_at(err.get("file"), err.get("line")) if err else ""
            if not line_text and err and err.get("line"):
                line_text = line_from_source(name, err.get("line"))
            tag = classify_error(err, line_text, helper_names, locals_) if err else None
        elif v == "feed-libs":
            d = tmp / "feed-libs"
            d.mkdir(parents=True, exist_ok=True)
            sp = d / (name + ".mortise")
            sp.write_text(blank_imports(src_lines), encoding="utf-8")
            entries = []
            inputs = []
            for lib_name, rel in LIB_FILES:
                lp = stdlib_path / rel
                display = display_stdlib_path(stdlib_path, rel)
                raw_arg = os.path.join(stdlib_arg, rel)
                entries.append((raw_arg, display))
                entries.append((lp, display))
                inputs.append(raw_arg)
            entries.append((sp, src_rel))
            fmap = build_file_map(entries)
            run = run_cmd([selfhost] + FLAGS + inputs + [str(sp)], timeout)
            err = parse_selfhost_error(run, fmap) if run["rc"] != 0 or run["timeout"] or run["oserror"] else None
            line_text = line_at(err.get("file"), err.get("line")) if err else ""
            if not line_text and err and err.get("line"):
                line_text = line_from_source(name, err.get("line"))
            tag = classify_error(err, line_text, helper_names, locals_) if err else None
        else:
            continue
        ok = run["rc"] == 0 and not run["timeout"] and not run["oserror"]
        result["variants"][v] = {"ok": ok, "rc": run["rc"],
                                 "stdout_lines": run["stdout"].count(b"\n"),
                                 "stdout_bytes": len(run["stdout"]),
                                 "elapsed": run["elapsed"], "error": err, "tag": tag}
    return result


def variant_summary(results, variants):
    out = {}
    for v in variants:
        tags = Counter()
        ok = 0
        fail = 0
        for r in results:
            vr = r["variants"].get(v)
            if vr is None:
                continue
            if vr["ok"]:
                ok += 1
            else:
                fail += 1
                tags[vr.get("tag") or "other"] += 1
        out[v] = {"ok": ok, "fail": fail, "tags": dict(tags)}
    return out


def print_check(results, args, variants):
    print("自持自编译探针：%d 源；oracle %s；impl %s；flags %s" % (
        len(results), args.oracle, args.selfhost, " ".join(FLAGS)))
    print("oracle 附加 --stdlib %s；C 版 --no-gc 保留整个标准库；direct 路径做 stdout/stderr/退出码对拍" % args.stdlib)
    print("变体仅作诊断：skip 置空 import；peel 改引用与窄转换；expand/feed-libs 改库输入；均不参与对拍")
    if args.only or args.limit:
        print("选中：%s" % ", ".join(r["name"] for r in results))
    print()
    for r in results:
        print("=== %s  %s  %s 行  %s import ===" % (
            r["name"], r["path"], fmt_int(r["lines"]), len(r["inventory"].get("imports", []))))
        o = r["oracle"]
        if o["ok"]:
            print("  oracle    : emit ok  %s 行  %s B  %.2f s" % (
                fmt_int(o["stdout_lines"]), fmt_int(o["stdout_bytes"]), o["elapsed"]))
        else:
            e = o["error"] or {}
            print("  oracle    : emit fail  %s  %s  [%s]" % (
                e.get("phase"), e.get("message"), "oracle-error"))
        d = r["direct"]
        if d["ok"]:
            print("  direct    : emit ok  %s 行  %s B  %.2f s" % (
                fmt_int(d["stdout_lines"]), fmt_int(d["stdout_bytes"]), d["elapsed"]))
        else:
            e = d["error"] or {}
            src = r["path"]
            print("  direct    : fail  %s  %s  %s  [%s]" % (
                e.get("phase"), error_location(e, src), e.get("message"), d.get("tag") or "-"))
        for v in variants:
            vr = r["variants"].get(v)
            if vr is None:
                continue
            if vr["ok"]:
                print("  %-9s : emit ok  %s 行  %s B  %.2f s  (诊断改写，不参与对拍)" % (
                    v, fmt_int(vr["stdout_lines"]), fmt_int(vr["stdout_bytes"]), vr["elapsed"]))
            else:
                e = vr["error"] or {}
                src = r["path"]
                print("  %-9s : fail  %s  %s  %s  [%s]" % (
                    v, e.get("phase"), error_location(e, src), e.get("message"), vr.get("tag") or "-"))
        if r["compare"]:
            print("  compare   : " + compare_text(r["compare"]))
        else:
            why = "oracle emit fail" if not r["oracle"]["ok"] else ("direct emit fail" if not r["direct"]["ok"] else "no compare")
            print("  compare   : not reached  (%s)" % why)
        inv = r["inventory"]
        ncast = count_narrow(inv.get("narrow_casts", {}))
        ntype = count_narrow(inv.get("narrow_types", {}))
        print("  gaps      : ref %s (param %s, local %s) / new[] %s / sys:: %s %s / narrow-cast %s [%s] / narrow-type %s [%s] / clsptr %s [%s] / deref %s / helper %s / foreach %s / class %s / iface %s / global %s" % (
            fmt_int(inv.get("refs", 0)), fmt_int(inv.get("ref_params", 0)),
            fmt_int(inv.get("ref_locals", 0)), fmt_int(inv.get("heap_arrays", 0)),
            sum(inv.get("sys", {}).values()), fmt_bracket(sorted(inv.get("sys", {}))),
            ncast, fmt_names(inv.get("narrow_casts", {})), ntype,
            fmt_names(inv.get("narrow_types", {})),
            sum(inv.get("class_ptrs", {}).values()), fmt_names(inv.get("class_ptrs", {})),
            inv.get("derefs", 0), sum(inv.get("helpers", {}).values()),
            inv.get("foreach", 0), inv.get("classes", 0), inv.get("interfaces", 0),
            inv.get("globals", 0)))
        if inv.get("helpers"):
            print("  helper    : " + fmt_names(inv["helpers"]))
        locals_ = list(inv.get("local_helpers", []))
        if inv.get("arrlen_local"):
            locals_.append("arrLen")
        if locals_:
            print("  local     : " + ", ".join(sorted(locals_)))
    print()
    print("汇总")
    print("  oracle emit 成功 : %d / %d" % (sum(1 for r in results if r["oracle"]["ok"]), len(results)))
    print("  direct emit 成功 : %d / %d" % (sum(1 for r in results if r["direct"]["ok"]), len(results)))
    print("  逐字节一致       : %d / %d" % (sum(1 for r in results if r["ready"]), len(results)))
    print("  自编译就绪       : %d / %d" % (sum(1 for r in results if r["ready"]), len(results)))
    direct_tags = Counter(r["blocker"] for r in results if r["blocker"])
    print("  首阻断 direct    : %s" % (", ".join("%s %d" % (k, direct_tags[k]) for k in sorted(direct_tags)) if direct_tags else "-"))
    vs = variant_summary(results, variants)
    for v in variants:
        tags = vs[v]["tags"]
        print("  变体 %-9s   : emit 成功 %d / %d；首阻断 %s" % (
            v, vs[v]["ok"], len(results),
            ", ".join("%s %d" % (k, tags[k]) for k in sorted(tags)) if tags else "-"))
    invs = inventory_summary(results)
    t = invs["totals"]
    print("  库存合计         : ref %s / new[] %s / sys:: %s / narrow-cast %s / narrow-type %s / clsptr %s / deref %s / helper %s / import %s" % (
        fmt_int(t.get("refs", 0)), fmt_int(t.get("heap_arrays", 0)), fmt_int(t.get("sys", 0)),
        fmt_int(t.get("narrow_casts", 0)), fmt_int(t.get("narrow_types", 0)),
        fmt_int(t.get("class_ptrs", 0)), fmt_int(t.get("derefs", 0)),
        fmt_int(t.get("helpers", 0)), fmt_int(t.get("imports", 0))))
    print()


def feature_selection(only, limit):
    cases = list(FEATURE_CASES)
    if only:
        keys = [k.strip() for k in only.split(",") if k.strip()]
        names = {c[0] for c in cases}
        groups = {c[1] for c in cases}
        unknown = [k for k in keys if k not in names and k not in groups]
        if unknown:
            die("错误：未知用例或族：%s" % ", ".join(unknown))
        cases = [c for c in cases if c[0] in keys or c[1] in keys]
    if limit and limit > 0:
        cases = cases[:limit]
    if not cases:
        die("错误：选中的用例为空")
    return cases


def run_features(args, oracle, selfhost, stdlib_arg, tmp, helper_names):
    cases = feature_selection(args.only, args.limit)
    fdir = tmp / "features"
    fdir.mkdir(parents=True, exist_ok=True)
    out = []
    for name, group, source, use_stdlib in cases:
        p = fdir / (name + ".mortise")
        p.write_text(source + "\n", encoding="utf-8")
        display = "feature/%s.mortise" % name
        fmap = build_file_map([(p, display)])
        extra = ["--stdlib", stdlib_arg] if use_stdlib else []
        crun = run_cmd([oracle] + FLAGS + extra + [str(p)], args.timeout)
        irun = run_cmd([selfhost] + FLAGS + extra + [str(p)], args.timeout)
        c_ok = crun["rc"] == 0 and not crun["timeout"] and not crun["oserror"]
        i_ok = irun["rc"] == 0 and not irun["timeout"] and not irun["oserror"]
        c_err = None if c_ok else parse_oracle_error(crun)
        i_err = None if i_ok else parse_selfhost_error(irun, fmap)
        line_text = source
        if i_err and i_err.get("line"):
            parts = source.split("\n")
            if 1 <= i_err["line"] <= len(parts):
                line_text = parts[i_err["line"] - 1]
        tag = classify_error(i_err, line_text, helper_names, set()) if i_err else None
        diff = None
        compare = None
        if c_ok and i_ok:
            compare = compare_outputs(crun, irun)
            diff = compare["first_diff"]
        if not c_ok:
            status = "c-reject"
        elif not i_ok:
            status = "fail"
        elif compare and compare["same"]:
            status = "same"
        else:
            status = "diff"
        out.append({"name": name, "group": group, "status": status,
                    "c_ok": c_ok, "impl_ok": i_ok, "c_error": c_err, "impl_error": i_err,
                    "tag": tag, "compare": compare, "first_diff": diff,
                    "impl_elapsed": irun["elapsed"], "c_elapsed": crun["elapsed"]})
    summary = {"cases": len(out),
               "c_ok": sum(1 for r in out if r["c_ok"]),
               "impl_ok": sum(1 for r in out if r["impl_ok"]),
               "same": sum(1 for r in out if r["status"] == "same"),
               "diff": sum(1 for r in out if r["status"] == "diff"),
               "fail": sum(1 for r in out if r["status"] == "fail"),
               "c_reject": sum(1 for r in out if r["status"] == "c-reject"),
               "tags": dict(Counter(r["tag"] for r in out if r["status"] == "fail"))}
    if args.json:
        print(json.dumps({"mode": "features", "cases": out, "summary": summary},
                         ensure_ascii=False, indent=2))
    else:
        print("特性能力探针：%d 用例；C 版与自持同参数 --emit --no-gc --no-opt --no-icf；单文件；import 用例带 --stdlib %s" % (
            len(out), args.stdlib))
        print()
        print("%-20s %-10s %-5s %-5s %-8s %s" % ("用例", "族", "C", "impl", "结果", "首个差异 / 错误"))
        for r in out:
            c = "ok" if r["c_ok"] else "fail"
            i = "ok" if r["impl_ok"] else "fail"
            if r["status"] in ("fail", "c-reject"):
                e = r["impl_error"] if r["status"] == "fail" else r["c_error"]
                e = e or {}
                loc = error_location(e, "feature/%s.mortise" % r["name"])
                info = "%s  %s  %s  [%s]" % (e.get("phase"), loc, e.get("message"), r["tag"] or "-")
            elif r["status"] == "diff":
                d = r["first_diff"] or {}
                info = "字节 %s / 行 %s  oracle=%s impl=%s" % (
                    fmt_int(d.get("offset", 0)), fmt_int(d.get("line", 0)),
                    ("0x%02x" % d["oracle_byte"]) if d.get("oracle_byte") is not None else "EOF",
                    ("0x%02x" % d["impl_byte"]) if d.get("impl_byte") is not None else "EOF")
            else:
                info = ""
            print("%-20s %-10s %-5s %-5s %-8s %s" % (r["name"], r["group"], c, i, r["status"], info))
        print()
        print("汇总: 用例 %d / C 通过 %d / impl 一致 %d / impl 差异 %d / impl 失败 %d / C 拒绝 %d" % (
            summary["cases"], summary["c_ok"], summary["same"], summary["diff"],
            summary["fail"], summary["c_reject"]))
        if summary["tags"]:
            print("失败归因: " + ", ".join("%s %d" % (k, summary["tags"][k]) for k in sorted(summary["tags"])))
    if summary["c_reject"]:
        return 1
    return 0


def main():
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--inventory", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--features", action="store_true")
    ap.add_argument("--only", default="")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--variant", default="all")
    ap.add_argument("--oracle", default="build/mortisec")
    ap.add_argument("--selfhost", default=DEFAULT_SELFHOST)
    ap.add_argument("--stdlib", default=DEFAULT_STDLIB)
    ap.add_argument("--timeout", type=float, default=300.0)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    modes = [args.inventory, args.check, args.features]
    if sum(1 for m in modes if m) > 1:
        die("错误：模式冲突：--inventory / --check / --features 取一")
    mode = "check" if args.check else ("features" if args.features else "inventory")
    if args.limit < 0:
        die("错误：--limit 需为非负数")
    if args.timeout <= 0:
        die("错误：--timeout 需为正数")

    oracle = resolve_exe(args.oracle)
    if oracle is None:
        die("错误：找不到 C 版 oracle：%s（先 cd compiler && make -j8）" % args.oracle)
    selfhost = None
    if mode in ("check", "features"):
        selfhost = resolve_exe(args.selfhost)
        if selfhost is None:
            die("错误：找不到自持 codegen：%s（先 ./build/mortisec --elf --stdlib ../stdlib/mortise selfhost/codegen.mortise -o build/selfhost-codegen）" % args.selfhost)
    stdlib_path, stdlib_arg = resolve_stdlib(args.stdlib)
    if stdlib_path is None:
        die("错误：找不到标准库目录：%s" % args.stdlib)
    for _, rel in LIB_FILES:
        if not (stdlib_path / rel).is_file():
            die("错误：缺少标准库源：%s" % (stdlib_path / rel))

    helper_names = load_helper_names(stdlib_path)
    variants = parse_variants(args.variant) if mode == "check" else []

    tmp = None
    if mode in ("check", "features"):
        tmp = Path(tempfile.mkdtemp(prefix="mortise-selfcompile-"))
    try:
        if mode == "inventory":
            return run_inventory(args, oracle, stdlib_path, helper_names)
        if mode == "features":
            return run_features(args, oracle, selfhost, stdlib_arg, tmp, helper_names)
        names = select_sources(args.only, args.limit)
        results = [probe_source(n, oracle, selfhost, stdlib_arg, stdlib_path, variants, tmp, helper_names, args.timeout)
                   for n in names]
        failed = [r for r in results if not r["ready"]]
        if args.json:
            payload = {"mode": "check",
                       "flags": FLAGS, "stdlib": args.stdlib,
                       "oracle": str(oracle), "impl": str(selfhost),
                       "variants": variants,
                       "sources": results,
                       "summary": {"sources": len(results),
                                   "oracle_ok": sum(1 for r in results if r["oracle"]["ok"]),
                                   "direct_ok": sum(1 for r in results if r["direct"]["ok"]),
                                   "ready": sum(1 for r in results if r["ready"]),
                                   "compare_same": sum(1 for r in results if r["ready"]),
                                   "blockers": dict(Counter(r["blocker"] for r in results if r["blocker"])),
                                   "variants": variant_summary(results, variants),
                                   "inventory": inventory_summary(results)}}
            print(json.dumps(payload, ensure_ascii=False, indent=2))
        else:
            print_check(results, args, variants)
        return 0 if not failed else 1
    finally:
        if tmp is not None:
            if args.keep:
                sys.stderr.write("临时目录: %s\n" % tmp)
            else:
                shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
