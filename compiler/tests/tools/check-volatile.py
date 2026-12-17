#!/usr/bin/env python3
"""volatile 类型限定回归（规范 §22）

覆盖：
  - 语法：volatile / readonly 前缀任意顺序、重复报错；全局 / 局部 / 形参 / 字段 / 返回类型
  - 转换：T → volatile T 允许、volatile T → T 拒绝、顶层标量读取为值副本、显式 cast 沿用
  - readonly volatile 组合：读取可用、写入被拒
  - --emit：易失全局 / 数组 / 指针 / 字段 / 局部读写每次直出，计数不因优化删除；
    含 volatile 的函数整段与 --no-opt 一致；普通函数仍被优化（除数魔数化、ICF 合并）
  - --elf / objdump：易失访问计数；运行时读写值正确
  - --gc：保留可达易失函数、裁剪不可达函数；--lib：元数据 ABI 5 + volatile: 前缀导入保持限定
  - --target windows / GNU as 汇编路径不回归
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


def volatile_body(asm, sym):
    lines = asm.splitlines()
    for i, l in enumerate(lines):
        if l == sym + ":":
            if i + 1 >= len(lines) or not lines[i + 1].startswith("# MORTISE_VOLATILE_BEGIN"):
                return None
            out = []
            for l2 in lines[i + 1:]:
                out.append(l2)
                if l2.startswith("# MORTISE_VOLATILE_END"):
                    return "\n".join(out)
            return None
    return None


def plain_body(asm, sym):
    lines = asm.splitlines()
    for i, l in enumerate(lines):
        if l == sym + ":":
            out = []
            for l2 in lines[i + 1:]:
                if l2.startswith("# MORTISE_VOLATILE_BEGIN"):
                    break
                if re.match(r"^[A-Za-z_$][A-Za-z0-9_$]*:$", l2) and not l2.startswith(".L") and not l2.startswith("__"):
                    break
                if l2.startswith(".section") or l2.startswith(".global"):
                    break
                out.append(l2)
            return "\n".join(out)
    return None


def disasm_func(dis, sym):
    lines = dis.splitlines()
    start = None
    for i, l in enumerate(lines):
        if l.endswith(" <" + sym + ">:"):
            start = i
            break
    if start is None:
        return None
    out = []
    for l in lines[start + 1:]:
        if re.match(r"^[0-9a-f]+ <[^>]+>:$", l):
            break
        out.append(l)
    return "\n".join(out)


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-volatile-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(volatile): " + label)
        else:
            bad += 1
            print("FAIL(volatile): " + label + (("：" + detail) if detail else ""))

    def check_case(label, src, want_ok, needle=None):
        path = os.path.join(tmp, "case.mortise")
        write(path, src)
        p = run([BIN, "--check", path])
        text = p.stdout + p.stderr
        if want_ok:
            report(p.returncode == 0 and "semantic check passed" in text, label, text.strip())
        else:
            report(p.returncode != 0 and (needle is None or needle in text), label, text.strip())

    # ---------------- 语法与转换诊断 ----------------
    check_case("volatile 全局 / 数组 / 指针 / 局部 / 形参 / 字段 / 返回类型 --check",
               """package t;
class Reg { public volatile s32 status; public readonly volatile s32 flags;
             public Reg() { this.status = 0; this.flags = 1; } }
