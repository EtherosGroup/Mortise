#!/usr/bin/env python3
"""x86_64 IDT / GDT / TSS 布局与纯函数助手回归（mortise.arch.x86_64）

覆盖：
  - 尺寸 / 偏移 / 门类型属性 / GDT access / flags 常量与 archLayoutCheck()
  - setIdtGate 16 字节（handler 拆分、selector、IST、type_attr、reserved 清零、小端）
  - setIdtr / setGdtr 10 字节（limit u16 @0、base u64 @2）
  - setGdtEntry 8 字节（base / limit 位域、access、flags 高 4 位）
  - setTssDescriptor 16 字节（64 位 base 高 32 位 @8、保留 @12..15 清零）
  - TSS64 104 字节：zeroTss / setTssRsp0..2 / setTssRsp / setTssIst 1..7 / setTssIoMapBase
  - 空指针与越界 IST / RSP 索引：返回 false 且不写缓冲区
  - --elf 与 --emit + gcc 两条运行路径
  - --obj --freestanding：nm -u 为空；库单元与导出应用单元
  - --gc：被引用的助手保留，不可达助手裁掉
"""
import os
import re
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


CONST_SRC = r'''package t;
import mortise.arch.x86_64::*;
s32 main() {
    if (IDT_ENTRIES() != 256) return 1;
    if (IDT_GATE_SIZE() != 16) return 2;
    if (IDT_SIZE() != 4096) return 3;
    if (IDTR_SIZE() != 10) return 4;
    if (GDTR_SIZE() != 10) return 5;
    if (GDT_ENTRY_SIZE() != 8) return 6;
    if (TSS_DESC_SIZE() != 16) return 7;
    if (TSS64_SIZE() != 104) return 8;
    if (IDT_OFFSET_LOW() != 0 || IDT_SELECTOR() != 2 || IDT_IST() != 4 ||
        IDT_TYPE_ATTR() != 5 || IDT_OFFSET_MID() != 6 || IDT_OFFSET_HIGH() != 8 ||
        IDT_RESERVED() != 12) return 9;
    if (IDTR_LIMIT() != 0 || IDTR_BASE() != 2 ||
        GDTR_LIMIT() != 0 || GDTR_BASE() != 2) return 10;
    if (GDT_LIMIT_LOW() != 0 || GDT_BASE_LOW() != 2 || GDT_BASE_MID() != 4 ||
        GDT_ACCESS() != 5 || GDT_FLAGS() != 6 || GDT_BASE_HIGH() != 7) return 11;
    if (TSS64_RESERVED0() != 0 || TSS64_RSP0() != 4 || TSS64_RSP1() != 12 ||
        TSS64_RSP2() != 20 || TSS64_RESERVED1() != 28) return 12;
    if (TSS64_IST1() != 36 || TSS64_IST2() != 44 || TSS64_IST3() != 52 ||
        TSS64_IST4() != 60 || TSS64_IST5() != 68 || TSS64_IST6() != 76 ||
        TSS64_IST7() != 84) return 13;
    if (TSS64_RESERVED2() != 92 || TSS64_RESERVED3() != 100 ||
        TSS64_IOMAP_BASE() != 102) return 14;
    if (TSS64_RSP_OFFSET(0) != 4 || TSS64_RSP_OFFSET(1) != 12 ||
        TSS64_RSP_OFFSET(2) != 20 || TSS64_RSP_OFFSET(3) != -1 ||
        TSS64_RSP_OFFSET(-1) != -1) return 15;
    if (TSS64_IST_OFFSET(1) != 36 || TSS64_IST_OFFSET(4) != 60 ||
        TSS64_IST_OFFSET(7) != 84 || TSS64_IST_OFFSET(0) != -1 ||
        TSS64_IST_OFFSET(8) != -1) return 16;
    if (IDT_TYPE_INTERRUPT() != 0x8E || IDT_TYPE_TRAP() != 0x8F ||
        IDT_TYPE_INTERRUPT_DPL(0) != 0x8E || IDT_TYPE_INTERRUPT_DPL(3) != 0xEE ||
        IDT_TYPE_TRAP_DPL(3) != 0xEF) return 17;
    if (GDT_ACCESS_PRESENT() != 0x80 || GDT_ACCESS_DPL(3) != 0x60 ||
        GDT_ACCESS_DATA() != 0x92 || GDT_ACCESS_CODE() != 0x9A ||
        GDT_ACCESS_USER_DATA() != 0xF2 || GDT_ACCESS_USER_CODE() != 0xFA ||
        GDT_ACCESS_TSS() != 0x89 || GDT_ACCESS_TSS_BUSY() != 0x8B) return 18;
    if (GDT_FLAG_GRANULARITY() != 0x80 || GDT_FLAG_DB() != 0x40 ||
        GDT_FLAG_LONG() != 0x20 || GDT_FLAG_AVL() != 0x10) return 19;
    if (archLayoutCheck() != 0) return 20;
    return 0;
}
'''

