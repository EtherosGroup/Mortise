#!/usr/bin/env python3
"""编译器属性 #align / #section 回归

覆盖：
  - #align：类字段偏移与 fld 元数据 / 尾部填充 / 类对齐 calign / 类大小（cls alloc）
  - #align：全局 .p2align、var 行 align、节对齐、符号地址对齐（readelf / nm）
  - #section：函数与全局自定义节的 --emit 文本、--obj 节头/符号节/元数据
  - #section：--elf 与 --shared 自定义节、GNU as 路径（--emit 经 gcc -c）
  - readonly 数据节可写性（A vs WA）、--gc、属性与修饰符任意顺序组合
  - 非法参数 / 未知属性 / 重复属性 / 不允许的作用对象诊断
"""
import os
import re
import subprocess
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.path.join(ROOT, "build", "mortisec")


def run(args):
    return subprocess.run(args, capture_output=True, text=True)


def write(path, text):
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)


def section_flags(obj, name):
    p = run(["readelf", "-SW", obj])
    if p.returncode != 0:
        return None
    for line in p.stdout.splitlines():
        parts = line.split()
        for i, tok in enumerate(parts):
            if tok == name and i + 6 < len(parts):
                return parts[i + 6]
    return None


def section_align(obj, name):
    p = run(["readelf", "-SW", obj])
    if p.returncode != 0:
        return None
    for line in p.stdout.splitlines():
        parts = line.split()
        for i, tok in enumerate(parts):
            if tok == name and i + 6 < len(parts):
                return int(parts[-1])
    return None


def symbol_section(obj, sym):
    p = run(["objdump", "-t", obj])
    if p.returncode != 0:
        return None
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[-1] == sym:
            return parts[-3]
    return None