global volatile s32 v = 1;
global volatile s32 arr[2];
global readonly volatile s32 ro = 2;
volatile s32* pick(volatile s32* p) { return p; }
readonly volatile s32* ropick(readonly volatile s32* p) { return p; }
volatile s32 ret() { return v; }
s32 main() {
    volatile s32 x = v;
    x = x + 1;
    s32 xcopy = x;
    volatile s32* p = &v;
    *p = 3;
    Reg r = new Reg();
    r.status = 4;
    volatile Reg& vr = r;
    vr.status = 5;
    s32 f = r.flags;
    volatile s32[2] la;
    la[0] = 6;
    s32* q = (s32*)p;
    return xcopy + f + la[0] + q[0];
}
""", True)
    check_case("readonly volatile 与 volatile readonly 均可读",
               "global readonly volatile s32 a = 1;\nglobal volatile readonly s32 b = 2;\n"
               "s32 main() { s32 x = a + b; return x; }\n", True)
    check_case("volatile 重复前缀报错",
               "volatile volatile s32 x = 1;\n", False,
               "'volatile' cannot be repeated on a type")
    check_case("readonly 重复前缀仍报错",
               "readonly readonly s32 x = 1;\n", False,
               "'readonly' cannot be repeated on a type")
    check_case("volatile T → T 指针隐式转换拒绝",
               "global volatile s32 v = 1;\ns32 main() { volatile s32* p = &v; s32* q = p; return 0; }\n",
               False, "got 'volatile s32*'")
    check_case("T → volatile T 隐式转换允许",
               "global s32 v = 1;\ns32 main() { s32* p = &v; volatile s32* q = p; return 0; }\n", True)
    check_case("显式 cast 丢弃 volatile 允许",
               "global volatile s32 v = 1;\ns32 main() { volatile s32* p = &v; s32* q = (s32*)p; return 0; }\n", True)
    check_case("volatile 标量读取为值副本（可赋给非易失标量）",
               "global volatile s32 v = 3;\ns32 main() { s32 x = v; return x; }\n", True)
    check_case("readonly volatile 写入被拒",
               "global readonly volatile s32 ro = 2;\ns32 main() { ro = 3; return 0; }\n", False,
               "cannot assign to 'readonly' value 'ro'")
    check_case("通过易失对象写字段仍受 readonly 限制",
               "class Reg { public volatile s32 s; public Reg() { this.s = 0; } }\n"
               "s32 main() { Reg r = new Reg(); readonly volatile Reg& rr = r; rr.s = 1; return 0; }\n",
               False, "cannot assign to a field of a 'readonly' value")
    check_case("readonly volatile 字段构造函数外写入被拒",
               "class Reg { public readonly volatile s32 s; public Reg() { this.s = 0; } }\n"
               "s32 main() { Reg r = new Reg(); r.s = 1; return 0; }\n", False,
               "cannot assign to 'readonly' field 's'")

    # ---------------- --emit：易失访问计数 / 优化跳过 / 普通函数仍优化 ----------------
    assert_src = """package p;
namespace vol;
global volatile s32 v = 0;
global volatile s32 arr[2];
global s32 nv = 0;
class Reg { public volatile s32 f; public Reg() { this.f = 0; } }
void stub(s32 x) { }
s32 three_writes() { v = 1; v = 2; v = 3; return 0; }
s32 two_reads(volatile s32* p) { s32 x = *p; s32 y = *p; return x + y; }
s32 two_globals() { s32 x = v; s32 y = v; return x + y; }
s32 arr_ops() { arr[0] = 1; arr[0] = 2; s32 x = arr[0]; s32 y = arr[0]; return x + y; }
s32 field_ops() { Reg r = new Reg(); r.f = 1; r.f = 2; s32 x = r.f; s32 y = r.f; return x + y; }
s32 local_ops() { volatile s32 l = 0; l = 1; l = 2; l = 3; return l; }
s32 divc(s32 x) { return x / 4; }
s32 dup_a() { return 7; }
s32 dup_b() { return 7; }
void vdup_a() { v = 1; v = 2; }
void vdup_b() { v = 1; v = 2; }
s32 main() { two_reads(&nv); vdup_a(); vdup_b(); stub(0);
    return divc(8) + dup_a() + dup_b() + three_writes() + two_globals() + arr_ops() + field_ops() + local_ops(); }