IDT_SRC = r'''package t;
import mortise.arch.x86_64::*;
s32 main() {
    u8[16] e;
    s32 i = 0;
    while (i < 16) { e[i] = 0xAA; i = i + 1; }
    if (!setIdtGate(&e[0], 0x1122334455667788, 0x1234, 3, IDT_TYPE_INTERRUPT())) return 1;
    if (e[0] != 0x88 || e[1] != 0x77) return 2;
    if (e[2] != 0x34 || e[3] != 0x12) return 3;
    if (e[4] != 3) return 4;
    if (e[5] != 0x8E) return 5;
    if (e[6] != 0x66 || e[7] != 0x55) return 6;
    if (e[8] != 0x44 || e[9] != 0x33 || e[10] != 0x22 || e[11] != 0x11) return 7;
    if (e[12] != 0 || e[13] != 0 || e[14] != 0 || e[15] != 0) return 8;
    if (setIdtGate(&e[0], 0, 0, 8, 0x8E)) return 9;
    if (e[0] != 0x88 || e[1] != 0x77 || e[2] != 0x34 || e[3] != 0x12) return 10;
    if (!setIdtGate(&e[0], 0, 0, 0, 0x8E)) return 11;
    if (e[0] != 0 || e[1] != 0 || e[2] != 0 || e[3] != 0 || e[4] != 0) return 12;
    u8[12] d;
    i = 0;
    while (i < 12) { d[i] = 0xAA; i = i + 1; }
    if (!setIdtr(&d[0], 0x1122334455667788, 0xABCD)) return 13;
    if (d[0] != 0xCD || d[1] != 0xAB) return 14;
    if (d[2] != 0x88 || d[3] != 0x77 || d[4] != 0x66 || d[5] != 0x55) return 15;
    if (d[6] != 0x44 || d[7] != 0x33 || d[8] != 0x22 || d[9] != 0x11) return 16;
    if (d[10] != 0xAA || d[11] != 0xAA) return 17;
    if (!setGdtr(&d[0], 0x0F1E2D3C4B5A6978, 0x1234)) return 18;
    if (d[0] != 0x34 || d[1] != 0x12) return 19;
    if (d[2] != 0x78 || d[3] != 0x69 || d[4] != 0x5A || d[5] != 0x4B) return 20;
    if (d[6] != 0x3C || d[7] != 0x2D || d[8] != 0x1E || d[9] != 0x0F) return 21;
    if (d[10] != 0xAA || d[11] != 0xAA) return 22;
    return 0;
}
'''

