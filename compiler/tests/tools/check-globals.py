#!/usr/bin/env python3
"""全局数据 / readonly / 指针整数互转 / ABI 4 元数据回归

覆盖：
  - 全局标量读写与常量初值（算术位运算折叠、final 常量全局引用）
  - .data / .bss / .rodata 段（readelf / objdump 符号节）
  - 字符串全局（char[] 长度 = 字符数不含 NUL；写字符串字面量为 UB，只检查 --check）
  - 静态数组全局（长度头 arrLen / foreach / 元素访问；final 只锁绑定不锁元素）
  - copy class 全局（零初始化 .bss）
  - final 赋值报错；readonly 全局 / 字段 / 元素 / 深只读写入报错
  - 可变 → 只读传参允许；只读 → 可变拒绝
  - 整数 ↔ 指针显式转换；窄化指针→整数仍拒绝
  - 导出数据简单名（nm），与 C / 汇编链接运行；extern 数据（C / 汇编提供）
  - extern 数组符号约定（符号指向元素，[sym-8] 为长度头）
  - 库元数据 var / exp / ext 行、无 namespace 的 export 进 exp、ABI 4 拒绝 ABI 2
  - --lib 消费导入全局（读写、只读拒绝、字符串长度）
  - --gc 保留 export 全局
"""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.path.join(ROOT, "build", "mortisec")


def run(args):
    return subprocess.run(args, capture_output=True, text=True)


def write(path, text):
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)


def section_of(obj, sym):
    p = run(["objdump", "-t", obj])
    if p.returncode != 0:
        return None
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[-1] == sym:
            return parts[-3]
    return None