def symbol_value(obj, sym):
    p = run(["readelf", "-sW", obj])
    if p.returncode != 0:
        return None
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 8 and (parts[-1] == sym or parts[-1].endswith("$" + sym)):
            try:
                return int(parts[1], 16)
            except ValueError:
                return None
    return None


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-attrs-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(attrs): " + label)
        else:
            bad += 1
            print("FAIL(attrs): " + label + (("：" + detail) if detail else ""))

    def check_case(label, src, want_ok, needle=None):
        path = os.path.join(tmp, "case.mortise")
        write(path, src)
        p = run([BIN, "--check", path])
        text = p.stdout + p.stderr
        if want_ok:
            report(p.returncode == 0 and "semantic check passed" in text, label, text.strip())
        else:
            report(p.returncode != 0 and (needle is None or needle in text), label, text.strip())

    # ---------------- 合法语法 ----------------
    check_case("属性与修饰符任意顺序（global）",
               '#section(".data.boot") public #align(32) global u32 x = 1;\ns32 main() { return x; }\n',
               True)
    check_case("属性与修饰符任意顺序（export 函数）",
               '#section(".text.boot") public export s64 f() { return 1; }\npublic #section(".text.boot") export s64 g() { return 2; }\ns32 main() { return (s32)(f() + g()); }\n',
               True)
    check_case("#align(65536) 上界允许",
               "#align(65536) global u32 x;\ns32 main() { return 0; }\n", True)
    check_case("#align(1) 合法（实际对齐取自然对齐）",
               "#align(1) global u32 x;\ns32 main() { return 0; }\n", True)

    # ---------------- 诊断 ----------------
    check_case("#align(0) 拒绝", "#align(0) global u32 x;\n", False,
               "power of two between 1 and 65536")
    check_case("#align(3) 非 2 的幂拒绝", "#align(3) global u32 x;\n", False,
               "power of two between 1 and 65536")
    check_case("#align(65537) 超限拒绝", "#align(65537) global u32 x;\n", False,
               "power of two between 1 and 65536")
    check_case("#align() 缺整数拒绝", "#align() global u32 x;\n", False,
               "power of two between 1 and 65536")
    check_case("重复 #align 拒绝", "#align(8) #align(16) global u32 x;\n", False,
               "duplicate '#align' attribute")
    check_case("重复 #section 拒绝",
               '#section(".a") #section(".b") global u32 x;\n', False,
               "duplicate '#section' attribute")
    check_case("未知属性 #naked 拒绝", "#naked s32 f() { return 0; }\n", False,
               "unknown compiler attribute '#naked'")
    check_case("#section 名须以 . 开头", '#section("text") global u32 x;\n', False,
               "non-empty section name starting with '.'")
    check_case("#section 空名拒绝", '#section("") global u32 x;\n', False,
               "non-empty section name starting with '.'")
    check_case("#section 名非法字符拒绝", '#section(".bad name") global u32 x;\n', False,
               "allows only letters, digits, '_', '.', '$' and '-'")
    check_case("#section 不能用于类", '#section(".x") class C { }\n', False,
               "only allowed on top-level functions and global data")
    check_case("#align 不能用于顶层函数", "#align(8) s32 f() { return 0; }\n", False,
               "only allowed on class declarations, class fields and global data")
    check_case("#section 不能用于字段",
               'class C { #section(".x") public s32 f; }\n', False,
               "only allowed on top-level functions and global data")
    check_case("#align 不能用于方法",
               "class C { #align(8) public s32 f() { return 0; } }\n", False,
               "cannot be applied to a class method")
    check_case("#section 不能用于 extern 函数",
               '#section(".x") extern s32 f();\n', False,
               "cannot be applied to an 'extern' declaration")
    check_case("#align 不能用于 extern 数据",
               "#align(8) extern global s32 x;\n", False,
               "cannot be applied to an 'extern' declaration")
    check_case("new 超过 16 字节对齐的类拒绝",
               "#align(32) class C { public u64 v; }\ns32 main() { C c = new C(); return 0; }\n",
               False, "cannot allocate 'C' with alignment 32 via 'new'")

    # ---------------- --emit / --obj 布局与元数据 ----------------
    lib_src = """package demo.a;
library namespace a;
#align(16) public copy class C {
    public u32 x;
    #align(32) public u64 y;
    public u8 z;
}
#align(32) public copy class D { public u64 v; }
#align(1) public global u32 small = 1;
#align(64) public global u32 g = 7;
#section(".data.boot") #align(32) public global u32 bootg = 9;
public global C gc;
#section(".text.boot") public export s64 bootfn(s64 a) { return a + 1; }
"""
    lib_path = os.path.join(tmp, "attrs_lib.mortise")
    write(lib_path, lib_src)
    lib_obj = os.path.join(tmp, "attrs_lib.o")
    p = run([BIN, "--emit", lib_path])
    emit = p.stdout
    report(p.returncode == 0, "属性库单元 --emit 成功", (p.stdout + p.stderr).strip()[:200])
    report('.section .text.boot,"ax",@progbits' in emit,
           "--emit 函数自定义节 .section .text.boot", "\n".join(
               l for l in emit.splitlines() if "section" in l))
    report('.section .data.boot,"aw",@progbits' in emit,
           "--emit 全局自定义节 .section .data.boot")
    report(re.search(r"(?m)^    \.p2align 6$", emit) is not None,
           "--emit 全局 #align(64) 发 .p2align 6")
    report(re.search(r"(?m)^    \.p2align 5$", emit) is not None,
           "--emit 全局 #align(32) 发 .p2align 5")
    dpath = os.path.join(tmp, "attrs_default.mortise")
    write(dpath, "s32 main() { return 0; }\n")
    dp = run([BIN, "--emit", dpath])
    dasm = dp.stdout
    report(dp.returncode == 0 and ".section .text" in dasm and ".section .data" in dasm and
           ".section .bss" in dasm and ".text.boot" not in dasm and ".data.boot" not in dasm,
           "--emit 默认无属性路径不变（固定节、无自定义节）")

    p = run([BIN, "--obj", lib_path, "-o", lib_obj])
    report(p.returncode == 0, "属性库单元 --obj 编译", (p.stdout + p.stderr).strip()[:200])
    meta = run(["readelf", "-p", ".mortise", lib_obj]).stdout if p.returncode == 0 else ""
    report("MORTISE 4 x86_64 little" in meta, "属性库元数据头 MORTISE 4")
    report("cls demo$a$a$C copy public demo.a a C 64 48 1 0 - 3 0" in meta and
           "calign demo$a$a$C 32" in meta,
           "类 C 对齐 class 16 / 字段 32 → 大小 64、calign 32", meta[:1200])
    report("fld demo$a$a$C x 16 4 u32 public" in meta and
           "fld demo$a$a$C y 32 8 u64 public" in meta and
           "fld demo$a$a$C z 40 1 u8 public" in meta,
           "字段偏移按 #align 插入填充（x 16 / y 32 / z 40）", meta[:1500])
    report("cls demo$a$a$D copy public demo.a a D 64 24 1 0 - 1 0" in meta and
           "calign demo$a$a$D 32" in meta,
           "类 D 尾部填充到类对齐（fsize 24、alloc 64、calign 32）", meta[:1500])
    report("var demo$a$a$small public demo.a a small u32 4 4 .data 0" in meta,
           "var 行：align 1 取自然对齐 4", meta[:1500])
    report("var demo$a$a$g public demo.a a g u32 4 64 .data 0" in meta,
           "var 行：#align(64) 提升 align 字段", meta[:1500])
    report("var demo$a$a$bootg public demo.a a bootg u32 4 32 .data.boot 0" in meta,
           "var 行：#section 覆盖段名且 align 生效", meta[:1600])
    report("var demo$a$a$gc public demo.a a gc C 64 32 .bss 0" in meta,
           "var 行：类对齐传给全局嵌入（align 32）", meta[:1700])
    report("fsec bootfn .text.boot" in meta, "fsec 行记录函数自定义节", meta[:800])
    report(section_flags(lib_obj, ".text.boot") == "AX",
           "--obj 函数自定义节 flags AX", str(section_flags(lib_obj, ".text.boot")))
    report(section_flags(lib_obj, ".data.boot") == "WA",
           "--obj 全局自定义节 flags WA", str(section_flags(lib_obj, ".data.boot")))
    report(symbol_section(lib_obj, "bootfn") == ".text.boot",
           "--obj 函数符号位于 .text.boot", str(symbol_section(lib_obj, "bootfn")))
    report(symbol_section(lib_obj, "demo$a$a$bootg") == ".data.boot",
           "--obj 全局符号位于 .data.boot", str(symbol_section(lib_obj, "demo$a$a$bootg")))
    report((section_align(lib_obj, ".data") or 0) >= 64,
           "--obj .data 节对齐反映 #align(64)", str(section_align(lib_obj, ".data")))
    report((section_align(lib_obj, ".data.boot") or 0) >= 32,
           "--obj .data.boot 节对齐反映 #align(32)", str(section_align(lib_obj, ".data.boot")))

    # readonly 数据节：不可写（A）
    ro_src = """package demo.ro;
library namespace ro;
#section(".rodata.boot") public export global readonly u32 ro = 3;
#section(".data.boot") public export global u32 rw = 4;
"""
    ro_path = os.path.join(tmp, "attrs_ro.mortise")
    write(ro_path, ro_src)
    ro_obj = os.path.join(tmp, "attrs_ro.o")
    p = run([BIN, "--obj", ro_path, "-o", ro_obj])
    report(p.returncode == 0, "readonly 自定义节库单元 --obj", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        report(section_flags(ro_obj, ".rodata.boot") == "A",
               "只读全局自定义节 flags A", str(section_flags(ro_obj, ".rodata.boot")))
        report(section_flags(ro_obj, ".data.boot") == "WA",
               "可写全局自定义节 flags WA", str(section_flags(ro_obj, ".data.boot")))
        m2 = run(["readelf", "-p", ".mortise", ro_obj]).stdout
        report("var ro public demo.ro ro ro u32 4 4 .rodata.boot 1" in m2,
               "只读全局 var 行含自定义节名与 readonly 1", m2[:600])

    # ---------------- --elf：自定义节、对齐、入口 ----------------
    elf_src = """#align(64) global u32 g = 7;
#section(".data.boot") #align(32) global u32 h = 9;
#section(".text.boot") export s64 f(s64 x) { return x + 1; }
s32 main() { return (s32)(f(4) + g + h); }
"""
    elf_path = os.path.join(tmp, "attrs_elf.mortise")
    write(elf_path, elf_src)
    elf_out = os.path.join(tmp, "attrs_elf.elf")
    p = run([BIN, "--elf", elf_path, "-o", elf_out])
    report(p.returncode == 0, "属性夹具 --elf 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        report(section_flags(elf_out, ".text.boot") == "AX",
               "--elf 自定义函数节存在且 flags AX", str(section_flags(elf_out, ".text.boot")))
        report(section_flags(elf_out, ".data.boot") == "WA",
               "--elf 自定义数据节存在且 flags WA", str(section_flags(elf_out, ".data.boot")))
        report((section_align(elf_out, ".data") or 0) >= 64,
               "--elf .data 节对齐 64", str(section_align(elf_out, ".data")))
        gv, hv = symbol_value(elf_out, "g"), symbol_value(elf_out, "h")
        report(gv is not None and gv % 64 == 0, "--elf #align(64) 全局地址按 64 对齐", str(gv))
        report(hv is not None and hv % 32 == 0, "--elf #align(32) 全局地址按 32 对齐", str(hv))
        os.chmod(elf_out, 0o755)
        rr = subprocess.run([elf_out], capture_output=True)
        report(rr.returncode == 21, "--elf 自定义节函数与全局运行退出 21",
               "got %d" % rr.returncode)

    # ---------------- --shared：自定义节 ----------------
    sh_out = os.path.join(tmp, "attrs_lib.so")
    p = run([BIN, "--shared", lib_path, "-o", sh_out])
    report(p.returncode == 0, "属性库单元 --shared 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        report(section_flags(sh_out, ".text.boot") == "AX" and
               section_flags(sh_out, ".data.boot") == "WA",
               "--shared 自定义节与 flags")

    # ---------------- GNU as 路径（--emit 经 gcc -c） ----------------
    gas_s = os.path.join(tmp, "attrs_emit.s")
    gas_o = os.path.join(tmp, "attrs_emit.o")
    p = run([BIN, "--emit", lib_path])
    write(gas_s, p.stdout)
    p2 = run(["gcc", "-c", gas_s, "-o", gas_o])
    report(p2.returncode == 0, "--emit 文本经 GNU as 汇编", p2.stderr.strip()[:200])
    if p2.returncode == 0:
        report(section_flags(gas_o, ".text.boot") == "AX" and
               section_flags(gas_o, ".data.boot") == "WA",
               "GNU as 产物保留自定义节及 flags")

    # ---------------- --gc ----------------
    gc_src = """#section(".text.boot") s32 used() { return 3; }
#section(".text.boot") s32 dead() { return 9; }
#section(".data.boot") export global s32 eg = 5;
s32 main() { return used() + eg; }
"""
    gc_path = os.path.join(tmp, "attrs_gc.mortise")
    write(gc_path, gc_src)
    p = run([BIN, "--emit", gc_path])
    asm = p.stdout
    report(p.returncode == 0 and re.search(r"(?m)^(?:[A-Za-z0-9_$]*\$)?dead:$", asm) is None and
           re.search(r"(?m)^(?:[A-Za-z0-9_$]*\$)?used:$", asm) is not None,
           "--gc 删除自定义节里的不可达函数", (p.stdout + p.stderr).strip()[:200])
    report(p.returncode == 0 and '.section .text.boot,"ax",@progbits' in asm and
           '.section .data.boot,"aw",@progbits' in asm and re.search(r"(?m)^eg:$", asm) is not None,
           "--gc 保留自定义节里的可达函数与 export 全局")

    print(("FAIL(attrs): 共 %d 项失败" % bad) if bad else "编译器属性回归通过")
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main())