GDT_SRC = r'''package t;
import mortise.arch.x86_64::*;
s32 main() {
    u8[8] g;
    s32 i = 0;
    while (i < 8) { g[i] = 0xAA; i = i + 1; }
    if (!setGdtEntry(&g[0], 0x87654321, 0xABCDE, GDT_ACCESS_CODE(),
                     GDT_FLAG_GRANULARITY() | GDT_FLAG_LONG())) return 1;
    if (g[0] != 0xDE || g[1] != 0xBC) return 2;
    if (g[2] != 0x21 || g[3] != 0x43) return 3;
    if (g[4] != 0x65) return 4;
    if (g[5] != 0x9A) return 5;
    if (g[6] != 0xAA) return 6;
    if (g[7] != 0x87) return 7;
    u8[16] t;
    i = 0;
    while (i < 16) { t[i] = 0xAA; i = i + 1; }
    if (!setTssDescriptor(&t[0], 0x1122334455667788, 0xABCDE, GDT_ACCESS_TSS(),
                          GDT_FLAG_GRANULARITY())) return 8;
    if (t[0] != 0xDE || t[1] != 0xBC) return 9;
    if (t[2] != 0x88 || t[3] != 0x77) return 10;
    if (t[4] != 0x66) return 11;
    if (t[5] != 0x89) return 12;
    if (t[6] != 0x8A) return 13;
    if (t[7] != 0x55) return 14;
    if (t[8] != 0x44 || t[9] != 0x33 || t[10] != 0x22 || t[11] != 0x11) return 15;
    if (t[12] != 0 || t[13] != 0 || t[14] != 0 || t[15] != 0) return 16;
    if (!setTssDescriptor(&t[0], 0xFFFFFFFF00000000, 0xFFFFF, GDT_ACCESS_TSS_BUSY(), 0)) return 17;
    if (t[0] != 0xFF || t[1] != 0xFF || t[2] != 0 || t[3] != 0 || t[4] != 0) return 18;
    if (t[5] != 0x8B || t[6] != 0x0F || t[7] != 0) return 19;
    if (t[8] != 0xFF || t[9] != 0xFF || t[10] != 0xFF || t[11] != 0xFF) return 20;
    return 0;
}
'''

TSS_SRC = r'''package t;
import mortise.arch.x86_64::*;
s32 main() {
    u8[112] t;
    s32 i = 0;
    while (i < 112) { t[i] = 0xAA; i = i + 1; }
    if (!zeroTss(&t[0])) return 1;
    i = 0;
    while (i < 104) { if (t[i] != 0) return 2; i = i + 1; }
    i = 104;
    while (i < 112) { if (t[i] != 0xAA) return 3; i = i + 1; }
    if (!setTssRsp0(&t[0], 0x1122334455667788)) return 4;
    if (t[4] != 0x88 || t[5] != 0x77 || t[6] != 0x66 || t[7] != 0x55) return 5;
    if (t[8] != 0x44 || t[9] != 0x33 || t[10] != 0x22 || t[11] != 0x11) return 6;
    if (!setTssRsp1(&t[0], 0x1000)) return 7;
    if (t[12] != 0x00 || t[13] != 0x10) return 8;
    if (!setTssRsp2(&t[0], 0x2000)) return 9;
    if (t[20] != 0x00 || t[21] != 0x20) return 10;
    if (!setTssRsp(&t[0], 1, 0x3000)) return 11;
    if (t[12] != 0x00 || t[13] != 0x30) return 12;
    if (setTssRsp(&t[0], 3, 0x4000)) return 13;
    if (setTssRsp(&t[0], -1, 0x4000)) return 14;
    if (t[12] != 0x00 || t[13] != 0x30) return 15;
    i = 1;
    while (i <= 7) {
        u64 v = (u64)i * 0x0101010101010101;
        if (!setTssIst(&t[0], i, v)) return 16;
        s32 off = 36 + (i - 1) * 8;
        if (t[off] != (u8)i || t[off + 7] != (u8)i) return 17;
        i = i + 1;
    }
    if (setTssIst(&t[0], 0, 0x5000)) return 18;
    if (setTssIst(&t[0], 8, 0x5000)) return 19;
    if (t[36] != 1 || t[84] != 7) return 20;
    if (!setTssIoMapBase(&t[0], 0x1234)) return 21;
    if (t[102] != 0x34 || t[103] != 0x12) return 22;
    if (!setTssIoMapBase(&t[0], 0xABCD)) return 23;
    if (t[102] != 0xCD || t[103] != 0xAB) return 24;
    return 0;
}
'''