"""
    assert_path = os.path.join(tmp, "assert.mortise")
    write(assert_path, assert_src)
    p = run([BIN, "--emit", assert_path])
    opt_asm = p.stdout
    report(p.returncode == 0, "volatile 计数夹具 --emit 编译", (p.stdout + p.stderr).strip()[:200])
    pn = run([BIN, "--emit", "--no-opt", assert_path])
    noopt_asm = pn.stdout
    report(pn.returncode == 0, "volatile 计数夹具 --emit --no-opt 编译", (pn.stdout + pn.stderr).strip()[:200])
    if p.returncode == 0 and pn.returncode == 0:
        names = ["three_writes", "two_reads", "two_globals", "arr_ops", "field_ops", "local_ops", "vdup_a", "vdup_b"]
        all_same = True
        for nm in names:
            b1 = volatile_body(opt_asm, "p$vol$" + nm)
            b2 = volatile_body(noopt_asm, "p$vol$" + nm)
            if b1 is None or b2 is None or b1 != b2:
                all_same = False
                report(False, "volatile 函数 %s 与 --no-opt 逐行一致" % nm,
                       (b1 or "missing")[:120] + " / " + (b2 or "missing")[:120])
        if all_same:
            report(True, "8 个 volatile 函数标记区间与 --no-opt 逐行一致（优化器整段跳过）")

        b = volatile_body(opt_asm, "p$vol$three_writes") or ""
        stores = len(re.findall(r"mov dword ptr \[rip \+ p\$vol\$v\], eax", b))
        report(stores == 3, "三次易失全局写都保留（计数 %d/3）" % stores, b[:400])
        b = volatile_body(opt_asm, "p$vol$two_globals") or ""
        loads = len(re.findall(r"mov eax, dword ptr \[rip \+ p\$vol\$v\]", b))
        report(loads == 2, "两次易失全局读都保留（计数 %d/2）" % loads, b[:400])
        b = volatile_body(opt_asm, "p$vol$two_reads") or ""
        loads = len(re.findall(r"mov eax, \[rax\]", b))
        report(loads == 2, "通过易失指针读两次都保留（计数 %d/2）" % loads, b[:400])
        b = volatile_body(opt_asm, "p$vol$arr_ops") or ""
        astores = len(re.findall(r"mov \[rcx\], eax", b))
        aloads = len(re.findall(r"mov eax, \[rax\]", b))
        report(astores == 2 and aloads == 2,
               "易失数组写两次 / 读两次都保留（%d/%d）" % (astores, aloads), b[:500])
        b = volatile_body(opt_asm, "p$vol$field_ops") or ""
        fstores = len(re.findall(r"mov \[rcx\+16\], eax", b))
        floafs = len(re.findall(r"mov eax, \[rax\+16\]", b))
        report(fstores == 2 and floafs == 2,
               "易失字段写两次 / 读两次都保留（%d/%d）" % (fstores, floafs), b[:300])
        b = volatile_body(opt_asm, "p$vol$local_ops") or ""
        lstores = len(re.findall(r"mov \[rbp-48\], eax", b))
        report(lstores == 4, "易失局部（声明 + 三次写）四次存储都保留（%d/4）" % lstores, b[:400])

        # 非易失函数仍优化：除以常量消去 idiv
        d_opt = plain_body(opt_asm, "p$vol$divc") or ""
        d_no = plain_body(noopt_asm, "p$vol$divc") or ""
        report(d_no != "" and "idiv" in d_no and "idiv" not in d_opt and "# MORTISE_VOLATILE_BEGIN" not in d_opt,
               "非易失函数仍做除数常量优化（idiv 1 → 0）", d_opt[:300])
        # ICF：普通重复函数合并（标签相邻且只有一份函数体），易失重复函数不合并
        lines = opt_asm.splitlines()
        try:
            ia = lines.index("p$vol$dup_a:")
            ib = lines.index("p$vol$dup_b:")
            j = ib + 1
            body_lines = []
            while j < len(lines):
                l = lines[j]
                if l.startswith(".global") or l.startswith(".section") or re.match(r"^[A-Za-z_$][A-Za-z0-9_$]*:$", l):
                    break
                body_lines.append(l)
                j += 1
            body = "\n".join(body_lines)
            merged = (ib == ia + 1 and body.count("mov eax, 7") == 1)
            report(merged, "ICF 仍合并普通重复函数（dup_a / dup_b 同址一份体）",
                   "\n".join(lines[ia:ia + 6]))
            vb = volatile_body(opt_asm, "p$vol$vdup_a") or ""
            vb2 = volatile_body(opt_asm, "p$vol$vdup_b") or ""
            va = lines.index("p$vol$vdup_a:")
            not_alias = lines[va + 1].startswith("# MORTISE_VOLATILE_BEGIN")
            report(vb.count("mov dword ptr [rip + p$vol$v], eax") == 2 and
                   vb2.count("mov dword ptr [rip + p$vol$v], eax") == 2 and not_alias,
                   "ICF 不合并易失重复函数（vdup 两份体均在）",
                   "markers=%d" % opt_asm.count("# MORTISE_VOLATILE_BEGIN"))
        except ValueError:
            report(False, "ICF 合并/跳过断言", "找不到 dup/vdup 标签")

    # GNU as 接受 --emit 输出中的标记注释
    asm_path = os.path.join(tmp, "assert.s")
    write(asm_path, opt_asm)
    p = run(["gcc", "-c", asm_path, "-o", os.path.join(tmp, "assert.o")])
    report(opt_asm != "" and p.returncode == 0, "--emit 文本经 GNU as 汇编", p.stderr.strip()[:200])

    # --elf + objdump 计数（易失全局写 / 指针读）
    elf_path = os.path.join(tmp, "assert.elf")
    p = run([BIN, "--elf", assert_path, "-o", elf_path])
    report(p.returncode == 0, "volatile 夹具 --elf 编译", p.stderr.strip()[:200])
    if p.returncode == 0:
        d = run(["objdump", "-d", "-M", "intel", elf_path]).stdout
        tw = disasm_func(d, "p$vol$three_writes") or ""
        tr = disasm_func(d, "p$vol$two_reads") or ""
        n1 = len(re.findall(r"DWORD PTR \[rip.*<p\$vol\$v>", tw))
        n2 = len(re.findall(r"DWORD PTR \[rax\]", tr))
        report(n1 == 3, "objdump：three_writes 的 3 次易失全局写均在（%d/3）" % n1, tw[:400])
        report(n2 == 2, "objdump：two_reads 的 2 次易失指针读均在（%d/2）" % n2, tr[:400])

    # 运行时夹具 + 非易失对照行为不变
    rt = os.path.join(ROOT, "tests", "codegen", "volatile_runtime.mortise")
    want = open(os.path.join(ROOT, "tests", "codegen", "volatile_runtime.exit")).read().strip() if os.path.exists(os.path.join(ROOT, "tests", "codegen", "volatile_runtime.exit")) else "186"
    for label, flags in (("--elf", []), ("--elf --no-opt", ["--no-opt"]), ("--elf --no-icf", ["--no-icf"])):
        elf = os.path.join(tmp, "rt.elf")
        p = run([BIN, "--elf", *flags, rt, "-o", elf])
        if p.returncode == 0:
            os.chmod(elf, 0o755)
            rr = subprocess.run([elf], capture_output=True)
            report(rr.returncode == int(want), "volatile 运行时夹具 %s 退出码 %s" % (label, want),
                   "got %d" % rr.returncode)
        else:
            report(False, "volatile 运行时夹具 %s 编译" % label, (p.stdout + p.stderr).strip()[:200])

    ctrl_src = """package p;
