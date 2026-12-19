#!/usr/bin/env python3
"""内联汇编语句 asm { ... } 回归（规范 §28）

覆盖：
  - 语法：仅作语句（函数 / 方法 / 构造器 / 析构器 / 普通块 / 循环 / try / switch），
    空块、上下文关键字（asm 变量/函数名、asm(...) 内建调用）、--parse
  - 负例：表达式位置 / 顶层 / 候选格式（!asm、[asm]、::asm、asm::、<asm>）解析错误；
    块内 Mortise 语句 / 未知指令 / 未知 [name] / 同块重名标签由汇编器或码生报错
  - 运行期：局部/形参/this 经 [name] 读写、多块/嵌套块/循环/try、块内标签循环、
    全局（export / 文件局部 / 命名空间 / extern 数据）、块前后局部值正确、
    asm("...") 内建仍正常；--elf 与 --emit+gcc 两条路径结果一致
  - --emit：MORTISE_INLINE_ASM_BEGIN/END 与 FUNC 标记、原文逐字保留、块内标签唯一化、
    含内联汇编函数不被 ICF 合并、非 asm 函数仍优化 / ICF 合并（对照）
  - 其它路径：--obj / --shared / --lib 消费、--gc、--freestanding 扫描原文、--target windows
  - AVX/AVX2 内联 asm 运行期夹具：/proc/cpuinfo 无 avx2/avx 时跳过运行期断言
"""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.path.join(ROOT, "build", "mortisec")
STDLIB = os.path.join(ROOT, "..", "stdlib", "mortise")