INVALID_SRC = r'''package t;
import mortise.arch.x86_64::*;
s32 main() {
    if (setIdtGate(null, 1, 2, 0, 0x8E)) return 1;
    if (setIdtGate(null, 1, 2, 8, 0x8E)) return 2;
    if (setIdtr(null, 0, 0)) return 3;
    if (setGdtr(null, 0, 0)) return 4;
    if (setGdtEntry(null, 0, 0, 0, 0)) return 5;
    if (setTssDescriptor(null, 0, 0, 0, 0)) return 6;
    if (zeroTss(null)) return 7;
    if (setTssRsp0(null, 0)) return 8;
    if (setTssRsp1(null, 0)) return 9;
    if (setTssRsp2(null, 0)) return 10;
    if (setTssRsp(null, 0, 0)) return 11;
    if (setTssIst(null, 1, 0)) return 12;
    if (setTssIoMapBase(null, 0)) return 13;
    if (TSS64_RSP_OFFSET(-1) != -1 || TSS64_RSP_OFFSET(3) != -1) return 14;
    if (TSS64_IST_OFFSET(0) != -1 || TSS64_IST_OFFSET(8) != -1) return 15;
    return 0;
}
'''

GC_SRC = r'''package t;
import mortise.arch.x86_64::*;
s32 main() {
    u8[16] e;
    if (!setIdtGate(&e[0], 0x123456, 0x08, 0, 0x8E)) return 1;
    u8[10] d;
    if (!setGdtr(&d[0], 0x1000, 23)) return 2;
    return 0;
}
'''