namespace ctl;
global s32 a = 0;
s32 f() { a = 1; a = 2; a = 3; s32 x = a; s32 y = a; return x + y; }
s32 main() { return f(); }
"""
    ctrl_path = os.path.join(tmp, "ctrl.mortise")
    write(ctrl_path, ctrl_src)
    for label, flags in (("默认优化", []), ("--no-opt", ["--no-opt"])):
        elf = os.path.join(tmp, "ctrl.elf")
        p = run([BIN, "--elf", *flags, ctrl_path, "-o", elf])
        if p.returncode == 0:
            os.chmod(elf, 0o755)
            rr = subprocess.run([elf], capture_output=True)
            report(rr.returncode == 6, "非易失对照 %s 行为不变（exit 6）" % label, "got %d" % rr.returncode)
        else:
            report(False, "非易失对照 %s 编译" % label, (p.stdout + p.stderr).strip()[:200])

    # ---------------- --gc ----------------
    gc_src = """package p;
namespace gc;
global volatile s32 g = 0;
s32 used() { g = 7; return g; }
s32 unused() { g = 9; return g; }
s32 main() { return used(); }
"""
    gc_path = os.path.join(tmp, "gc.mortise")
    write(gc_path, gc_src)
    p = run([BIN, "--emit", gc_path])
    asm = p.stdout
    report(p.returncode == 0 and "p$gc$used:" in asm and "p$gc$unused:" not in asm and
           "# MORTISE_VOLATILE_BEGIN" in asm,
           "--gc 保留可达易失函数并裁剪不可达函数", asm[-400:])
    elf = os.path.join(tmp, "gc.elf")
    p2 = run([BIN, "--elf", gc_path, "-o", elf])
    if p2.returncode == 0:
        os.chmod(elf, 0o755)
        rr = subprocess.run([elf], capture_output=True)
        report(rr.returncode == 7, "--gc 易失函数运行退出 7", "got %d" % rr.returncode)
    else:
        report(False, "--gc 易失函数 --elf", (p2.stdout + p2.stderr).strip()[:200])

    # ---------------- 元数据 ABI 5 / --lib 限定导入 ----------------
    lib_src = """package demo.v;