def run(args, cwd=ROOT):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True, errors="replace")


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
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


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-iasm-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(inline-asm): " + label)
        else:
            bad += 1
            print("FAIL(inline-asm): " + label + (("：" + detail) if detail else ""))

    def case_file(tag, text):
        path = os.path.join(tmp, tag + ".mortise")
        write(path, text)
        return path

    def check_ok(label, src, tag):
        path = case_file(tag, src)
        p = run([BIN, "--check", path])
        text = p.stdout + p.stderr
        report(p.returncode == 0 and "semantic check passed" in text, label, text.strip()[:300])

    def check_parse_err(label, src, tag):
        path = case_file(tag, src)
        p = run([BIN, "--check", path])
        text = p.stdout + p.stderr
        report(p.returncode != 0 and "parse error" in text, label, text.strip()[:300])

    def check_codegen_err(label, src, needles, tag):
        path = case_file(tag, src)
        p = run([BIN, "--elf", path, "-o", os.path.join(tmp, tag + ".elf")])
        text = p.stdout + p.stderr
        report(p.returncode != 0 and all(n in text for n in needles), label, text.strip()[:400])

    def emit_to_exe(tag, emitted, provider_o=None):
        s_path = os.path.join(tmp, tag + ".s")
        s_text = re.sub(r"(?m)^    hlt$", "    mov edi, eax\n    mov eax, 60\n    syscall",
                        emitted, count=1)
        write(s_path, s_text)
        o_path = os.path.join(tmp, tag + ".o")
        c = run(["gcc", "-c", s_path, "-o", o_path])
        if c.returncode != 0:
            return None, c.stderr.strip()[:300]
        elf = os.path.join(tmp, tag + "_gcc.elf")
        cmd = ["ld", "-e", "_start", "-o", elf, o_path]
        if provider_o:
            cmd.append(provider_o)
        l = run(cmd)
        if l.returncode != 0:
            return None, l.stderr.strip()[:300]
        return elf, ""

    def elf_run_fixture(label, tag, files, want, extra=None):
        paths = []
        for k, text in enumerate(files):
            paths.append(case_file(tag + "_f%d" % k, text))
        elf = os.path.join(tmp, tag + "_elf.elf")
        p = run([BIN, "--elf"] + (extra or []) + paths + ["-o", elf])
        if p.returncode != 0:
            report(False, label + "（--elf 编译）", (p.stdout + p.stderr).strip()[:400])
            return
        rr = subprocess.run([elf], capture_output=True)
        report(rr.returncode == want, label + "（--elf 运行 exit %d）" % want,
               "got %d" % rr.returncode)

    def emit_run_fixture(label, tag, files, want, extra=None, provider_o=None):
        paths = []
        for k, text in enumerate(files):
            paths.append(case_file(tag + "_e%d" % k, text))
        p = run([BIN, "--emit"] + (extra or []) + paths)
        if p.returncode != 0:
            report(False, label + "（--emit 编译）", (p.stdout + p.stderr).strip()[:400])
            return
        elf, err = emit_to_exe(tag, p.stdout, provider_o)
        if not elf:
            report(False, label + "（gcc/ld）", err)
            return
        rr = subprocess.run([elf], capture_output=True)
        report(rr.returncode == want, label + "（--emit+gcc 运行 exit %d）" % want,
               "got %d" % rr.returncode)

    def both_paths(label, tag, files, want, extra=None):
        elf_run_fixture(label, tag + "_a", files, want, extra)
        emit_run_fixture(label, tag + "_b", files, want, extra)

    # ---------------- 语法 / 上下文关键字 / 位置 ----------------
    placement_src = """package t;
class C {
    public C() { asm {} }
    public ~C() { asm {} }
    public void m() { asm {} }
}
s32 main() {
    asm {}
    { asm {} }
    if (true) { asm {} }
    while (false) { asm {} }
    for (s32 i = 0; i < 0; i = i + 1) { asm {} }
    try { asm {} } catch (...) { asm {} } finally { asm {} }
    switch (1) { case 1: asm {} break; default: asm {} }
    return 0;
}
"""
    check_ok("语句位置：函数/方法/构造器/析构器/块/循环/try/switch + 空块 --check", placement_src, "placement")
    pp = run([BIN, "--parse", case_file("parse", placement_src)])
    report(pp.returncode == 0 and "asm {" in pp.stdout, "--parse 输出 asm 块", (pp.stdout + pp.stderr).strip()[:200])

    kw_src = """package t;
s32 asm(s32 x) { return x + 1; }
s32 use_asm_var() {
    s32 asm = 4;
    asm = asm + 1;
    return asm;
}
s32 main() {
    if (use_asm_var() != 5) return 1;
    return asm(41);
}
"""
    check_ok("上下文关键字：asm 函数名 / asm 局部变量名与 asm(...) 共存 --check", kw_src, "kw")
    both_paths("上下文关键字 asm 变量 / 函数名 / asm() 调用", "kwrun", [kw_src], 42)

    builtin_src = """package t;
import mortise.arch.x86_64::*;
s32 main() {
    s32 x = 1;
    asm {
        add dword ptr [x], 2
    }
    s32 r = (s32)asm("mov eax, 39; ret");
    if (x != 3) return 1;
    return r;
}
"""
    both_paths("asm { } 与 asm(\"...\") 内建消歧", "builtin", [builtin_src], 39, ["--stdlib", STDLIB])

    sse_src = """package t;
s32 main() {
    s32[4] a;
    s32[4] b;
    s32[4] c;
    a[0] = 1; a[1] = 2; a[2] = 3; a[3] = 4;
    b[0] = 10; b[1] = 20; b[2] = 30; b[3] = 40;
    s32* pa = &a[0];
    s32* pb = &b[0];
    s32* pc = &c[0];
    asm {
        mov rax, [pa]
        movdqu xmm8, [rax]
        mov rax, [pb]
        movdqu xmm9, [rax]
        paddd xmm8, xmm9
        mov rax, [pc]
        movdqu [rax], xmm8
    }
    if (c[0] != 11 || c[1] != 22 || c[2] != 33 || c[3] != 44) return 1;
    return 42;
}
"""
    both_paths("SSE packed 内联 asm（xmm8/xmm9、movdqu、paddd）", "ssepack", [sse_src], 42)


    avx_src = """package t;
s32 main() {
    s32[8] a;
    s32[8] b;
    s32[8] c;
    a[0] = 1; a[1] = 2; a[2] = 3; a[3] = 4;
    a[4] = 5; a[5] = 6; a[6] = 7; a[7] = 8;
    b[0] = 10; b[1] = 20; b[2] = 30; b[3] = 40;
    b[4] = 50; b[5] = 60; b[6] = 70; b[7] = 80;
    s32* pa = &a[0];
    s32* pb = &b[0];
    s32* pc = &c[0];
    asm {
        mov rax, [pa]
        vmovdqu ymm8, [rax]
        mov rax, [pb]
        vmovdqu ymm9, [rax]
        vpaddd ymm10, ymm8, ymm9
        mov rax, [pc]
        vmovdqu [rax], ymm10
        vzeroupper
    }
    if (c[0] != 11 || c[1] != 22 || c[2] != 33 || c[3] != 44) return 1;
    if (c[4] != 55 || c[5] != 66 || c[6] != 77 || c[7] != 88) return 2;
    return 42;
}
"""
    if cpu_has("avx2") and cpu_has("avx"):
        both_paths("AVX/AVX2 内联 asm（ymm8..ymm10、vmovdqu、vpaddd、vzeroupper）",
                   "avx2pack", [avx_src], 42)
    else:
        print("SKIP(inline-asm): AVX/AVX2 内联 asm 运行期夹具（CPU 无 avx2）")


    # ---------------- 负例：语法位置 ----------------
    check_parse_err("表达式位置 asm { ... } 解析错误",
                    "package t;\ns32 main() { s32 x = 1; x = asm { mov eax, 1 }; return x; }\n", "expr_pos")
    check_parse_err("顶层 asm { ... } 解析错误",
                    "package t;\nasm { mov eax, 1 }\ns32 main() { return 0; }\n", "top_level")
    check_parse_err("候选格式 !asm { } 保持解析错误",
                    "package t;\ns32 main() { !asm { nop } return 0; }\n", "cand_bang")
    check_parse_err("候选格式 [asm] { } 保持解析错误",
                    "package t;\ns32 main() { [asm] { nop } return 0; }\n", "cand_brack")
    check_parse_err("候选格式 ::asm { } 保持解析错误",
                    "package t;\ns32 main() { ::asm { nop } return 0; }\n", "cand_dcolon")
    check_parse_err("候选格式 asm:: { } 保持解析错误",
                    "package t;\ns32 main() { asm:: { nop } return 0; }\n", "cand_asm_dcolon")
    check_parse_err("候选格式 <asm> { } 保持解析错误",
                    "package t;\ns32 main() { <asm> { nop } return 0; }\n", "cand_angle")

    # ---------------- 负例：块内容 / 码生诊断 ----------------
    check_codegen_err("块内 Mortise 语句由汇编器报错并带行号",
                      "package t;\ns32 main() { s32 x = 1; asm { x = x + 1; } return x; }\n",
                      ["unknown instruction", "(line "], "bad_stmt")
    check_codegen_err("块内未知指令报错并带行号",
                      "package t;\ns32 main() { asm { bogus rax, rbx } return 0; }\n",
                      ["unknown instruction", "(line "], "bad_insn")
    check_codegen_err("未知 [name] 报清晰错误并带行号",
                      "package t;\ns32 main() { s32 x = 1; asm { mov eax, [nope] } return x; }\n",
                      ["unknown operand '[nope]'", "line "], "bad_name")
    check_codegen_err("同块重名标签报错",
                      "package t;\ns32 main() { asm {\nlp:\n mov eax, 1\nlp:\n mov eax, 2\n } return 0; }\n",
                      ["duplicate inline asm label 'lp'"], "dup_label")
    check_codegen_err("全局数据名引用不支持位移",
                      "package t;\nglobal s32 gv = 1;\ns32 main() { asm { mov eax, [gv+4] } return 0; }\n",
                      ["does not support a displacement"], "gdisp")

    # ---------------- 运行期：局部 / 形参 / 嵌套 / 标签 / 方法 / 破坏 ----------------
    runtime_src = """package t;
import mortise.arch.x86_64::*;
s32 add41(s32 x) {
    asm {
        add dword ptr [x], 41
    }
    return x;
}
s32 clobber(u64 x) {
    u64 keep = x + 100;
    s32 a = 7;
    s32 b = 9;
    s32 c = 11;
    asm {
        mov rax, 123456
        mov rcx, 222
        mov rdx, 333
        mov rsi, 444
        mov rdi, 555
        mov r8, 666
        mov r9, 777
        mov r10, 888
        mov r11, 999
        mov eax, [a]
        add eax, [b]
        add eax, [c]
        mov [a], eax
    }
    if (a != 27) return 1;
    return keep + x + a;
}
class C {
    public s32 field;
    public C() {
        s32 t = 4;
        asm {
            add dword ptr [t], 3
        }
        this.field = t;
    }
    public ~C() {
        asm {
            mov eax, 0
        }
    }
    public s32 get(s32 add) {
        s32 r = 0;
        asm {
            mov rax, [this]
            mov eax, [rax+16]
            add eax, [add]
            mov [r], eax
        }
        return r;
    }
}
s32 nested() {
    s32 r = 0;
    asm {
        mov dword ptr [r], 1
    }
    {
        asm {
            add dword ptr [r], 2
        }
    }
    for (s32 i = 0; i < 3; i = i + 1) {
        asm {
            add dword ptr [r], 1
        }
    }
    s32 j = 0;
    while (j < 2) {
        asm {
            add dword ptr [r], 4
        }
        j = j + 1;
    }
    try {
        asm {
            add dword ptr [r], 8
        }
    } catch (...) {
        asm {
            add dword ptr [r], 100
        }
    } finally {
        asm {
            add dword ptr [r], 16
        }
    }
    return r;
}
s32 labelsum() {
    s32 i = 0;
    s32 sum = 0;
    asm {
        mov dword ptr [i], 0
        mov dword ptr [sum], 0
    lp:
        mov eax, [i]
        cmp eax, 5
        jge done
        add [sum], eax
        add dword ptr [i], 1
        jmp lp
    done:
    }
    return sum;
}
s32 two_blocks() {
    s32 x = 0;
    asm {
        mov dword ptr [x], 1
    }
    asm {
        add dword ptr [x], 1
    }
    return x;
}
s32 label_a() {
    s32 x = 0;
    asm {
        xor eax, eax
    loop:
        add dword ptr [x], 1
        add eax, 1
        cmp eax, 10
        jl loop
    }
    return x;
}
s32 label_b() {
    s32 x = 0;
    asm {
        xor eax, eax
    loop:
        add dword ptr [x], 1
        add eax, 1
        cmp eax, 10
        jl loop
    }
    return x;
}
s32 empty() {
    asm {}
    return 7;
}
s32 builtin_call() {
    return (s32)asm("mov eax, 42; ret");
}
s32 main() {
    if (add41(1) != 42) return 1;
    if (clobber(20) != 167) return 2;
    C c = new C();
    if (c.field != 7) return 3;
    if (c.get(35) != 42) return 4;
    if (nested() != 38) return 5;
    if (labelsum() != 10) return 6;
    if (two_blocks() != 2) return 7;
    if (label_a() != 10) return 8;
    if (label_b() != 10) return 9;
    if (empty() != 7) return 10;
    if (builtin_call() != 42) return 11;
    return 42;
}
"""
    both_paths("运行期：局部/形参/this/嵌套/标签/破坏/内建", "runtime", [runtime_src], 42,
               ["--stdlib", STDLIB])

    # ---------------- 运行期：全局（export / 文件局部 / 命名空间 / extern） ----------------
    global_main = """package t;
import t.n;
export global s32 gexp = 11;
global s32 gfile = 20;
s32 main() {
    s32 x = 0;
    asm {
        mov eax, [gexp]
        mov [x], eax
    }
    if (x != 11) return 1;
    asm {
        mov eax, [gfile]
        mov [x], eax
    }
    if (x != 20) return 2;
    x = n::read_ns_global();
    if (x != 30) return 3;
    asm {
        add dword ptr [gexp], 1
        add dword ptr [gfile], 2
    }
    if (gexp != 12) return 4;
    if (gfile != 22) return 5;
    return 42;
}
"""
    global_ns = """package t;
namespace n;
global s32 gns = 30;
export s32 read_ns_global() {
    s32 x = 0;
    asm {
        mov eax, [gns]
        mov [x], eax
    }
    return x;
}
"""
    both_paths("运行期：export / 文件局部 / 命名空间全局读写", "globals",
               [global_main, global_ns], 42)

    extern_src = """package t;
extern s32 gext;
s32 main() {
    s32 x = 0;
    asm {
        mov eax, [gext]
        mov [x], eax
        add dword ptr [gext], 9
    }
    if (x != 33) return 1;
    if (gext != 42) return 2;
    return 42;
}
"""
    provider_s = ".data\n.global gext\ngext:\n    .long 33\n"
    provider_s_path = os.path.join(tmp, "gext_provider.s")
    write(provider_s_path, provider_s)
    provider_o = os.path.join(tmp, "gext_provider.o")
    pc = run(["gcc", "-c", provider_s_path, "-o", provider_o])
    report(pc.returncode == 0, "extern 数据提供者汇编", pc.stderr.strip()[:200])
    # --obj + ld 路径（内置汇编器）
    ext_path = case_file("extern_obj", extern_src)
    ext_o = os.path.join(tmp, "extern_obj.o")
    p = run([BIN, "--obj", ext_path, "-o", ext_o])
    if p.returncode == 0:
        elf = os.path.join(tmp, "extern_obj.elf")
        l = run(["ld", "-e", "_start", "-o", elf, ext_o, provider_o])
        if l.returncode == 0:
            rr = subprocess.run([elf], capture_output=True)
            report(rr.returncode == 42, "extern 数据：--obj + ld 运行 exit 42", "got %d" % rr.returncode)
        else:
            report(False, "extern 数据：--obj + ld 链接", l.stderr.strip()[:300])
    else:
        report(False, "extern 数据：--obj 编译", (p.stdout + p.stderr).strip()[:300])
    emit_run_fixture("extern 数据：--emit+gcc（GNU as）", "extern_emit", [extern_src], 42,
                     provider_o=provider_o)

    # ---------------- --emit 文本 / 标记 / 原文 / 优化与 ICF 保护 ----------------
    protect_src = """package p;
s32 keep_asm() {
    asm {
        mov eax, 42 # inline literal
        add eax, 1
    }
    return 0;
}
s32 dup_a() {
    asm { mov eax, 7 }
    return 0;
}
s32 dup_b() {
    asm { mov eax, 7 }
    return 0;
}
s32 plain_a() { return 9; }
s32 plain_b() { return 9; }
s32 divc(s32 x) { return x / 4; }
s32 main() { return keep_asm() + dup_a() + dup_b() + plain_a() + plain_b() + divc(8); }
"""
    protect_path = case_file("protect", protect_src)
    pe = run([BIN, "--emit", protect_path])
    emit = pe.stdout
    report(pe.returncode == 0, "保护夹具 --emit 编译", (pe.stdout + pe.stderr).strip()[:300])
    report("# MORTISE_INLINE_ASM_BEGIN" in emit and "# MORTISE_INLINE_ASM_END" in emit,
           "--emit 含块级 MORTISE_INLINE_ASM_BEGIN/END 标记", emit[:200])
    report("# MORTISE_INLINE_ASM_FUNC_BEGIN" in emit and "# MORTISE_INLINE_ASM_FUNC_END" in emit,
           "--emit 含函数级 INLINE_ASM_FUNC 标记", "")
    report("mov eax, 42 # inline literal" in emit and "add eax, 1" in emit,
           "--emit 保留 asm 原文逐字文本", "")
    report(emit.count("mov eax, 7") == 2, "ICF 不合并含内联 asm 的同形函数（2 份原文）",
           "count=%d" % emit.count("mov eax, 7"))
    pn = run([BIN, "--emit", "--no-icf", "--no-opt", protect_path])
    ref = pn.stdout
    report(pn.returncode == 0 and ref.count("mov eax, 7") == 2,
           "--no-icf 对照：含 asm 同形函数同样 2 份原文", "")
    d9 = ref.count("mov eax, 9") - emit.count("mov eax, 9")
    report(d9 == 1, "ICF 仍合并普通同形函数（对照：差 1 份函数体）",
           "default=%d ref=%d" % (emit.count("mov eax, 9"), ref.count("mov eax, 9")))
    report("idiv" in ref and "idiv" not in emit,
           "非 asm 函数仍被优化（除数 4 魔数化，对照）", "ref has idiv=%s" % ("idiv" in ref))
    # 含内联 asm 函数整段与 --no-opt 一致（函数标记区间逐字对比）
    def func_region(text, suffix):
        m = re.search(r"(?ms)^# MORTISE_INLINE_ASM_FUNC_BEGIN\n(?:(?!# MORTISE_INLINE_ASM_FUNC_END\n).)*?"
                      r"^[A-Za-z0-9_$]*" + re.escape(suffix) + r":\n.*?^# MORTISE_INLINE_ASM_FUNC_END\n",
                      text)
        return m.group(0) if m else None
    r1 = func_region(emit, "keep_asm")
    r2 = func_region(ref, "keep_asm")
    report(r1 is not None and r1 == r2,
           "含内联 asm 函数标记区间与 --no-opt 逐字一致（整函数优化跳过）", "")

    labels_src = """package p;
s32 f1() { s32 x = 0; asm {\nlp:\n add dword ptr [x], 1\n add eax, 1\n cmp eax, 2\n jl lp\n } return x; }
s32 f2() { s32 x = 0; asm {\nlp:\n add dword ptr [x], 1\n add eax, 1\n cmp eax, 2\n jl lp\n } return x; }
s32 main() { return f1() + f2(); }
"""
    lp = case_file("labels_emit", labels_src)
    pl = run([BIN, "--emit", lp])
    lab = re.findall(r"__iasm\$\d+\$lp", pl.stdout)
    report(pl.returncode == 0 and len(set(lab)) == 2,
           "块内标签改写成唯一符号且不泄漏到其它块", str(lab)[:200])

    # ---------------- --gc / --freestanding / --obj / --shared / --lib / windows ----------------
    gc_src = """package demo.gc;
export global s32 gkeep = 5;
export s32 gc_helper() { return 7; }
s32 dead_fn() {
    asm { mov eax, 1 }
    return 1;
}
s32 use_helper() {
    s32 x = 0;
    asm {
        call gc_helper
        mov [x], eax
    }
    return x;
}
s32 main() { return use_helper(); }
"""
    gp = case_file("gc", gc_src)
    pg = run([BIN, "--emit", "--gc", gp])
    gt = pg.stdout
    report(pg.returncode == 0 and "call gc_helper" in gt and "gc_helper" in gt and
           "gkeep" in gt and "dead_fn" not in gt,
           "--gc 保留 export / 可达函数与 asm 原文、裁剪不可达函数", (pg.stdout + pg.stderr).strip()[:400])

    fs_ok = """package demo.freeinline;
library namespace kernel;
public export s32 kadd(s32 x) {
    asm {
        add dword ptr [x], 41
    }
    return x;
}
"""
    fsp = case_file("fs_ok", fs_ok)
    p = run([BIN, "--obj", "--freestanding", fsp, "-o", os.path.join(tmp, "fs_ok.o")])
    report(p.returncode == 0, "--freestanding 纯导出内联 asm 单元 --obj 成功",
           (p.stdout + p.stderr).strip()[:200])
    fs_bad = """package demo.freeinline;
library namespace kernel;
public export s32 kbad(s32 x) {
    asm {
        call __alloc
    }
    return x;
}
"""
    fbp = case_file("fs_bad", fs_bad)
    p = run([BIN, "--obj", "--freestanding", fbp, "-o", os.path.join(tmp, "fs_bad.o")])
    text = p.stdout + p.stderr
    report(p.returncode != 0 and "__alloc" in text and "runtime symbol" in text,
           "--freestanding 扫描内联 asm 原文里的运行时符号并拒绝", text.strip()[:300])

    lib_src = """package demo.il;
library namespace api;
public export s32 add41(s32 x) {
    asm {
        add dword ptr [x], 41
    }
    return x;
}
"""
    libp = case_file("lib", lib_src)
    lib_o = os.path.join(tmp, "lib.o")
    p = run([BIN, "--obj", libp, "-o", lib_o])
    report(p.returncode == 0, "--obj 库单元含内联 asm 编译", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        meta = run(["readelf", "-p", ".mortise", lib_o]).stdout
        report("MORTISE 5 x86_64 little" in meta and "fn add41" in meta,
               "库元数据 ABI 5 不变且导出 add41", meta[:300])
    sh = os.path.join(tmp, "lib.so")
    p = run([BIN, "--shared", libp, "-o", sh])
    report(p.returncode == 0, "--shared 库单元含内联 asm 编译", (p.stdout + p.stderr).strip()[:200])
    app_src = """package demo.ilapp;
import demo.il.api::add41;
s32 main() { return add41(1); }
"""
    appp = case_file("app", app_src)
    app_o = os.path.join(tmp, "app.o")
    p = run([BIN, "--obj", "--lib", lib_o, appp, "-o", app_o])
    if p.returncode == 0:
        elf = os.path.join(tmp, "app.elf")
        l = run(["ld", "-e", "_start", "-o", elf, app_o, lib_o])
        if l.returncode == 0:
            rr = subprocess.run([elf], capture_output=True)
            report(rr.returncode == 42, "--lib 消费内联 asm 导出函数运行 exit 42",
                   "got %d" % rr.returncode)
        else:
            report(False, "--lib 消费链接", l.stderr.strip()[:200])
    else:
        report(False, "--lib 消费 --obj 编译", (p.stdout + p.stderr).strip()[:200])

    win_src = "package t;\ns32 main() { s32 x = 1; asm { add dword ptr [x], 41 } return x; }\n"
    winp = case_file("win", win_src)
    p = run([BIN, "--check", "--target", "windows", winp])
    report(p.returncode == 0, "--target windows --check 照常", (p.stdout + p.stderr).strip()[:200])
    pe_win = os.path.join(tmp, "win.exe")
    p = run([BIN, "--elf", "--target", "windows", winp, "-o", pe_win])
    report(p.returncode == 0, "--target windows --elf 含内联 asm 编译", (p.stdout + p.stderr).strip()[:200])

    if bad:
        print(f"FAIL(inline-asm): {bad} 项失败")
        return 1
    print("PASS(inline-asm): 全部断言通过")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
