#!/usr/bin/env python3
"""asm()/asmVoid() 编译器内建回归（mortise.arch.x86_64）

覆盖：
  - import 形式（通配 / 显式成员 / 命名空间限定 / 点号）与 1..7 参重载解析
  - 运行期：asm 返回 rax，asmVoid 丢弃；rdi/rsi/rdx/rcx/r8/r9 实参顺序；
    caller-saved 被破坏后局部变量仍正确；注释、分号、转义换行
  - 每个调用点合成独立局部裸汇编函数：--emit 含原文、opt/ICF 不合并、对象无 prologue
  - --elf / --emit+gcc / --obj / --shared / --check / --gc / --freestanding 全路径
  - --lib 消费侧：接受 .o / .so 元数据里的 asmfn 行，无运行时符号依赖
  - 诊断：非字面量 code、超 6 个参数、类型不符、0 参数
  - 未写 ret：编译器不追加（原文进合成段，行为见规范）
"""
import os
import re
import shutil
import subprocess
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.path.join(ROOT, "build", "mortisec")
STDLIB = os.path.join(ROOT, "..", "stdlib", "mortise")
X86_SRC = os.path.join(STDLIB, "arch", "x86_64.mortise")


def run(args, cwd=ROOT):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True, errors="replace")


def write(path, text):
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)