library namespace api;
public class C { public volatile s32 f; public C() { this.f = 0; } }
public export global volatile s32 VOL = 1;
public export global readonly volatile s32 ROV = 2;
public export global volatile s32 ARR[2];
public export s32 readv(volatile s32* p) { return *p; }
public export s32 getc() { return VOL; }
"""
    lib_path = os.path.join(tmp, "vlib.mortise")
    write(lib_path, lib_src)
    lib_obj = os.path.join(tmp, "vlib.o")
    p = run([BIN, "--obj", lib_path, "-o", lib_obj])
    report(p.returncode == 0, "volatile 库单元 --obj 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        meta = run(["readelf", "-p", ".mortise", lib_obj]).stdout
        report("MORTISE 5 x86_64 little" in meta, "库头 MORTISE 5", meta[:150])
        report(re.search(r"var VOL .* volatile:s32 .*\.data 0", meta) is not None,
               "var 行：volatile 全局带 volatile: 前缀", meta[:1000])
        report(re.search(r"var ROV .* volatile:s32 .*\.rodata 1", meta) is not None,
               "var 行：readonly volatile 全局 .rodata + 1", meta[:1200])
        report(re.search(r"var ARR .* volatile:s32\[\] ", meta) is not None,
               "var 行：volatile 数组带 volatile: 前缀", meta[:1400])
        report(re.search(r"fld demo\$v\$api\$C f \d+ \d+ volatile:s32 ", meta) is not None,
               "fld 行：volatile 字段带 volatile: 前缀", meta[-1200:])
        report(re.search(r"param volatile:s32\*", meta) is not None,
               "param 行：volatile 形参类型带 volatile: 前缀", meta[-1000:])
        report(re.search(r"fn readv .* s32 1", meta) is not None,
               "fn 行：volatile 形参函数导出", meta[-1000:])

        abi4 = os.path.join(tmp, "abi4.o")
        raw = open(lib_obj, "rb").read()
        open(abi4, "wb").write(raw.replace(b"MORTISE 5 x86_64 little", b"MORTISE 4 x86_64 little"))
        app_bad = os.path.join(tmp, "abi_app.mortise")
        write(app_bad, "s32 main() { return 0; }\n")
        p = run([BIN, "--check", "--lib", abi4, app_bad])
        report(p.returncode != 0 and "this compiler speaks 5" in (p.stdout + p.stderr),
               "ABI 4 旧库被拒绝（speaks 5）", (p.stdout + p.stderr).strip()[:200])

        app_src = """package demo.app;