FREE_SRC = r'''package t;
import mortise.arch.x86_64::*;
public export u64 build_gate(u8* out) {
    if (!setIdtGate(out, 0x1122334455667788, 0x08, 0, IDT_TYPE_INTERRUPT())) return 1;
    return 0;
}
'''


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-archdefs-")
    apps = os.path.join(tmp, "apps")
    out = os.path.join(tmp, "out")
    libs = os.path.join(tmp, "libs")
    for d in (apps, out, libs):
        os.makedirs(d)
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(arch-defs): " + label)
        else:
            bad += 1
            print("FAIL(arch-defs): " + label + (("：" + detail) if detail else ""))

    def app(tag, src):
        path = os.path.join(apps, tag + ".mortise")
        write(path, src)
        return path

    def elf_run(label, src, tag, flags=None):
        path = app(tag, src)
        elf = os.path.join(out, tag + ".elf")
        p = run([BIN, "--elf", "--stdlib", STDLIB] + (flags or []) + [path, "-o", elf])
        if p.returncode != 0:
            report(False, label + "（--elf 编译）", (p.stdout + p.stderr).strip()[:300])
            return
        os.chmod(elf, 0o755)
        rr = subprocess.run([elf], capture_output=True)
        report(rr.returncode == 0, label, ("got exit %d" % rr.returncode))

    def emit_run(label, src, tag, flags=None):
        path = app(tag, src)
        p = run([BIN, "--emit", "--stdlib", STDLIB] + (flags or []) + [path])
        if p.returncode != 0:
            report(False, label + "（--emit）", (p.stdout + p.stderr).strip()[:300])
            return
        s_path = os.path.join(out, tag + ".s")
        s_text = re.sub(r"(?m)^    hlt$",
                        "    mov edi, eax\n    mov eax, 60\n    syscall",
                        p.stdout, count=1)
        write(s_path, s_text)
        o_path = os.path.join(out, tag + ".o")
        c = run(["gcc", "-c", s_path, "-o", o_path])
        if c.returncode != 0:
            report(False, label + "（gcc）", c.stderr.strip()[:300])
            return
        elf = os.path.join(out, tag + "_gcc.elf")
        l = run(["ld", "-e", "_start", "-o", elf, o_path])
        if l.returncode != 0:
            report(False, label + "（ld）", l.stderr.strip()[:300])
            return
        os.chmod(elf, 0o755)
        rr = subprocess.run([elf], capture_output=True)
        report(rr.returncode == 0, label, ("got exit %d" % rr.returncode))

    elf_run("尺寸 / 偏移 / 类型属性 / GDT access / flags 常量与 archLayoutCheck", CONST_SRC, "const")
    emit_run("常量自检（--emit + gcc 路径）", CONST_SRC, "const_emit")
    elf_run("setIdtGate：handler 拆分、selector、IST、type_attr、reserved（16 字节）", IDT_SRC, "idt")
    elf_run("setIdtr / setGdtr：limit u16 @0、base u64 @2（10 字节）", IDT_SRC, "idtr")
    elf_run("setGdtEntry / setTssDescriptor：8 字节条目与 16 字节 64 位基址描述符", GDT_SRC, "gdt")
    elf_run("TSS64：zeroTss 104 字节、RSP0..2、IST1..7、I/O map base", TSS_SRC, "tss")
    elf_run("空指针与越界 IST / RSP 索引：返回 false 且不写缓冲区", INVALID_SRC, "invalid")

    # ---- --obj --freestanding：库单元 nm -u 为空 ----
    lib_o = os.path.join(libs, "x86_64.o")
    p = run([BIN, "--obj", "--freestanding", X86_SRC, "-o", lib_o])
    if p.returncode == 0:
        nm = run(["nm", "-u", lib_o])
        report(nm.returncode == 0 and nm.stdout.strip() == "",
               "--obj --freestanding 库单元 nm -u 为空",
               (p.stdout + p.stderr + nm.stdout + nm.stderr).strip()[:300])
    else:
        report(False, "--obj --freestanding 库单元编译", (p.stdout + p.stderr).strip()[:300])

    # ---- --obj --freestanding：导出应用单元（无 main）不引用运行时 ----
    free_path = app("free", FREE_SRC)
    free_o = os.path.join(libs, "free.o")
    p = run([BIN, "--obj", "--freestanding", X86_SRC, free_path, "-o", free_o])
    if p.returncode == 0:
        nm = run(["nm", "-u", free_o])
        report(nm.returncode == 0 and nm.stdout.strip() == "",
               "--obj --freestanding 导出应用单元 nm -u 为空（使用助手）",
               (p.stdout + p.stderr + nm.stdout + nm.stderr).strip()[:300])
    else:
        report(False, "--obj --freestanding 导出应用单元编译", (p.stdout + p.stderr).strip()[:300])

    # ---- --gc：被引用的助手保留，不可达助手裁掉 ----
    gc_path = app("gc", GC_SRC)
    pg = run([BIN, "--emit", "--gc", "--stdlib", STDLIB, gc_path])
    if pg.returncode != 0:
        report(False, "--gc 编译", (pg.stdout + pg.stderr).strip()[:300])
    else:
        text = pg.stdout
        live = ["mortise$arch$x86_64$setIdtGate:",
                "mortise$arch$x86_64$setGdtr:",
                "mortise$arch$x86_64$IDT_OFFSET_LOW:"]
        dead = ["mortise$arch$x86_64$setTssDescriptor:",
                "mortise$arch$x86_64$zeroTss:",
                "mortise$arch$x86_64$setTssRsp0:",
                "mortise$arch$x86_64$archLayoutCheck:",
                "mortise$arch$x86_64$TSS64_SIZE:"]
        miss = [s for s in live if s not in text]
        left = [s for s in dead if s in text]
        report(not miss and not left,
               "--gc：被引用的助手保留、不可达助手裁掉",
               "缺失=%s 残留=%s" % (miss, left))
        gc_elf = os.path.join(out, "gc_elf.elf")
        pe = run([BIN, "--elf", "--gc", "--stdlib", STDLIB, gc_path, "-o", gc_elf])
        ok = False
        if pe.returncode == 0:
            os.chmod(gc_elf, 0o755)
            rr = subprocess.run([gc_elf], capture_output=True)
            ok = rr.returncode == 0
        report(ok, "--gc 产物运行（--elf）", (pe.stdout + pe.stderr).strip()[:300])

    if bad:
        print("FAIL(arch-defs): %d 项失败" % bad)
        return 1
    print("PASS(arch-defs): 全部断言通过")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