def func_insns(dis, name):
    lines = dis.splitlines()
    start = None
    for i, l in enumerate(lines):
        if re.match(r"^[0-9a-f]+ <" + re.escape(name) + r">:$", l):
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
    tmp = tempfile.mkdtemp(prefix="mortise-asmb-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(asm-builtin): " + label)
        else:
            bad += 1
            print("FAIL(asm-builtin): " + label + (("：" + detail) if detail else ""))

    def case_path(tag):
        return os.path.join(tmp, tag + ".mortise")

    def check_ok(label, src, tag, flags=None):
        path = case_path(tag)
        write(path, src)
        p = run([BIN, "--check", "--stdlib", STDLIB] + (flags or []) + [path])
        text = p.stdout + p.stderr
        report(p.returncode == 0 and "semantic check passed" in text, label, text.strip()[:300])

    def check_err(label, src, needle, tag, flags=None):
        path = case_path(tag)
        write(path, src)
        p = run([BIN, "--check", "--stdlib", STDLIB] + (flags or []) + [path])
        text = p.stdout + p.stderr
        report(p.returncode != 0 and needle in text, label, text.strip()[:300])

    def elf_run(label, src, want, tag, flags=None):
        path = case_path(tag)
        write(path, src)
        elf = os.path.join(tmp, tag + ".elf")
        p = run([BIN, "--elf", "--stdlib", STDLIB] + (flags or []) + [path, "-o", elf])
        if p.returncode != 0:
            report(False, label + "（--elf 编译）", (p.stdout + p.stderr).strip()[:300])
            return
        rr = subprocess.run([elf], capture_output=True)
        report(rr.returncode == want, label, ("got %d" % rr.returncode))

    def emit_run(label, src, want, tag, flags):
        path = case_path(tag)
        write(path, src)
        p = run([BIN, "--emit"] + flags + [path])
        if p.returncode != 0:
            report(False, label + "（--emit）", (p.stdout + p.stderr).strip()[:300])
            return
        s_path = os.path.join(tmp, tag + ".s")
        s_text = re.sub(r"(?m)^    hlt$",
                        "    mov edi, eax\n    mov eax, 60\n    syscall",
                        p.stdout, count=1)
        write(s_path, s_text)
        o_path = os.path.join(tmp, tag + ".o")
        c = run(["gcc", "-c", s_path, "-o", o_path])
        if c.returncode != 0:
            report(False, label + "（gcc）", c.stderr.strip()[:300])
            return
        elf = os.path.join(tmp, tag + "_gcc.elf")
        l = run(["ld", "-e", "_start", "-o", elf, o_path])
        if l.returncode != 0:
            report(False, label + "（ld）", l.stderr.strip()[:300])
            return
        rr = subprocess.run([elf], capture_output=True)
        report(rr.returncode == want, label, ("got %d" % rr.returncode))

    # ---------------- import 与重载解析 --check ----------------
    import_cases = [
        ("通配 import::*", "import mortise.arch.x86_64::*;", 'asm("mov eax, 1; ret")'),
        ("显式成员 import::asm", "import mortise.arch.x86_64::asm;", 'asm("mov eax, 1; ret")'),
        ("命名空间 import", "import mortise.arch.x86_64;", 'x86_64::asm("mov eax, 1; ret")'),
    ]
    for idx, (label, imp, call) in enumerate(import_cases):
        src = ("package t;\n" + imp + "\ns32 main() { return (s32)" + call + "; }\n")
        check_ok("import 解析：" + label, src, "imp%d" % idx)
    dot_src = ('package t;\nimport mortise.arch.x86_64;\n'
               's32 main() { return (s32)x86_64.asm("mov eax, 1; ret"); }\n')
    check_ok("import 解析：命名空间点号调用 x86_64.asm", dot_src, "impdot")

    overload_src = r'''package t;
import mortise.arch.x86_64::*;
s32 main() {
    if (asm("mov eax, 1; ret") != 1) return 1;
    if (asm("mov eax, edi; ret", 2) != 2) return 2;
    if (asm("mov eax, esi; ret", 0, 3) != 3) return 3;
    if (asm("mov eax, edx; ret", 0, 0, 4) != 4) return 4;
    if (asm("mov eax, ecx; ret", 0, 0, 0, 5) != 5) return 5;
    if (asm("mov eax, r8d; ret", 0, 0, 0, 0, 6) != 6) return 6;
    if (asm("mov eax, r9d; ret", 0, 0, 0, 0, 0, 7) != 7) return 7;
    asmVoid("ret");
    asmVoid("ret", 1);
    asmVoid("ret", 1, 2);
    asmVoid("ret", 1, 2, 3);
    asmVoid("ret", 1, 2, 3, 4);
    asmVoid("ret", 1, 2, 3, 4, 5);
    asmVoid("ret", 1, 2, 3, 4, 5, 6);
    return 0;
}
'''
    check_ok("重载：asm/asmVoid 1..7 参全部可解析", overload_src, "overloads")

    runtime_src = r'''package t;
import mortise.arch.x86_64::*;
u64 keep_after_clobber(u64 x) {
    u64 keep = x + 100;
    u64 r = asm("mov ecx, 77; mov edx, 5; mov r8d, 6; mov r9d, 7; mov eax, 1; ret");
    if (r != 1) { return 0; }
    return keep + x;
}
s32 main() {
    if (asm("mov eax, 42; ret") != 42) return 1;
    if (asm("mov eax, edi; add eax, esi; ret", 2, 3) != 5) return 2;
    if (asm("mov eax, edi; ret", 11) != 11) return 3;
    if (asm("mov eax, esi; ret", 0, 22) != 22) return 4;
    if (asm("mov eax, edx; ret", 0, 0, 33) != 33) return 5;
    if (asm("mov eax, ecx; ret", 0, 0, 0, 44) != 44) return 6;
    if (asm("mov eax, r8d; ret", 0, 0, 0, 0, 55) != 55) return 7;
    if (asm("mov eax, r9d; ret", 0, 0, 0, 0, 0, 66) != 66) return 8;
    u64 out = 0;
    asmVoid("mov [rdi], rsi; ret", (u64)&out, 123);
    if (out != 123) return 9;
    if (keep_after_clobber(20) != 140) return 10;
    if (asm("mov eax, 41 # comment\n add eax, 1; ret") != 42) return 11;
    u64 i = 0;
    while (i < 3) {
        if (asm("mov eax, 1; ret") != 1) return 12;
        i = i + 1;
    }
    return 42;
}
'''
    elf_run("运行期：单参/多参/asmVoid/clobber/注释与循环（--elf）", runtime_src, 42, "runtime_elf")
    emit_run("运行期：同上（--emit + GNU as）", runtime_src, 42, "runtime_emit",
             ["--stdlib", STDLIB])

    # ---------------- --obj 路径（内置汇编器）+ prologue 检查 ----------------
    obj_src = 'package t;\nimport mortise.arch.x86_64::*;\ns32 main() { return (s32)asm("mov eax, 42; ret"); }\n'
    op = os.path.join(tmp, "objapp.mortise")
    write(op, obj_src)
    obj_o = os.path.join(tmp, "objapp.o")
    p = run([BIN, "--obj", "--stdlib", STDLIB, op, "-o", obj_o])
    report(p.returncode == 0, "--obj 可执行单元含 asm 调用", (p.stdout + p.stderr).strip()[:200])
    if p.returncode == 0:
        obj_elf = os.path.join(tmp, "objapp.elf")
        l = run(["ld", "-e", "_start", "-o", obj_elf, obj_o])
        rr = subprocess.run([obj_elf], capture_output=True) if l.returncode == 0 else None
        report(l.returncode == 0 and rr is not None and rr.returncode == 42,
               "--obj 产物 ld 后运行 exit 42", (l.stderr.strip()[:200]))
        # 内置汇编器的 --obj 符号表不带本地符号：prologue 检查走 --emit 交 GNU as 的对象
        po = run([BIN, "--emit", "--stdlib", STDLIB, op])
        gs = os.path.join(tmp, "objapp.s")
        g_obj = os.path.join(tmp, "objapp_gcc.o")
        write(gs, po.stdout)
        gc = run(["gcc", "-c", gs, "-o", g_obj])
        dis = run(["objdump", "-d", "-M", "intel", g_obj]).stdout if gc.returncode == 0 else ""
        ins = func_insns(dis, "__asm_builtin$0")
        report(gc.returncode == 0 and ins == ["mov    eax,0x2a", "ret"],
               "对象文件合成段无 prologue/尾声（仅原文指令）", str(ins))

    # ---------------- --emit 合成段原文、opt/ICF 保护 ----------------
    dup_src = ('package t;\nimport mortise.arch.x86_64::*;\n'
               'u64 a() { return asm("mov eax, 7; ret"); }\n'
               'u64 b() { return asm("mov eax, 7; ret"); }\n'
               's32 main() { return (s32)(a() + b() - 14 + 42); }\n')
    dup_p = os.path.join(tmp, "dup.mortise")
    write(dup_p, dup_src)
    pe = run([BIN, "--emit", "--stdlib", STDLIB, dup_p])
    emit = pe.stdout
    labels = re.findall(r"(?m)^(__asm_builtin\$\d+):$", emit)
    report(pe.returncode == 0 and len(set(labels)) == 2,
           "每个调用点一个唯一合成符号（ICF 不合并）", str(labels))
    report(emit.count("mov eax, 7; ret") == 2,
           "同形 asm 调用点各保留一份原文", str(emit.count("mov eax, 7; ret")))
    report(emit.count("# MORTISE_ASM_BEGIN") == 2 and emit.count("# MORTISE_ASM_END") == 2,
           "合成段两侧有 ASM 保护标记", "")
    peo = run([BIN, "--emit", "--no-opt", "--stdlib", STDLIB, dup_p])
    report(peo.returncode == 0 and peo.stdout.count("mov eax, 7; ret") == 2,
           "--no-opt 与默认优化下原文份数一致", "")
    elf_run("重复调用点运行期 exit 42", dup_src, 42, "dup_elf")
    elf = os.path.join(tmp, "dup_elf.elf")
    if os.path.exists(elf):
        d = run(["objdump", "-d", "-M", "intel", elf]).stdout
        addrs = {}
        for l in d.splitlines():
            m = re.match(r"^([0-9a-f]+) <(__asm_builtin\$\d+)>:", l)
            if m:
                addrs[m.group(2)] = int(m.group(1), 16)
        report(len(addrs) == 2 and len(set(addrs.values())) == 2,
               "ICF 后合成符号地址互异", str(addrs))

    # ---------------- --gc ----------------
    gc_src = ('package t;\nimport mortise.arch.x86_64::*;\n'
              'u64 live() { return asm("mov eax, 1; ret"); }\n'
              'u64 dead() { return asm("mov eax, 2; ret"); }\n'
              's32 main() { return (s32)live(); }\n')
    gc_p = os.path.join(tmp, "gc.mortise")
    write(gc_p, gc_src)
    pg = run([BIN, "--emit", "--gc", "--stdlib", STDLIB, gc_p])
    report(pg.returncode == 0 and "mov eax, 1; ret" in pg.stdout and
           "mov eax, 2; ret" not in pg.stdout and "dead" not in pg.stdout,
           "--gc 裁剪不可达调用点及其合成段", "")
    elf_run("--gc 产物运行 exit 1", gc_src, 1, "gc_elf", flags=["--gc"])

    # ---------------- --freestanding ----------------
    fs_good = ('package demo.free;\nlibrary namespace kernel;\n'
               'import mortise.arch.x86_64::*;\n'
               'public export u64 seven() { return asm("# __alloc in comment\\n mov eax, 7; ret"); }\n')
    fs_good_p = os.path.join(tmp, "fs_good.mortise")
    write(fs_good_p, fs_good)
    fs_good_o = os.path.join(tmp, "fs_good.o")
    pf = run([BIN, "--obj", "--freestanding", X86_SRC, fs_good_p, "-o", fs_good_o])
    report(pf.returncode == 0, "--freestanding 纯 asm 库单元无运行时引用（注释里的符号不计）",
           (pf.stdout + pf.stderr).strip()[:300])
    if pf.returncode == 0 and os.path.exists(fs_good_o):
        u = run(["nm", "-u", fs_good_o]).stdout.strip()
        report(u == "", "--freestanding 产物无未定义符号", u[:200])
    fs_bad = ('package demo.free;\nlibrary namespace kernel;\n'
              'import mortise.arch.x86_64::*;\n'
              'public export u64 bad() { return asm("call __alloc; ret"); }\n')
    fs_bad_p = os.path.join(tmp, "fs_bad.mortise")
    write(fs_bad_p, fs_bad)
    fb_o = os.path.join(tmp, "fs_bad.o")
    pb = run([BIN, "--obj", "--freestanding", X86_SRC, fs_bad_p, "-o", fb_o])
    text = pb.stdout + pb.stderr
    report(pb.returncode == 2 and "--freestanding: unit references runtime symbols:" in text and
           "__alloc" in text and not os.path.exists(fb_o),
           "--freestanding 扫描 asm 原文里的运行时符号并拒绝", text.strip()[:300])

    # ---------------- --lib 消费侧：asmfn 元数据 ----------------
    lib_o = os.path.join(tmp, "x86_64.o")
    pl = run([BIN, "--obj", X86_SRC, "-o", lib_o])
    report(pl.returncode == 0, "mortise.arch.x86_64 单独编译为库对象",
           (pl.stdout + pl.stderr).strip()[:200])
    meta = run(["readelf", "-p", ".mortise", lib_o]).stdout if os.path.exists(lib_o) else ""
    report("path mortise.arch.x86_64" in meta and
           "asmfn asm$Achar public mortise.arch x86_64 asm u64 1" in meta and
           "asmfn asmVoid$Achar$u64$u64$u64$u64$u64$u64 public mortise.arch x86_64 asmVoid void 7" in meta,
           "库元数据以 asmfn 行记录 14 个内建声明", meta[:300])
    report("dep runtime" not in meta and "ext fn" not in meta and "fn asm " not in meta,
           "内建声明不进 fn/ext/dep runtime", meta[:300])
    lib_src = r'''package app;
import mortise.arch.x86_64::*;
s32 main() {
    u64 out = 0;
    if (asm("mov eax, edi; add eax, esi; ret", 2, 3) != 5) return 1;
    if (asm("mov eax, r9d; ret", 0, 0, 0, 0, 0, 66) != 66) return 2;
    asmVoid("mov [rdi], rsi; ret", (u64)&out, 9);
    if (out != 9) return 3;
    return 42;
}
'''
    lib_app = os.path.join(tmp, "lib_app.mortise")
    write(lib_app, lib_src)
    pc = run([BIN, "--check", "--lib", lib_o, lib_app])
    report(pc.returncode == 0 and "semantic check passed" in (pc.stdout + pc.stderr),
           "--check --lib 解析 asmfn 重载", (pc.stdout + pc.stderr).strip()[:200])
    app_o = os.path.join(tmp, "lib_app.o")
    po = run([BIN, "--obj", "--lib", lib_o, lib_app, "-o", app_o])
    ok = po.returncode == 0
    if ok:
        app_elf = os.path.join(tmp, "lib_app.elf")
        l = run(["ld", "-e", "_start", "-o", app_elf, app_o])
        rr = subprocess.run([app_elf], capture_output=True) if l.returncode == 0 else None
        ok = l.returncode == 0 and rr is not None and rr.returncode == 42
    report(ok, "--obj --lib 链接运行 exit 42", (po.stdout + po.stderr).strip()[:200])
    emit_run("--emit --lib 消费侧（GNU as）exit 42", lib_src, 42, "lib_emit",
             ["--lib", lib_o])
    lib_so = os.path.join(tmp, "x86_64.so")
    ps = run([BIN, "--shared", X86_SRC, "-o", lib_so])
    report(ps.returncode == 0, "--shared 构建 mortise.arch.x86_64 库对象",
           (ps.stdout + ps.stderr).strip()[:200])
    if ps.returncode == 0:
        meta_so = run(["readelf", "-p", ".mortise", lib_so]).stdout
        report("asmfn asm$Achar " in meta_so and "dep runtime" not in meta_so,
               "--shared 元数据同样用 asmfn 行", meta_so[:200])
        pcs = run([BIN, "--check", "--lib", lib_so, lib_app])
        report(pcs.returncode == 0 and "semantic check passed" in (pcs.stdout + pcs.stderr),
               "--check --lib 接受 .so 里的 asmfn", (pcs.stdout + pcs.stderr).strip()[:200])

    # ---------------- 未写 ret：编译器不追加 ----------------
    noret = 'package t;\nimport mortise.arch.x86_64::*;\ns32 main() { return (s32)asm("mov eax, 42"); }\n'
    noret_p = os.path.join(tmp, "noret.mortise")
    write(noret_p, noret)
    pn = run([BIN, "--emit", "--stdlib", STDLIB, noret_p])
    m = re.search(r"# MORTISE_ASM_BEGIN\n(.*?)# MORTISE_ASM_END", pn.stdout, re.S)
    body = m.group(1) if m else ""
    report(pn.returncode == 0 and body == "mov eax, 42\n",
           "未写 ret：合成段只含原文，编译器不追加 ret", repr(body))
    check_ok("未写 ret：--check 通过", noret, "noret_check")

    # ---------------- 诊断 ----------------
    check_err("非字面量 code",
              'package t;\nimport mortise.arch.x86_64::*;\ns32 main() { char[] c = "ret"; return (s32)asm(c); }\n',
              "asm: code must be a string literal", "bad_nonlit")
    check_err("非字面量 code（asmVoid）",
              'package t;\nimport mortise.arch.x86_64::*;\ns32 main() { char[] c = "ret"; asmVoid(c); return 0; }\n',
              "asmVoid: code must be a string literal", "bad_nonlit_v")
    check_err("参数超过 6 个",
              'package t;\nimport mortise.arch.x86_64::*;\ns32 main() { return (s32)asm("ret", 1, 2, 3, 4, 5, 6, 7); }\n',
              "at most 6 u64 arguments after the code literal", "bad_toomany")
    check_err("参数类型不符（f64）",
              'package t;\nimport mortise.arch.x86_64::*;\ns32 main() { return (s32)asm("ret", 1.5); }\n',
              "argument type mismatch: expected 'u64', got 'f64'", "bad_f64")
    check_err("参数类型不符（指针未转换）",
              'package t;\nimport mortise.arch.x86_64::*;\ns32 main() { u64 out = 0; asmVoid("ret", &out); return 0; }\n',
              "argument type mismatch: expected 'u64', got 'u64*'", "bad_ptr")
    check_err("0 个参数",
              'package t;\nimport mortise.arch.x86_64::*;\ns32 main() { return (s32)asm(); }\n',
              "asm expects at least 1 argument", "bad_noargs")
    check_err("未 import 时不可用",
              'package t;\ns32 main() { return (s32)asm("ret"); }\n',
              "undefined function 'asm'", "bad_noimport")

    if bad:
        print("FAIL(asm-builtin): %d 项失败" % bad)
        shutil.rmtree(tmp, ignore_errors=True)
        return 1
    print("PASS(asm-builtin): 全部断言通过")
    shutil.rmtree(tmp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