import demo.v.api::*;
import demo.v.api::C;
s32 main() {
    VOL = 5;
    s32 x = VOL;
    ARR[0] = 3;
    x = x + ARR[0];
    C c = new C();
    c.f = 4;
    x = x + c.f;
    volatile s32* p = &VOL;
    *p = 6;
    return x * 100 + readv(p);
}
"""
        app_path = os.path.join(tmp, "vapp.mortise")
        write(app_path, app_src)
        p = run([BIN, "--check", "--lib", lib_obj, app_path])
        report(p.returncode == 0 and "semantic check passed" in (p.stdout + p.stderr),
               "--lib 导入 volatile 全局 / 数组 / 字段 / 形参并编译", (p.stdout + p.stderr).strip()[:300])
        p = run([BIN, "--emit", "--lib", lib_obj, app_path])
        asm = p.stdout
        report(p.returncode == 0 and "# MORTISE_VOLATILE_BEGIN" in asm and "main:" in asm,
               "--lib 消费方对导入易失全局生成易失标记", asm[-400:])
        if p.returncode == 0:
            stores = len(re.findall(r"mov dword ptr \[rip \+ VOL\], eax", asm))
            loads = len(re.findall(r"mov eax, dword ptr \[rip \+ VOL\]", asm))
            report(stores >= 1 and loads >= 1,
                   "--lib 导入易失全局读写直出（stores=%d loads=%d）" % (stores, loads), asm[-800:])
        app_obj = os.path.join(tmp, "vapp.o")
        p = run([BIN, "--obj", "--lib", lib_obj, app_path, "-o", app_obj])
        if p.returncode == 0:
            app_elf = os.path.join(tmp, "vapp.elf")
            p2 = run(["ld", "-e", "_start", "-o", app_elf, app_obj, lib_obj])
            if p2.returncode == 0:
                os.chmod(app_elf, 0o755)
                rr = subprocess.run([app_elf], capture_output=True)
                report(rr.returncode == 182, "--lib 导入 volatile 全局/字段运行退出 182",
                       "got %d" % rr.returncode)
            else:
                report(False, "--lib 导入 volatile 消费产物链接", p2.stderr.strip()[:200])
        else:
            report(False, "--lib 导入 volatile 消费产物编译", (p.stdout + p.stderr).strip()[:200])

        bad_src = """package demo.app;
import demo.v.api::*;
s32 main() { ROV = 3; return 0; }
"""
        bad_path = os.path.join(tmp, "vbad.mortise")
        write(bad_path, bad_src)
        p = run([BIN, "--check", "--lib", lib_obj, bad_path])
        report(p.returncode != 0 and "readonly" in (p.stdout + p.stderr),
               "--lib 导入的 readonly volatile 全局写入被拒", (p.stdout + p.stderr).strip()[:200])
        bad2 = os.path.join(tmp, "vbad2.mortise")
        write(bad2, "package demo.app;\nimport demo.v.api::*;\n"
                    "s32 main() { s32* p = &VOL; return 0; }\n")
        p = run([BIN, "--check", "--lib", lib_obj, bad2])
        report(p.returncode != 0 and "volatile s32*" in (p.stdout + p.stderr),
               "--lib 导入的 volatile 全局 → 非易失指针被拒", (p.stdout + p.stderr).strip()[:200])

    # ---------------- Windows 目标 / --emit 路径 ----------------
    win = os.path.join(tmp, "vwin.exe")
    p = run([BIN, "--elf", "--target", "windows", rt, "-o", win])
    ok = False
    if p.returncode == 0:
        pf = run(["objdump", "-f", win]).stdout
        ok = "pei-x86-64" in pf
    report(ok, "--target windows --elf 产出合法 PE（volatile 夹具不回归）",
           (p.stdout + p.stderr).strip()[:200])
    p = run([BIN, "--check", "--target", "windows", rt])
    report(p.returncode == 0, "--target windows --check 照常", (p.stdout + p.stderr).strip()[:200])

    print(("FAIL(volatile): 共 %d 项失败" % bad) if bad else "volatile 回归通过")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
