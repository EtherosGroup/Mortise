#!/usr/bin/env python3
"""#asm 裸汇编函数回归（规范 §25）

覆盖：
  - 语法：声明修饰符任意顺序、顶层函数/类方法、原始体分号与 # 注释、#section
  - 运行期：顶层函数与类方法被 Mortise 调用（--elf 与 --emit + gcc/ld 两条路径）
  - export：C 调用方链接运行；--lib 导出给消费方调用（--obj + ld 与 --emit 路径）
  - 特权/内核指令：内置汇编器对 GNU as 对拍、objdump 校验、--emit 交 GNU as 汇编
  - naked：无序言/尾声/清理帧/异常 handler；原文逐字进输出
  - 优化保护：opt / ICF 不合并或改写两个同形 #asm 函数；--gc 保留 export 与可达函数
  - --freestanding：生成文本照常做运行时符号扫描
  - --parse / --check / --obj / --shared 正常
  - 诊断：构造器/析构器/transform/from/override/iteration/abstract/泛型/extern/
    #align 组合/重复属性/非函数位置；体内 Mortise 语句由汇编器报错（带行号）
  - AVX/AVX2/FMA3 运行期：SSE 之后的 ymm 夹具（vmovdqu/vpaddd/vaddps/vfmadd231ps/vzeroupper）；
    /proc/cpuinfo 无 avx2/avx/fma 时跳过对应运行期断言，编译与编码对拍不跳过
"""
import os
import re
import subprocess
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.path.join(ROOT, "build", "mortisec")


def run(args, cwd=ROOT):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True)


def write(path, text):
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)


def cpu_has(flag):
    """宿主机 CPU 特性：/proc/cpuinfo 的 flags 行；不可读时按不支持处理"""
    try:
        with open("/proc/cpuinfo", encoding="utf-8", errors="replace") as fh:
            for line in fh:
                if line.startswith("flags"):
                    return flag in line.split(":", 1)[1].split()
    except OSError:
        return False
    return False


def disasm_lines(obj):
    p = run(["objdump", "-d", "-M", "intel", obj])
    if p.returncode != 0:
        return None
    out = []
    rx = re.compile(r"^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2}\s+)+")
    for line in p.stdout.splitlines():
        m = rx.match(line)
        if not m:
            continue
        ins = line[m.end():].split("#")[0].strip()
        ins = re.sub(r"rip[+-]0x[0-9a-f]+", "rip+?", ins)
        if ins:
            out.append(ins)
    return out