def nm_type(obj, sym):
    p = run(["nm", obj])
    if p.returncode != 0:
        return None
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[-1] == sym:
            return parts[-2]
    return None


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-globals-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(globals): " + label)
        else:
            bad += 1
            print("FAIL(globals): " + label + (("：" + detail) if detail else ""))

    def check_case(label, src, want_ok, needle=None):
        path = os.path.join(tmp, "case.mortise")
        write(path, src)
        p = run([BIN, "--check", path])
        text = p.stdout + p.stderr
        if want_ok:
            report(p.returncode == 0 and "semantic check passed" in text, label, text.strip())
        else:
            report(p.returncode != 0 and (needle is None or needle in text), label, text.strip())

    # ---------------- 正例 --check ----------------
    ok_src = """package demo.g;
namespace g;
copy class Vec { public s32 x; public s32 y; }
global s32 data1 = 5;
global s32 data_expr = (0xF0 & 0x3C) | (1 << 2);
global s32 bss1;
global s32 zero1 = 0;
global readonly s32 ro1 = 7;
global final readonly char[] rmsg = "hi";
global char[] msg = "hi";
global final s32 fin = 3;
global final u64 BASE = 0x10;
global u64 DERIVED = BASE + 6;
global s32 arr[4];
global final s32 farr[2];
global Vec gv;
global s32* ptrg = (s32*)0x1234;
s32 sumarr(s32[] a) { s32 n = 0; foreach (s32 v in a) { n = n + v; } return n; }
s32 main() {
    s32 y = ro1;
    s32 z = data1;
    return y + z;
}
"""
    check_case("全局标量/常量/数组/copy class/readonly 正例 --check", ok_src, True)

    check_case("可变 → 只读传参允许",
               "void f(readonly char[] s) { s32 n = 0; foreach (char c in s) { n = n + 1; } }\n"
               "s32 main() { char[] x = \"a\"; f(x); return 0; }\n", True)

    check_case("只读标量读取为值副本（可赋给 s32）",
               "global readonly s32 ro = 3;\ns32 main() { s32 x = ro; return x; }\n", True)

    check_case("字符串字面量写入不拒绝（UB，--check 通过）",
               "s32 main() { char[] s = \"abc\"; s[0] = 'X'; return 0; }\n", True)

    check_case("整数 → 指针 / 指针 → 整数显式转换允许",
               "s32 main() { s32* p = (s32*)0x1000; uptr a = (uptr)p; u32* q = (u32*)(u64)a; return 0; }\n",
               True)

    check_case("extern 数据声明（访问修饰符任意顺序 / 数组）允许",
               "extern public s32 cvar;\npublic extern s32 cvar2;\n"
               "extern s32[] extarr;\ns32 main() { return cvar + cvar2; }\n", True)

    # ---------------- 诊断 ----------------
    check_case("冲突：export + extern global",
               "export extern global s32 x = 1;\n", False,
               "only one of 'export' or 'extern' is allowed on a global declaration")
    check_case("重复：访问修饰符",
               "public private global s32 x = 1;\n", False, "duplicate access modifier")
    check_case("重复：global",
               "global global s32 x = 1;\n", False, "duplicate 'global'")
    check_case("重复：final",
               "global final final s32 x = 0;\n", False, "duplicate 'final'")
    check_case("export 数据缺 global",
               "export s32 x = 1;\n", False, "'export' data declaration requires 'global'")
    check_case("global 用在类上",
               "global class C { }\n", False, "'global' is only allowed on data declarations")
    check_case("拥有类（非 copy class）全局拒绝",
               "class C { public s32 v; }\nglobal C c;\n", False,
               "global data of owning class type")
    check_case("全局非常量初值拒绝",
               "s32 f() { return 1; }\nglobal s32 x = f();\n", False,
               "global initializer is not a constant expression")
    check_case("引用非 final 全局不算常量",
               "global s32 nf = 1;\nglobal s32 y = nf;\n", False,
               "global initializer is not a constant expression")
    check_case("final 全局赋值报错",
               "global final s32 f = 1;\ns32 main() { f = 2; return 0; }\n", False,
               "cannot assign to 'final' variable 'f'")
    check_case("readonly 全局赋值报错",
               "global readonly s32 r = 1;\ns32 main() { r = 2; return 0; }\n", False,
               "cannot assign to 'readonly' value 'r'")
    check_case("readonly 字段构造函数外写入报错",
               "class C { readonly s32 r; C() { this.r = 1; } }\n"
               "s32 main() { C c = new C(); c.r = 2; return 0; }\n", False,
               "cannot assign to 'readonly' field 'r'")
    check_case("readonly 对象字段写入报错（深只读）",
               "class C { public s32 v; }\ns32 main() { C c = new C(); readonly C& r = c; r.v = 2; return 0; }\n",
               False, "cannot assign to a field of a 'readonly' value")
    check_case("readonly 数组元素写入报错",
               "global readonly s32 ra[2];\ns32 main() { ra[0] = 1; return 0; }\n", False,
               "cannot assign to an element of a 'readonly' value")
    check_case("readonly 指针目标写入报错",
               "global s32 x = 1;\ns32 main() { readonly s32* p = &x; *p = 3; return 0; }\n", False,
               "cannot assign through a 'readonly' pointer")
    check_case("只读 → 可变传参拒绝",
               "void g(char[] s) { }\ns32 main() { readonly char[] r = \"a\"; g(r); return 0; }\n",
               False, "got 'readonly char[]'")
    check_case("指针 → 窄整数仍拒绝",
               "s32 main() { s32* p = (s32*)0x1000; u8 x = (u8)p; return 0; }\n", False,
               "cannot cast pointer-like value")
    check_case("readonly 指针对象绑定可重绑（final 管绑定）",
               "class C { public s32 v; }\ns32 main() { readonly C* p = null; C c = new C(); p = &c; return 0; }\n",
               True)

    # ---------------- 运行期：标量 / 常量 / 数组 / 字符串 / copy class / 转换 ----------------
    run_src = """package demo.r;
namespace g;
copy class Vec { public s32 x; public s32 y; }
global s32 data1 = 5;
global s32 data_expr = (0xF0 & 0x3C) | (1 << 2);
global s32 bss1;
global s32 zero1 = 0;
global readonly s32 ro1 = 7;
global final readonly char[] rmsg = "hi";
global char[] msg = "hi";
global final s32 fin = 3;
global final u64 BASE = 0x10;
global u64 DERIVED = BASE + 6;
global s32 arr[4];
global final s32 farr[2];
global Vec gv;
global s32* ptrg = (s32*)0x1234;
s32 sumarr(s32[] a) { s32 n = 0; foreach (s32 v in a) { n = n + v; } return n; }
s32 main() {
    data1 = data1 + 1;
    bss1 = 9;
    if (data_expr != 52) return 1;
    if (zero1 != 0) return 2;
    if (bss1 != 9) return 3;
    if (ro1 != 7) return 4;
    if (fin != 3) return 5;
    if (BASE != 16 || DERIVED != 22) return 6;
    s32 y = ro1;
    if (y != 7) return 7;
    arr[0] = 1; arr[1] = 2; arr[2] = 3; arr[3] = 4;
    if (sumarr(arr) != 10) return 8;
    farr[0] = 5; farr[1] = 6;
    if (farr[0] + farr[1] != 11) return 9;
    s32 n = 0;
    foreach (char c in msg) { n = n + 1; }
    if (n != 2) return 10;
    msg[0] = 'H';
    if (msg[0] != 'H') return 11;
    n = 0;
    foreach (char c in rmsg) { n = n + 1; }
    if (n != 2) return 12;
    gv.x = 3; gv.y = 4;
    if (gv.x + gv.y != 7) return 13;
    ptrg = (s32*)0x1234;
    if ((uptr)ptrg != 0x1234) return 14;
    s32 slot = 5;
    uptr ad = (uptr)&slot;
    s32* p = (s32*)ad;
    *p = *p + 2;
    if (slot != 7) return 15;
    return data1 - 6;
}
"""
    run_path = os.path.join(tmp, "run.mortise")
    write(run_path, run_src)
    run_elf = os.path.join(tmp, "run.elf")
    p = run([BIN, "--elf", run_path, "-o", run_elf])
    report(p.returncode == 0, "全局运行期夹具编译", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        os.chmod(run_elf, 0o755)
        rr = subprocess.run([run_elf], capture_output=True)
        report(rr.returncode == 0, "全局标量/常量/数组/字符串/copy class/指针转换运行退出 0",
               "got %d" % rr.returncode)

    # ---------------- 段检查（--obj + objdump 符号节） ----------------
    sec_src = """package demo.s;
namespace g;
copy class Vec { public s32 x; }
public global s32 data1 = 5;
public global s32 bss1;
public global s32 zero1 = 0;
public global readonly s32 ro1 = 7;
public global final readonly char[] rmsg = "hi";
public global char[] msg = "hi";
public global Vec gv;
s32 main() { return data1; }
"""
    sec_path = os.path.join(tmp, "sec.mortise")
    write(sec_path, sec_src)
    sec_obj = os.path.join(tmp, "sec.o")
    p = run([BIN, "--obj", sec_path, "-o", sec_obj])
    report(p.returncode == 0, "段检查夹具 --obj 编译", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        expect = {
            "demo$s$g$data1": ".data",
            "demo$s$g$bss1": ".bss",
            "demo$s$g$zero1": ".bss",
            "demo$s$g$ro1": ".rodata",
            "demo$s$g$rmsg": ".rodata",
            "demo$s$g$msg": ".data",
            "demo$s$g$gv": ".bss",
        }
        for sym, want in expect.items():
            got = section_of(sec_obj, sym)
            report(got == want, "符号节 %s = %s" % (sym, want), str(got))

    # ---------------- 字符串字面量进 .rodata ----------------
    lit_src = """package demo.lit;
library namespace api;
public export char[] lit() { return "abc"; }
"""
    lit_path = os.path.join(tmp, "lit.mortise")
    write(lit_path, lit_src)
    lit_obj = os.path.join(tmp, "lit.o")
    p = run([BIN, "--obj", lit_path, "-o", lit_obj])
    report(p.returncode == 0, "字符串字面量库单元 --obj 编译", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        dump = run(["objdump", "-s", "-j", ".rodata", lit_obj])
        hexs = re.sub(r"\s+", "", dump.stdout).lower()
        report(dump.returncode == 0 and "61626300" in hexs,
               "字符串字面量字节在 .rodata", dump.stdout[:300])

    # ---------------- 导出数据 + C/汇编链接；extern 数据 ----------------
    ext_src = """package demo.ext;
namespace api;
export global s32 mg = 5;
extern s32 cg;
extern s32 cget();
s32 main() { mg = mg + 1; s32 v = cget(); return mg + cg + v; }
"""
    caller_c = """int cg = 10;
extern int mg;
int cget(void) { return mg; }
"""
    ext_path = os.path.join(tmp, "ext.mortise")
    write(ext_path, ext_src)
    ext_obj = os.path.join(tmp, "ext.o")
    p = run([BIN, "--obj", ext_path, "-o", ext_obj])
    report(p.returncode == 0, "导出/外部数据夹具 --obj 编译", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        report(nm_type(ext_obj, "mg") in ("D", "d"), "export 数据符号 nm 类型 D", str(nm_type(ext_obj, "mg")))
        report(nm_type(ext_obj, "cg") == "U" and nm_type(ext_obj, "cget") == "U",
               "extern 数据/函数为未定义引用 U",
               str((nm_type(ext_obj, "cg"), nm_type(ext_obj, "cget"))))
        c_o = os.path.join(tmp, "caller.o")
        cc = os.path.join(tmp, "caller.c")
        write(cc, caller_c)
        report(run(["gcc", "-c", cc, "-o", c_o]).returncode == 0, "C 调用方编译通过")
        elf = os.path.join(tmp, "ext.elf")
        p2 = run(["ld", "-e", "_start", "-o", elf, ext_obj, c_o])
        report(p2.returncode == 0, "C 提供 extern 数据并读取 export 数据链接通过", p2.stderr.strip())
        if p2.returncode == 0:
            os.chmod(elf, 0o755)
            rr = subprocess.run([elf], capture_output=True)
            report(rr.returncode == 22, "C 调 export 数据 + Mortise 读 extern 数据运行退出 22",
                   "got %d" % rr.returncode)

    # 汇编提供 extern 数据
    asm_src = """extern s32 asm_global;
s32 main() { return asm_global + 1; }
"""
    asm_path = os.path.join(tmp, "asmdata.mortise")
    write(asm_path, asm_src)
    asm_obj = os.path.join(tmp, "asmdata.o")
    p = run([BIN, "--obj", asm_path, "-o", asm_obj])
    report(p.returncode == 0, "--obj 引用汇编 extern 数据", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        provider = os.path.join(tmp, "provider.s")
        write(provider, ".data\n.global asm_global\nasm_global:\n    .long 41\n")
        p_o = os.path.join(tmp, "provider.o")
        report(run(["gcc", "-c", provider, "-o", p_o]).returncode == 0, "汇编数据提供方编译通过")
        elf = os.path.join(tmp, "asmdata.elf")
        p2 = run(["ld", "-e", "_start", "-o", elf, asm_obj, p_o])
        report(p2.returncode == 0, "汇编 extern 数据链接通过", p2.stderr.strip())
        if p2.returncode == 0:
            os.chmod(elf, 0o755)
            rr = subprocess.run([elf], capture_output=True)
            report(rr.returncode == 42, "Mortise 读汇编定义 extern 数据退出 42",
                   "got %d" % rr.returncode)

    # extern 数组约定：符号指向元素，[sym-8] 为长度头
    arrex_src = """extern s32[] extarr;
s32 main() {
    s32 n = 0;
    foreach (s32 v in extarr) { n = n + v; }
    return n;
}
"""
    arrex_path = os.path.join(tmp, "arrex.mortise")
    write(arrex_path, arrex_src)
    arrex_obj = os.path.join(tmp, "arrex.o")
    p = run([BIN, "--obj", arrex_path, "-o", arrex_obj])
    report(p.returncode == 0, "extern 数组声明 --obj 编译", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        prov = os.path.join(tmp, "arr.s")
        write(prov, ".data\n    .quad 2\n.global extarr\nextarr:\n    .long 11\n    .long 22\n")
        po = os.path.join(tmp, "arr.o")
        report(run(["gcc", "-c", prov, "-o", po]).returncode == 0, "汇编 extern 数组提供方编译通过")
        elf = os.path.join(tmp, "arrex.elf")
        p2 = run(["ld", "-e", "_start", "-o", elf, arrex_obj, po])
        report(p2.returncode == 0, "extern 数组链接通过", p2.stderr.strip())
        if p2.returncode == 0:
            os.chmod(elf, 0o755)
            rr = subprocess.run([elf], capture_output=True)
            report(rr.returncode == 33, "extern 数组长度头与元素约定运行退出 33",
                   "got %d" % rr.returncode)

    # ---------------- 库元数据 var / exp / ext ----------------
    meta_src = """package demo.meta;
library namespace api;
extern s32 extv;
extern s32 extf(s32 x);
extern s32 unusedx;
public export global s32 COUNT = 5;
public export global readonly s32 RO = 7;
public export global char[] MSG = "hi";
public global s32 HIDDEN = 9;
public export s32 use() { return extv + extf(COUNT); }
"""
    meta_path = os.path.join(tmp, "meta.mortise")
    write(meta_path, meta_src)
    meta_obj = os.path.join(tmp, "meta.o")
    p = run([BIN, "--obj", meta_path, "-o", meta_obj])
    report(p.returncode == 0, "元数据夹具库单元 --obj 编译", (p.stdout + p.stderr).strip())
    meta = ""
    if p.returncode == 0:
        meta = run(["readelf", "-p", ".mortise", meta_obj]).stdout
    report("MORTISE 4 x86_64 little" in meta, "库头 MORTISE 4", meta[:120])
    report("var COUNT public demo.meta api COUNT s32 4 4 .data 0" in meta,
           "var 行：导出可写标量 .data readonly 0", meta[:600])
    report("var RO public demo.meta api RO s32 4 4 .rodata 1" in meta,
           "var 行：readonly 全局 .rodata readonly 1", meta[:700])
    report("var MSG public demo.meta api MSG char[] 11 8 .data 0" in meta,
           "var 行：字符串全局长度含头/尾 NUL（size 11）", meta[:800])
    report("var demo$meta$api$HIDDEN public demo.meta api HIDDEN s32 4 4 .data 0" in meta,
           "var 行：非 export 公共全局为限定符号", meta[:900])
    report("exp fn use use" in meta and "exp var COUNT COUNT" in meta and
           "exp var RO RO" in meta and "exp var MSG MSG" in meta,
           "exp 行列出导出函数与数据", meta[-600:])
    report("ext fn extf" in meta and "ext var extv" in meta,
           "ext 行列出实际引用的外部函数/数据", meta[-500:])
    report("ext var unusedx" not in meta, "ext 行不含未引用的 extern 声明", meta[-500:])

    # 无 namespace 的 export 进 exp，不进 var
    local_src = "export global s32 gx = 1;\nexport s32 gf() { return gx; }\n"
    local_path = os.path.join(tmp, "local_lib.mortise")
    write(local_path, local_src)
    local_obj = os.path.join(tmp, "local_lib.o")
    p = run([BIN, "--obj", local_path, "-o", local_obj])
    report(p.returncode == 0, "无 namespace 导出库单元 --obj 编译", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        lm = run(["readelf", "-p", ".mortise", local_obj]).stdout
        report("exp var gx gx" in lm and "exp fn gf gf" in lm,
               "无 namespace 的 export 数据/函数进 exp", lm[-400:])
        vlines = [ln.split("]", 1)[1].strip() for ln in lm.splitlines() if "]" in ln]
        report(not any(v.startswith("var gx ") for v in vlines),
               "无 namespace 全局不写 var 行（不可 import）", lm[-400:])
        report(nm_type(local_obj, "gx") in ("D", "d"), "无 namespace export 数据简单名定义",
               str(nm_type(local_obj, "gx")))

    # ---------------- ABI 4 拒绝 ABI 2 旧库 ----------------
    if os.path.exists(meta_obj):
        abi2 = os.path.join(tmp, "abi2.o")
        raw = open(meta_obj, "rb").read()
        open(abi2, "wb").write(raw.replace(b"MORTISE 4 x86_64 little", b"MORTISE 2 x86_64 little"))
        app = os.path.join(tmp, "abi_app.mortise")
        write(app, "s32 main() { return 0; }\n")
        p = run([BIN, "--check", "--lib", abi2, app])
        text = p.stdout + p.stderr
        report(p.returncode != 0 and
               "unsupported metadata ABI version ('2', this compiler speaks 4)" in text,
               "读取侧拒绝 ABI 2 旧库（speaks 4）", text.strip())

    # ---------------- --lib 消费导入全局 ----------------
    lib_src = """package demo.sup;
library namespace api;
public export global s32 count = 5;
public export global readonly s32 RO = 7;
public export global char[] TEXT = "hey";
public export s32 total() {
    s32 n = 0;
    foreach (char c in TEXT) { n = n + 1; }
    return RO + count + n;
}
"""
    lib_path = os.path.join(tmp, "sup.mortise")
    write(lib_path, lib_src)
    lib_obj = os.path.join(tmp, "sup.o")
    p = run([BIN, "--obj", lib_path, "-o", lib_obj])
    report(p.returncode == 0, "--lib 消费夹具库编译", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        app_src = """package demo.app;
import demo.sup.api::*;
s32 main() { count = count + 1; return RO + count + total(); }
"""
        app_path = os.path.join(tmp, "supapp.mortise")
        write(app_path, app_src)
        app_obj = os.path.join(tmp, "supapp.o")
        p = run([BIN, "--obj", "--lib", lib_obj, app_path, "-o", app_obj])
        report(p.returncode == 0, "--lib 消费方导入命名空间 public 全局并编译",
               (p.stdout + p.stderr).strip())
        if p.returncode == 0:
            elf = os.path.join(tmp, "supapp.elf")
            p2 = run(["ld", "-e", "_start", "-o", elf, app_obj, lib_obj])
            report(p2.returncode == 0, "--lib 消费产物与库链接通过", p2.stderr.strip())
            if p2.returncode == 0:
                os.chmod(elf, 0o755)
                rr = subprocess.run([elf], capture_output=True)
                report(rr.returncode == 29,
                       "--lib 读写导入全局 + 只读值 + 字符串长度运行退出 29",
                       "got %d" % rr.returncode)
        bad_src = """package demo.app;
import demo.sup.api::*;
s32 main() { RO = 3; return 0; }
"""
        bad_path = os.path.join(tmp, "supbad.mortise")
        write(bad_path, bad_src)
        p = run([BIN, "--check", "--lib", lib_obj, bad_path])
        report(p.returncode != 0 and "readonly" in (p.stdout + p.stderr),
               "--lib 导入的只读全局写入被拒绝", (p.stdout + p.stderr).strip())

    # ---------------- --gc 保留 export 全局 ----------------
    gc_src = """export global s32 gexp = 9;
global s32 gpriv = 3;
s32 main() { return gpriv; }
"""
    gc_path = os.path.join(tmp, "gc.mortise")
    write(gc_path, gc_src)
    p = run([BIN, "--emit", gc_path])
    asm = p.stdout
    report(p.returncode == 0 and re.search(r"(?m)^\.global gexp$", asm) is not None and
           re.search(r"(?m)^gexp:$", asm) is not None,
           "--gc 保留 export 全局定义与 .global", (p.stdout + p.stderr).strip()[:200])

    print(("FAIL(globals): 共 %d 项失败" % bad) if bad else "全局数据回归通过")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