def func_lines(dis, suffix):
    lines = dis.splitlines()
    start = None
    for i, l in enumerate(lines):
        if re.match(r"^[0-9a-f]+ <[^>]*" + re.escape(suffix) + r"[^>]*>:$", l):
            start = i
            break
    if start is None:
        return None
    out = []
    for l in lines[start + 1:]:
        if re.match(r"^[0-9a-f]+ <[^>]+>:$", l):
            break
        m = re.match(r"^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2}\s+)+\s*(.*)$", l)
        if m:
            ins = m.group(1).split("#")[0].strip()
            if ins:
                out.append(ins)
    return out


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-asmfunc-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(asm-func): " + label)
        else:
            bad += 1
            print("FAIL(asm-func): " + label + (("：" + detail) if detail else ""))

    def check_case(label, src, want_ok, needle=None):
        path = os.path.join(tmp, "case.mortise")
        write(path, src)
        p = run([BIN, "--check", path])
        text = p.stdout + p.stderr
        if want_ok:
            report(p.returncode == 0 and "semantic check passed" in text, label, text.strip())
        else:
            report(p.returncode != 0 and (needle is None or needle in text), label, text.strip())

    def compile_emit_run(label, src, want, extra_args=None, tag="run", run_it=True):
        path = os.path.join(tmp, tag + ".mortise")
        write(path, src)
        args = [BIN, "--emit"] + (extra_args or []) + [path]
        p = run(args)
        if p.returncode != 0:
            report(False, label + " --emit", (p.stdout + p.stderr).strip()[:200])
            return
        s_path = os.path.join(tmp, tag + ".s")
        s_text = re.sub(r"(?m)^    hlt$", "    mov edi, eax\n    mov eax, 60\n    syscall", p.stdout, count=1)
        write(s_path, s_text)
        c = run(["gcc", "-c", s_path, "-o", os.path.join(tmp, tag + ".o")])
        if c.returncode != 0:
            report(False, label + " --emit gcc", c.stderr.strip()[:300])
            return
        l = run(["ld", "-e", "_start", "-o", os.path.join(tmp, tag + ".elf"),
                 os.path.join(tmp, tag + ".o")])
        if l.returncode != 0:
            report(False, label + " --emit link", l.stderr.strip()[:300])
            return
        if not run_it:
            report(True, label + " --emit 编译链接（运行期按 CPU 特性跳过）")
            return
        rr = subprocess.run([os.path.join(tmp, tag + ".elf")], capture_output=True)
        report(rr.returncode == want, label + " --emit 路径 exit %d" % want,
               "got %d" % rr.returncode)

    # ---------------- 语法与 --check / --parse ----------------
    ok_src = ("""package t;
#asm public export u64 f1(u64 a) { mov rax, rdi; ret }
public #asm export u64 f2(u64 a) { mov rax, rdi; ret }
public export #asm u64 f3(u64 a) { mov rax, rdi; ret }
#section(".text.asm") public #asm export u64 f4(u64 a) { mov rax, rdi; ret }
class C {
    public C() { }
    #asm public u64 m1(u64 x) { mov rax, rsi; ret }
    public #asm u64 m2(u64 x) { mov rax, rsi; ret }
    #asm self u64 m3(u64 x) { mov rax, rsi; ret }
}
#asm s32 aliases(s32 x) {
    # line comment with braces } and semicolon ;
    /* block comment } ; */
    // line-start comment } ;
    mov eax, edi; add eax, 1; ret
}
s32 main() { C c = new C(); return (s32)f1(1) + (s32)f2(2) + (s32)f3(3) + (s32)f4(4) + (s32)c.m1(5) + (s32)c.m2(6) + (s32)c.m3(7) + aliases(8); }
""")
    check_case("#asm 顶层函数/类方法与修饰符任意顺序 --check", ok_src, True)
    parse_src = os.path.join(tmp, "parse.mortise")
    write(parse_src, ok_src)
    pp = run([BIN, "--parse", parse_src])
    report(pp.returncode == 0 and "asm {" in pp.stdout, "--parse 输出 asm 体",
           (pp.stdout + pp.stderr).strip()[:200])
    emit_src = os.path.join(tmp, "emit.mortise")
    write(emit_src, '#section(".text.boot") #asm public s32 bootfn(s32 x) { mov eax, edi; ret }\n'
                    's32 main() { return bootfn(1); }\n')
    pe = run([BIN, "--emit", emit_src])
    report(pe.returncode == 0 and '.section .text.boot,"ax",@progbits' in pe.stdout and
           " mov eax, edi; ret " in pe.stdout,
           "#asm 与 #section 同时可用（自定义节）", (pe.stdout + pe.stderr).strip()[:200])
    objp = os.path.join(tmp, "emit_obj.mortise")
    write(objp, 'package demo.sect;\nlibrary namespace api;\n#section(".text.boot") #asm public export s32 bootfn(s32 x) { mov eax, edi; ret }\n')
    po = run([BIN, "--obj", objp, "-o", os.path.join(tmp, "emit_obj.o")])
    meta = run(["readelf", "-p", ".mortise", os.path.join(tmp, "emit_obj.o")]).stdout
    report(po.returncode == 0 and "fsec bootfn .text.boot" in meta,
           "#section 元数据 fsec 记录 #asm 顶层函数", meta[:300])

    # ---------------- 运行期：顶层函数与类方法 ----------------
    runtime_src = """#asm u64 asm_add(u64 a, u64 b) { mov rax, rdi; add rax, rsi; ret }
#asm u64 asm_rdtsc() { rdtsc; ret }
#asm u32 asm_cpuid0(u32 leaf) { mov eax, edi; xor ecx, ecx; cpuid; ret }
class Calc {
    public Calc() { }
    #asm public u64 twice(u64 x) { lea rax, [rsi + rsi]; ret }
    #asm public u64 plus_one_this(u64 x) { mov rax, rdi; add rax, rsi; ret }
}
s32 main() {
    u64 a = asm_add(20, 22);
    if (a != 42) { return 1; }
    u64 t1 = asm_rdtsc();
    u64 t2 = asm_rdtsc();
    if (t1 == 0 || t2 < t1) { return 2; }
    u32 leaf = asm_cpuid0(0);
    if (leaf == 0) { return 3; }
    Calc c = new Calc();
    if (c.twice(21) != 42) { return 4; }
    if (c.plus_one_this(0) == 0) { return 5; }
    return 42;
}
"""
    path = os.path.join(tmp, "runtime.mortise")
    write(path, runtime_src)
    p = run([BIN, "--elf", path, "-o", os.path.join(tmp, "runtime.elf")])
    report(p.returncode == 0, "#asm 运行期夹具 --elf 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        rr = subprocess.run([os.path.join(tmp, "runtime.elf")], capture_output=True)
        report(rr.returncode == 42, "#asm 顶层函数/类方法 --elf 运行 exit 42",
               "got %d" % rr.returncode)
    compile_emit_run("#asm 顶层函数/类方法", runtime_src, 42, tag="runtime")

    # ---------------- SSE packed 运行期（#asm，xmm8..15 与内存形式） ----------------
    sse_src = """#asm public void sse_paddd(uptr out, uptr a, uptr b) {
    movdqu xmm8, [rsi]
    movdqu xmm9, [rdx]
    movdqa xmm10, xmm8
    paddd xmm8, xmm9
    movdqu [rdi], xmm8
    pshufd xmm15, xmm8, 0x4E
    movdqu [rdi + 16], xmm15
    ret
}
#asm public void sse_addps(uptr out, uptr a, uptr b) {
    movups xmm12, [rsi]
    movups xmm13, [rdx]
    addps xmm12, xmm13
    movups [rdi], xmm12
    ret
}
s32 main() {
    s32[8] c;
    s32[4] a;
    s32[4] b;
    a[0] = 1; a[1] = 2; a[2] = 3; a[3] = 4;
    b[0] = 10; b[1] = 20; b[2] = 30; b[3] = 40;
    sse_paddd((uptr)&c[0], (uptr)&a[0], (uptr)&b[0]);
    if (c[0] != 11 || c[1] != 22 || c[2] != 33 || c[3] != 44) return 1;
    if (c[4] != 33 || c[5] != 44 || c[6] != 11 || c[7] != 22) return 2;
    f32[4] x; f32[4] y; f32[4] z;
    x[0] = 1.0; x[1] = 2.0; x[2] = 3.0; x[3] = 4.0;
    y[0] = 0.5; y[1] = 0.5; y[2] = 0.5; y[3] = 0.5;
    sse_addps((uptr)&z[0], (uptr)&x[0], (uptr)&y[0]);
    if (z[0] != 1.5 || z[1] != 2.5 || z[2] != 3.5 || z[3] != 4.5) return 3;
    return 42;
}
"""
    check_case("#asm SSE packed 夹具 --check", sse_src, True)
    path = os.path.join(tmp, "sse.mortise")
    write(path, sse_src)
    p = run([BIN, "--elf", path, "-o", os.path.join(tmp, "sse.elf")])
    report(p.returncode == 0, "#asm SSE packed 夹具 --elf 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        rr = subprocess.run([os.path.join(tmp, "sse.elf")], capture_output=True)
        report(rr.returncode == 42, "#asm SSE packed 夹具 --elf 运行 exit 42",
               "got %d" % rr.returncode)
    compile_emit_run("#asm SSE packed 夹具", sse_src, 42, tag="sse")

    # ---------------- SSE packed 运行期（RIP 相对 + imm8 尾部，对齐数据） ----------------
    sse_rip_src = """#asm public void sse_rip_tail(uptr out) {
    pxor xmm10, xmm10
    movdqu xmm8, [rip + .Lvec]
    pshufd xmm9, [rip + .Lvec], 0x4E
    pinsrw xmm10, [rip + .Lvec], 0
    movdqu [rdi], xmm8
    movdqu [rdi + 16], xmm9
    movdqu [rdi + 32], xmm10
    ret
    .p2align 4
.Lvec:
    .quad 17179869187
    .quad 8589934593
}
s32 main() {
    s32[12] out;
    sse_rip_tail((uptr)&out[0]);
    if (out[0] != 3 || out[1] != 4 || out[2] != 1 || out[3] != 2) return 1;
    if (out[4] != 1 || out[5] != 2 || out[6] != 3 || out[7] != 4) return 2;
    if (out[8] != 3 || out[9] != 0 || out[10] != 0 || out[11] != 0) return 3;
    return 42;
}
"""
    check_case("#asm SSE RIP 尾部立即数夹具 --check", sse_rip_src, True)
    path = os.path.join(tmp, "sserip.mortise")
    write(path, sse_rip_src)
    p = run([BIN, "--elf", path, "-o", os.path.join(tmp, "sserip.elf")])
    report(p.returncode == 0, "#asm SSE RIP 尾部立即数夹具 --elf 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        rr = subprocess.run([os.path.join(tmp, "sserip.elf")], capture_output=True)
        report(rr.returncode == 42, "#asm SSE RIP 尾部立即数夹具 --elf 运行 exit 42",
               "got %d" % rr.returncode)
    compile_emit_run("#asm SSE RIP 尾部立即数夹具", sse_rip_src, 42, tag="sserip")

    # ---------------- SSE packed 库单元：--obj / --shared / --emit ----------------
    sse_lib_src = """package demo.sselib;
library namespace api;
#asm public export void api_sse_add(uptr out, uptr a, uptr b) {
    movdqu xmm8, [rsi]
    movdqu xmm9, [rdx]
    paddd xmm8, xmm9
    movdqu [rdi], xmm8
    ret
}
"""
    sse_lib_path = os.path.join(tmp, "sselib.mortise")
    write(sse_lib_path, sse_lib_src)
    sse_obj = os.path.join(tmp, "sselib.o")
    p = run([BIN, "--obj", sse_lib_path, "-o", sse_obj])
    report(p.returncode == 0, "#asm SSE packed 库单元 --obj 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        dis = run(["objdump", "-d", "-M", "intel", sse_obj]).stdout
        report(all(s in dis for s in ("movdqu xmm8,XMMWORD PTR [rsi]",
                                       "paddd  xmm8,xmm9",
                                       "movdqu XMMWORD PTR [rdi],xmm8")),
               "--obj 目标含 xmm8/xmm9 的 SSE 编码", dis[:300])
    sse_so = os.path.join(tmp, "sselib.lib")
    p = run([BIN, "--shared", sse_lib_path, "-o", sse_so])
    report(p.returncode == 0, "#asm SSE packed 库单元 --shared 编译", (p.stdout + p.stderr).strip()[:200])
    pe = run([BIN, "--emit", sse_lib_path])
    if pe.returncode == 0:
        s_path = os.path.join(tmp, "sselib.s")
        write(s_path, pe.stdout)
        pg = run(["gcc", "-c", s_path, "-o", os.path.join(tmp, "sselib_gcc.o")])
        report(pg.returncode == 0, "#asm SSE packed --emit 文本交 GNU as 汇编", pg.stderr.strip()[:300])
    else:
        report(False, "#asm SSE packed 库单元 --emit", (pe.stdout + pe.stderr).strip()[:200])


    # ---------------- AVX / AVX2 运行期（#asm，ymm 与 vzeroupper；CPU 特性守卫） ----------------
    avx2_cpu = cpu_has("avx2") and cpu_has("avx")
    avx_src = """#asm public void avx2_paddd(uptr out, uptr a, uptr b) {
    vmovdqu ymm8, [rsi]
    vmovdqu ymm9, [rdx]
    vpaddd ymm10, ymm8, ymm9
    vmovdqu [rdi], ymm10
    vzeroupper
    ret
}
#asm public void avx_addps(uptr out, uptr a, uptr b) {
    vmovups ymm8, [rsi]
    vmovups ymm9, [rdx]
    vaddps ymm10, ymm8, ymm9
    vmovups [rdi], ymm10
    vzeroupper
    ret
}
s32 main() {
    s32[8] a; s32[8] b; s32[8] c;
    a[0] = 1; a[1] = 2; a[2] = 3; a[3] = 4;
    a[4] = 5; a[5] = 6; a[6] = 7; a[7] = 8;
    b[0] = 10; b[1] = 20; b[2] = 30; b[3] = 40;
    b[4] = 50; b[5] = 60; b[6] = 70; b[7] = 80;
    avx2_paddd((uptr)&c[0], (uptr)&a[0], (uptr)&b[0]);
    if (c[0] != 11 || c[1] != 22 || c[2] != 33 || c[3] != 44) return 1;
    if (c[4] != 55 || c[5] != 66 || c[6] != 77 || c[7] != 88) return 2;
    f32[8] x; f32[8] y; f32[8] z;
    x[0] = 1.0; x[1] = 2.0; x[2] = 3.0; x[3] = 4.0;
    x[4] = 5.0; x[5] = 6.0; x[6] = 7.0; x[7] = 8.0;
    y[0] = 0.5; y[1] = 0.5; y[2] = 0.5; y[3] = 0.5;
    y[4] = 0.5; y[5] = 0.5; y[6] = 0.5; y[7] = 0.5;
    avx_addps((uptr)&z[0], (uptr)&x[0], (uptr)&y[0]);
    if (z[0] != 1.5 || z[1] != 2.5 || z[2] != 3.5 || z[3] != 4.5) return 3;
    if (z[4] != 5.5 || z[5] != 6.5 || z[6] != 7.5 || z[7] != 8.5) return 4;
    return 42;
}
"""
    check_case("#asm AVX/AVX2 夹具 --check", avx_src, True)
    path = os.path.join(tmp, "avx2.mortise")
    write(path, avx_src)
    p = run([BIN, "--elf", path, "-o", os.path.join(tmp, "avx2.elf")])
    report(p.returncode == 0, "#asm AVX/AVX2 夹具 --elf 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        if avx2_cpu:
            rr = subprocess.run([os.path.join(tmp, "avx2.elf")], capture_output=True)
            report(rr.returncode == 42, "#asm AVX/AVX2 夹具 --elf 运行 exit 42",
                   "got %d" % rr.returncode)
        else:
            print("SKIP(asm-func): #asm AVX/AVX2 夹具 --elf 运行（CPU 无 avx2）")
    compile_emit_run("#asm AVX/AVX2 夹具", avx_src, 42, tag="avx2", run_it=avx2_cpu)

    # ---------------- FMA3 运行期（#asm，vfmadd231ps ymm；CPU 特性守卫） ----------------
    fma_cpu = cpu_has("fma") and cpu_has("avx")
    fma_src = """#asm public void fma_ps(uptr out, uptr a, uptr b, uptr c) {
    vmovups ymm8, [rsi]
    vmovups ymm9, [rdx]
    vmovups ymm10, [rcx]
    vfmadd231ps ymm10, ymm8, ymm9
    vmovups [rdi], ymm10
    vzeroupper
    ret
}
s32 main() {
    f32[8] a; f32[8] b; f32[8] c; f32[8] out;
    a[0] = 1.0; a[1] = 2.0; a[2] = 3.0; a[3] = 4.0;
    a[4] = 5.0; a[5] = 6.0; a[6] = 7.0; a[7] = 8.0;
    b[0] = 0.5; b[1] = 0.5; b[2] = 0.5; b[3] = 0.5;
    b[4] = 0.5; b[5] = 0.5; b[6] = 0.5; b[7] = 0.5;
    c[0] = 1.0; c[1] = 1.0; c[2] = 1.0; c[3] = 1.0;
    c[4] = 1.0; c[5] = 1.0; c[6] = 1.0; c[7] = 1.0;
    fma_ps((uptr)&out[0], (uptr)&a[0], (uptr)&b[0], (uptr)&c[0]);
    if (out[0] != 1.5 || out[1] != 2.0 || out[2] != 2.5 || out[3] != 3.0) return 1;
    if (out[4] != 3.5 || out[5] != 4.0 || out[6] != 4.5 || out[7] != 5.0) return 2;
    return 42;
}
"""
    check_case("#asm FMA3 夹具 --check", fma_src, True)
    path = os.path.join(tmp, "fma.mortise")
    write(path, fma_src)
    p = run([BIN, "--elf", path, "-o", os.path.join(tmp, "fma.elf")])
    report(p.returncode == 0, "#asm FMA3 夹具 --elf 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        if fma_cpu:
            rr = subprocess.run([os.path.join(tmp, "fma.elf")], capture_output=True)
            report(rr.returncode == 42, "#asm FMA3 夹具 --elf 运行 exit 42",
                   "got %d" % rr.returncode)
        else:
            print("SKIP(asm-func): #asm FMA3 夹具 --elf 运行（CPU 无 fma/avx）")
    compile_emit_run("#asm FMA3 夹具", fma_src, 42, tag="fma", run_it=fma_cpu)

    # ---------------- AVX / AVX2 库单元：--obj / --shared / --emit ----------------
    avx_lib_src = """package demo.avxlib;
library namespace api;
#asm public export void api_avx_add(uptr out, uptr a, uptr b) {
    vmovdqu ymm8, [rsi]
    vmovdqu ymm9, [rdx]
    vpaddd ymm8, ymm8, ymm9
    vmovdqu [rdi], ymm8
    vzeroupper
    ret
}
"""
    avx_lib_path = os.path.join(tmp, "avxlib.mortise")
    write(avx_lib_path, avx_lib_src)
    avx_obj = os.path.join(tmp, "avxlib.o")
    p = run([BIN, "--obj", avx_lib_path, "-o", avx_obj])
    report(p.returncode == 0, "#asm AVX/AVX2 库单元 --obj 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        dis = run(["objdump", "-d", "-M", "intel", avx_obj]).stdout
        report(all(s in dis for s in ("vmovdqu ymm8,YMMWORD PTR [rsi]",
                                       "vpaddd ymm8,ymm8,ymm9",
                                       "vmovdqu YMMWORD PTR [rdi],ymm8")),
               "--obj 目标含 ymm8/ymm9 的 AVX2 编码", dis[:300])
    avx_so = os.path.join(tmp, "avxlib.lib")
    p = run([BIN, "--shared", avx_lib_path, "-o", avx_so])
    report(p.returncode == 0, "#asm AVX/AVX2 库单元 --shared 编译", (p.stdout + p.stderr).strip()[:200])
    pe = run([BIN, "--emit", avx_lib_path])
    if pe.returncode == 0:
        s_path = os.path.join(tmp, "avxlib.s")
        write(s_path, pe.stdout)
        pg = run(["gcc", "-c", s_path, "-o", os.path.join(tmp, "avxlib_gcc.o")])
        report(pg.returncode == 0, "#asm AVX/AVX2 --emit 文本交 GNU as 汇编", pg.stderr.strip()[:300])
    else:
        report(False, "#asm AVX/AVX2 库单元 --emit", (pe.stdout + pe.stderr).strip()[:200])


    # ---------------- AVX / AVX2 在 PE 路径（--target windows 共用同一汇编器） ----------------
    win_avx_src = """package demo.avxwin;
#asm public void win_avx() {
    vmovdqu ymm8, [rsp]
    vmovdqu ymm9, [rsp]
    vpaddd ymm8, ymm8, ymm9
    vzeroupper
    ret
}
s32 main() { win_avx(); return 42; }
"""
    win_avx_path = os.path.join(tmp, "avxwin.mortise")
    write(win_avx_path, win_avx_src)
    pe_win = os.path.join(tmp, "avxwin.exe")
    p = run([BIN, "--elf", "--target", "windows", win_avx_path, "-o", pe_win])
    report(p.returncode == 0, "#asm AVX/AVX2 --target windows --elf 编译",
           (p.stdout + p.stderr).strip()[:200])

    # ---------------- export：C 调用方链接运行 ----------------
    exp_src = """#asm export u64 asm_add(u64 a, u64 b) { mov rax, rdi; add rax, rsi; ret }
#asm export s32 asm_ret() { mov eax, 77; ret }
extern s32 c_call();
s32 main() { return c_call(); }
"""
    exp_path = os.path.join(tmp, "asmexp.mortise")
    write(exp_path, exp_src)
    exp_o = os.path.join(tmp, "asmexp.o")
    p = run([BIN, "--obj", exp_path, "-o", exp_o])
    report(p.returncode == 0, "export #asm --obj 编译", (p.stdout + p.stderr).strip()[:200])
    caller_c = os.path.join(tmp, "caller.c")
    write(caller_c, "extern unsigned long asm_add(unsigned long, unsigned long);\n"
                    "int c_call(void) { return (int)asm_add(20, 22); }\n")
    c_o = os.path.join(tmp, "caller.o")
    cc = run(["gcc", "-c", caller_c, "-o", c_o])
    link = run(["ld", "-e", "_start", "-o", os.path.join(tmp, "asmexp.elf"), exp_o, c_o])
    report(cc.returncode == 0 and link.returncode == 0, "export #asm 与 C 调用方链接",
           (cc.stderr + link.stderr).strip()[:300])
    if cc.returncode == 0 and link.returncode == 0:
        syms = run(["nm", exp_o]).stdout
        report(re.search(r"(?m)^[0-9a-f]+ T asm_add$", syms) is not None and
               re.search(r"(?m)^[0-9a-f]+ T asm_ret$", syms) is not None,
               "export #asm 目标文件符号为简单名全局符号", syms.strip()[-200:])
        rr = subprocess.run([os.path.join(tmp, "asmexp.elf")], capture_output=True)
        report(rr.returncode == 42, "C 调用 export #asm 运行 exit 42",
               "got %d" % rr.returncode)
    pe = run([BIN, "--emit", exp_path])
    report(pe.returncode == 0 and re.search(r"(?m)^\.global asm_add$", pe.stdout) is not None and
           re.search(r"(?m)^asm_add:$", pe.stdout) is not None,
           "--emit export #asm 发 .global 与简单标签", pe.stdout[:200])

    # ---------------- --lib 导出 #asm 给消费方 ----------------
    lib_src = """package demo.asmlib;
library namespace api;
#asm public export u64 api_add(u64 a, u64 b) { mov rax, rdi; add rax, rsi; ret }
#asm public s32 api_magic() { mov eax, 99; ret }
"""
    lib_path = os.path.join(tmp, "asmlib.mortise")
    write(lib_path, lib_src)
    lib_o = os.path.join(tmp, "asmlib.o")
    p = run([BIN, "--obj", lib_path, "-o", lib_o])
    report(p.returncode == 0, "--lib 库单元 #asm --obj 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        meta = run(["readelf", "-p", ".mortise", lib_o]).stdout
        report("fn api_add public demo.asmlib api api_add u64 2" in meta and
               "exp fn api_add api_add" in meta,
               "库元数据记录 #asm 导出 fn/exp 行", meta[:400])
    app_src = """package demo.asmapp;
import demo.asmlib.api::api_add;
import demo.asmlib.api::api_magic;
s32 main() { return (s32)api_add(20, 22) + api_magic() - 99; }
"""
    app_path = os.path.join(tmp, "asmapp.mortise")
    write(app_path, app_src)
    app_o = os.path.join(tmp, "asmapp.o")
    p = run([BIN, "--obj", "--lib", lib_o, app_path, "-o", app_o])
    report(p.returncode == 0, "--lib 消费方调用 #asm 函数 --obj", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        ld = run(["ld", "-e", "_start", "-o", os.path.join(tmp, "asmapp.elf"), app_o, lib_o])
        report(ld.returncode == 0, "--lib 消费方 #asm 链接", ld.stderr.strip()[:200])
        if ld.returncode == 0:
            rr = subprocess.run([os.path.join(tmp, "asmapp.elf")], capture_output=True)
            report(rr.returncode == 42, "--lib 消费方调用 #asm 运行 exit 42",
                   "got %d" % rr.returncode)
    pe = run([BIN, "--emit", "--lib", lib_o, app_path])
    if pe.returncode == 0:
        s = os.path.join(tmp, "asmapp.s")
        write(s, re.sub(r"(?m)^    hlt$", "    mov edi, eax\n    mov eax, 60\n    syscall",
                        pe.stdout, count=1))
        gc = run(["gcc", "-c", s, "-o", os.path.join(tmp, "asmapp_gcc.o")])
        lg = run(["ld", "-e", "_start", "-o", os.path.join(tmp, "asmapp_gcc.elf"),
                  os.path.join(tmp, "asmapp_gcc.o"), lib_o])
        ok = False
        if gc.returncode == 0 and lg.returncode == 0:
            rr = subprocess.run([os.path.join(tmp, "asmapp_gcc.elf")], capture_output=True)
            ok = rr.returncode == 42
        report(ok, "--lib 消费方 #asm --emit + GNU as 路径 exit 42",
               (gc.stderr + lg.stderr).strip()[:200])
    else:
        report(False, "--lib 消费方 #asm --emit", (pe.stdout + pe.stderr).strip()[:200])

    # ---------------- 内置汇编器新指令编码（与 GNU as 对拍） ----------------
    harness = os.path.join(tmp, "harness")
    hb = run(["gcc", "-std=c11", "-O1", "-Isrc", "tests/elf_asm_harness.c", "src/elf.c",
              "-o", harness])
    report(hb.returncode == 0, "构建内置汇编器夹具", hb.stderr.strip()[:200])
    enc_cases = [
        "in al, 0x80", "in ax, 0x80", "in eax, 0x80",
        "in al, dx", "in ax, dx", "in eax, dx",
        "out 0x80, al", "out 0x80, ax", "out 0x80, eax",
        "out dx, al", "out dx, ax", "out dx, eax",
        "rdmsr", "wrmsr", "cpuid", "rdtsc", "cli", "sti", "hlt",
        "lgdt [rax]", "lgdt [rip + __lk]", "lidt [rbx + 8]", "ltr ax", "ltr [rax]",
        "iretq", "int 0x80", "invlpg [rax]",
        "mov rax, cr0", "mov r8, cr3", "mov cr4, rbx",
        "swapgs", "sysretq", "pushfq", "popfq", "pause",
        "in al, 0x80; out dx, eax # semicolon and comment",
    ]
    enc_src = (".intel_syntax noprefix\n.global _start\n_start:\n"
               "# MORTISE_ASM_BEGIN\n    %s\n# MORTISE_ASM_END\n"
               "    mov edi, 0\n    mov eax, 60\n    syscall\n"
               ".section .bss\n__lk:\n    .zero 8\n")
    enc_bad = 0
    if hb.returncode == 0:
        for idx, ins in enumerate(enc_cases):
            s = os.path.join(tmp, "enc.s")
            write(s, enc_src % ins)
            elf = os.path.join(tmp, "enc.elf")
            obj = os.path.join(tmp, "enc.o")
            h = run([harness, s, elf])
            g = run(["gcc", "-c", s, "-o", obj])
            if h.returncode != 0 or g.returncode != 0:
                enc_bad += 1
                print("FAIL(asm-func): 编码用例 '%s' 汇编失败：%s %s" %
                      (ins, h.stderr.strip()[:80], g.stderr.strip()[:80]))
                continue
            b = disasm_lines(elf)
            a = disasm_lines(obj)
            if a is None or b is None or a != b:
                enc_bad += 1
                print("FAIL(asm-func): 编码用例 '%s' 内置/ GNU 不一致：%s / %s" %
                      (ins, a, b))
        report(enc_bad == 0, "内置汇编器新指令编码与 GNU as 一致（%d 例）" % len(enc_cases),
               "失败 %d" % enc_bad)
    # int $0x80 / sysret 别名（GNU as Intel 语法不接受这两种拼写）
    alias_s = os.path.join(tmp, "alias.s")
    write(alias_s, enc_src % "sysret; int $0x80")
    ha = run([harness, alias_s, os.path.join(tmp, "alias.elf")])
    alias_asm = ""
    if ha.returncode == 0:
        alias_asm = "\n".join(disasm_lines(os.path.join(tmp, "alias.elf")) or [])
    report(ha.returncode == 0 and "sysretq" in alias_asm and "int    0x80" in alias_asm,
           "内置汇编器接受 sysret 别名与 int $0x80", alias_asm[:160])

    # ---------------- --emit / --elf 的受保护指令文本与汇编 ----------------
    priv_src = """#asm void kops(u64 p) {
    # line comment
    /* block comment } ; */
    // line-start comment }
    in al, 0x80
    in ax, dx
    out 0x80, eax
    out dx, al
    rdmsr
    wrmsr
    cpuid
    rdtsc
    cli
    sti
    hlt
    lgdt [rdi]
    lidt [rdi + 8]
    ltr ax
    iretq
    int 0x80
    invlpg [rdi]
    mov rax, cr0
    mov r8, cr3
    mov cr4, rbx
    swapgs
    sysretq
    pushfq
    popfq
    pause
    ret
}
s32 main() { return 0; }
"""
    priv_path = os.path.join(tmp, "priv.mortise")
    write(priv_path, priv_src)
    pe = run([BIN, "--emit", "--no-gc", priv_path])
    has_body = pe.returncode == 0 and "    in al, 0x80" in pe.stdout and "    sysretq" in pe.stdout
    report(has_body, "--emit 输出 #asm 原始特权指令文本", (pe.stdout + pe.stderr).strip()[:200])
    if pe.returncode == 0:
        ps = os.path.join(tmp, "priv.s")
        write(ps, pe.stdout)
        pg = run(["gcc", "-c", ps, "-o", os.path.join(tmp, "priv.o")])
        report(pg.returncode == 0, "--emit 特权指令交 GNU as 汇编", pg.stderr.strip()[:200])
    pel = run([BIN, "--elf", "--no-gc", priv_path, "-o", os.path.join(tmp, "priv.elf")])
    report(pel.returncode == 0, "--elf 内置汇编器汇编特权指令 #asm 函数",
           (pel.stdout + pel.stderr).strip()[:200])
    if pel.returncode == 0:
        d = run(["objdump", "-d", "-M", "intel", os.path.join(tmp, "priv.elf")]).stdout
        report(all(s in d for s in ("in     al,0x80", "rdmsr", "lgdt", "iretq",
                                    "mov    rax,cr0", "swapgs", "sysretq", "pushf", "pause")),
               "--elf objdump 可见新指令", d[:300])
    # sysret / int $ 在内置路径的编码
    alias_m = """#asm void alias_ops() { sysret; int $0x80; ret }
s32 main() { return 0; }
"""
    alias_mp = os.path.join(tmp, "alias.mortise")
    write(alias_mp, alias_m)
    pa = run([BIN, "--elf", "--no-gc", alias_mp, "-o", os.path.join(tmp, "alias_m.elf")])
    alias_md = ""
    if pa.returncode == 0:
        alias_md = run(["objdump", "-d", "-M", "intel", os.path.join(tmp, "alias_m.elf")]).stdout
    report(pa.returncode == 0 and "sysretq" in alias_md and "int    0x80" in alias_md,
           "--elf 接受 sysret 与 int $0x80 写法", (pa.stdout + pa.stderr).strip()[:200])

    # ---------------- naked：无 prologue / 尾声 / 清理帧 ----------------
    naked_src = """#asm public u64 raw_add(u64 a, u64 b) { mov rax, rdi; add rax, rsi; ret }
class K {
    public K() { }
    #asm public u64 raw_mul(u64 x) { mov rax, rsi; imul rax, rax, 3; ret }
}
s32 main() { K k = new K(); return (s32)raw_add(41, 1) + (s32)k.raw_mul(0); }
"""
    naked_path = os.path.join(tmp, "naked.mortise")
    write(naked_path, naked_src)
    pe = run([BIN, "--emit", "--no-gc", naked_path])
    emit = pe.stdout
    body_ok = False
    if pe.returncode == 0:
        m = re.search(r"# MORTISE_ASM_BEGIN\n(.*?)# MORTISE_ASM_END", emit, re.S)
        body_ok = m is not None and m.group(1).strip() == "mov rax, rdi; add rax, rsi; ret"
    report(body_ok, "#asm 函数体逐字输出（标签后仅保护标记 + 原文）",
           (pe.stdout + pe.stderr).strip()[:200])
    naked_o = os.path.join(tmp, "naked.elf")
    p = run([BIN, "--elf", "--no-gc", naked_path, "-o", naked_o])
    report(p.returncode == 0, "#asm 夹具 --elf 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        d = run(["objdump", "-d", "-M", "intel", naked_o]).stdout
        raw = func_lines(d, "raw_add")
        mul = func_lines(d, "raw_mul")
        report(raw == ["mov    rax,rdi", "add    rax,rsi", "ret"],
               "顶层 #asm 函数无非裸序言/尾声", str(raw))
        report(mul is not None and not any("push" in x or "leave" in x or "rbp" in x for x in mul),
               "类方法 #asm 无非裸序言/尾声", str(mul))
        m = re.search(r"# MORTISE_ASM_BEGIN\n(.*?)# MORTISE_ASM_END", emit, re.S)
        first_region = m.group(1) if m else ""
        report(first_region and "__fc_" not in first_region and "__bsc_" not in first_region and
               "push" not in first_region and "leave" not in first_region and
               "MORTISE_VOLATILE" not in first_region,
               "#asm 函数区域不含清理帧/异常 handler/序言尾声", first_region[:160])
        rr = subprocess.run([naked_o], capture_output=True)
        report(rr.returncode == 42, "#asm naked 运行 exit 42", "got %d" % rr.returncode)

    # ---------------- opt / ICF 保护 ----------------
    icf_src = """#asm s32 ident_a(s32 x) { mov eax, edi; add eax, 1; ret }
#asm s32 ident_b(s32 x) { mov eax, edi; add eax, 1; ret }
#asm s32 ident_c(s32 x) { mov eax, edi; add eax, 2; ret }
s32 main() { return ident_a(1) + ident_b(2) + ident_c(3); }
"""
    icf_path = os.path.join(tmp, "icf.mortise")
    write(icf_path, icf_src)
    pe = run([BIN, "--emit", icf_path])
    emit = pe.stdout
    labels = re.findall(r"(?m)^(\S*ident_[abc]):$", emit)
    report(pe.returncode == 0 and len(set(labels)) == 3,
           "opt/ICF：两个同形 #asm 函数均保留独立标签", str(labels))
    count_bodies = emit.count("mov eax, edi; add eax, 1; ret")
    report(count_bodies == 2, "opt/ICF 不合并同形 #asm 函数（2 份原文）", str(count_bodies))
    peo = run([BIN, "--emit", "--no-opt", icf_path])
    report(peo.returncode == 0 and peo.stdout.count("# MORTISE_ASM_BEGIN") == 3,
           "opt 跳过全部 #asm 函数标记区间", str(peo.stdout.count("# MORTISE_ASM_BEGIN")))
    icf_elf = os.path.join(tmp, "icf.elf")
    pel = run([BIN, "--elf", icf_path, "-o", icf_elf])
    if pel.returncode == 0:
        d = run(["objdump", "-d", "-M", "intel", icf_elf]).stdout
        addrs = {}
        for l in d.splitlines():
            m = re.match(r"^([0-9a-f]+) <([^>]*ident_[abc])>:$", l)
            if m:
                addrs[m.group(2)] = int(m.group(1), 16)
        report(len(addrs) == 3 and len(set(addrs.values())) == 3,
               "ICF 后 #asm 函数地址互异", str(addrs))
        rr = subprocess.run([icf_elf], capture_output=True)
        report(rr.returncode == 10, "#asm 优化/ICF 夹具运行 exit 10", "got %d" % rr.returncode)
    else:
        report(False, "#asm 优化/ICF 夹具 --elf 编译", (pel.stdout + pel.stderr).strip()[:200])

    # ---------------- --gc ----------------
    gc_src = """#asm export s32 kept_export(s32 x) { mov eax, edi; add eax, 1; ret }
#asm s32 dead_one(s32 x) { mov eax, edi; add eax, 9; ret }
#asm s32 live_one(s32 x) { mov eax, edi; add eax, 2; ret }
s32 main() { return live_one(1); }
"""
    gc_path = os.path.join(tmp, "gc.mortise")
    write(gc_path, gc_src)
    gp = run([BIN, "--emit", "--gc", gc_path])
    ge = gp.stdout
    report(gp.returncode == 0 and "dead_one" not in ge,
           "--gc 裁剪不可达 #asm 函数（--emit）", "")
    report("kept_export" in ge and "live_one" in ge, "--gc 保留 export 与可达 #asm 函数", "")
    gel = run([BIN, "--elf", "--gc", gc_path, "-o", os.path.join(tmp, "gc.elf")])
    if gel.returncode == 0:
        syms = run(["nm", os.path.join(tmp, "gc.elf")]).stdout
        report("kept_export" in syms and "live_one" in syms and "dead_one" not in syms,
               "--gc 产物符号集：export/可达保留、不可达裁剪", syms.strip()[-300:])
        rr = subprocess.run([os.path.join(tmp, "gc.elf")], capture_output=True)
        report(rr.returncode == 3, "--gc 夹具运行 exit 3", "got %d" % rr.returncode)
    else:
        report(False, "--gc #asm --elf 编译", (gel.stdout + gel.stderr).strip()[:200])

    # ---------------- --freestanding 运行时引用扫描 ----------------
    fs_bad = """package demo.free;
library namespace kernel;
#asm public export s32 fs_bad() { call __alloc; ret }
"""
    fs_bad_p = os.path.join(tmp, "fsbad.mortise")
    write(fs_bad_p, fs_bad)
    p = run([BIN, "--obj", "--freestanding", fs_bad_p, "-o", os.path.join(tmp, "fsbad.o")])
    text = (p.stdout + p.stderr).strip()
    report(p.returncode == 2 and "--freestanding: unit references runtime symbols:" in text and
           "__alloc" in text, "--freestanding 扫描 #asm 生成文本中的运行时符号", text[:300])
    fs_ok = """package demo.free;
library namespace kernel;
#asm public export s32 fs_add(s32 a, s32 b) { mov eax, edi; add eax, esi; ret }
"""
    fs_ok_p = os.path.join(tmp, "fsok.mortise")
    write(fs_ok_p, fs_ok)
    p = run([BIN, "--obj", "--freestanding", fs_ok_p, "-o", os.path.join(tmp, "fsok.o")])
    report(p.returncode == 0, "#asm 纯导出单元 --obj --freestanding 成功",
           (p.stdout + p.stderr).strip()[:200])

    # ---------------- --obj / --shared ----------------
    sh_p = os.path.join(tmp, "shlib.mortise")
    write(sh_p, lib_src)
    p = run([BIN, "--shared", sh_p, "-o", os.path.join(tmp, "shlib.lib")])
    report(p.returncode == 0, "--shared 库单元 #asm 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        sh = os.path.join(tmp, "shlib.lib")
        hdr = run(["readelf", "-h", sh]).stdout
        sym = run(["readelf", "-sW", sh]).stdout
        report("DYN" in hdr and "api_add" in sym and "api_magic" in sym,
               "--shared 产物含 #asm 导出符号", sym[:200])

    # ---------------- 诊断 ----------------
    neg = [
        ("构造器", "class C { #asm C() { ret } }", "cannot be applied to a constructor"),
        ("析构器", "class C { #asm ~C() { ret } }", "cannot be applied to a destructor"),
        ("transform", "class C { #asm transform s32 { ret } }", "a 'transform' method"),
        ("from", "class C { #asm from s32 v { ret } }", "a 'from' method"),
        ("override", "class C { #asm override I::m s32 m() { ret } }", "an 'override' method"),
        ("iteration", "class C { #asm iteration s32 { ret } }", "an 'iteration' declaration"),
        ("abstract 方法", "class C { #asm abstract s32 m() { ret } }", "an abstract method"),
        ("泛型函数", "#asm T f<T>(T x) { ret }", "a generic function"),
        ("泛型方法", "class C { #asm T m<T>(T x) { ret } }", "a generic method"),
        ("extern", "#asm extern s32 f();", "cannot be applied to an 'extern' declaration"),
        ("#asm + #align", "#align(8) #asm s32 f() { ret }", "cannot be combined"),
        ("重复 #asm", "#asm #asm s32 f() { ret }", "duplicate '#asm'"),
        ("类声明", "#asm class C { }", "class declarations"),
        ("字段", "class C { #asm s32 x; }", "not class fields"),
        ("无体函数", "#asm s32 f();", "requires a function body"),
        ("无体方法", "class C { #asm s32 m(); }", "requires a method body"),
        ("全局数据", "#asm global s32 x = 1;", "not global data"),
    ]
    for name, src, needle in neg:
        check_case("#asm 负例：" + name, src + "\n", False, needle)
    # Mortise 语句进汇编器
    bad_body = """#asm s32 f(s32 a) {
    return a + 1;
}
s32 main() { return f(1); }
"""
    bad_p = os.path.join(tmp, "badbody.mortise")
    write(bad_p, bad_body)
    p = run([BIN, "--elf", bad_p, "-o", os.path.join(tmp, "badbody.elf")])
    text = (p.stdout + p.stderr)
    report(p.returncode != 0 and "unknown instruction" in text and "(line " in text,
           "体内 Mortise 语句由内置汇编器报错并带行号", text.strip()[:200])
    pe = run([BIN, "--emit", bad_p])
    if pe.returncode == 0:
        bs = os.path.join(tmp, "badbody.s")
        write(bs, pe.stdout)
        g = run(["gcc", "-c", bs, "-o", os.path.join(tmp, "badbody.o")])
        report(g.returncode != 0 and "badbody.s:" in g.stderr,
               "体内 Mortise 语句交 GNU as 报错并带位置", g.stderr.strip()[:200])
    else:
        report(False, "体内 Mortise 语句 --emit", (pe.stdout + pe.stderr).strip()[:200])

    if bad:
        print(f"FAIL(asm-func): {bad} 项失败")
        return 1
    print("PASS(asm-func): 全部断言通过")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
