#!/usr/bin/env python3
"""freestanding 回归：模式约束、main 诊断、运行时引用检查与库单元产物

覆盖：
  - --freestanding 只允许与 --obj / --emit 组合；--elf/--shared/--check/裸开关退出码 2
  - 纯导出单元 --obj --freestanding：nm -u 为空、无 _start、.mortise 元数据与库单元一致
  - --emit --freestanding：库单元汇编（无 _start、含 .mortise、无运行时引用）
  - new/拥有型局部、try/catch：退出码 2、stderr 列出运行时符号、不写输出文件
  - main：退出码 2、提示 export 与链接器 -e
"""
import os
import re
import shutil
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


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-free-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(freestanding): " + label)
        else:
            bad += 1
            print("FAIL(freestanding): " + label + (("：" + detail) if detail else ""))

    pure_src = os.path.join(tmp, "pure.mortise")
    write(pure_src, "package demo.free;\n"
                    "namespace kernel;\n"
                    "public export s32 add(s32 a, s32 b) { return a + b; }\n")
    heap_src = os.path.join(tmp, "heap.mortise")
    write(heap_src, "package demo.freeheap;\n"
                    "namespace kernel;\n"
                    "class Box {\n"
                    "    public s32 v;\n"
                    "    public Box(s32 x) { this.v = x; }\n"
                    "    ~Box() { }\n"
                    "}\n"
                    "public export s32 owns(s32 x) {\n"
                    "    Box b = new Box(x);\n"
                    "    return b.v + 1;\n"
                    "}\n")
    try_src = os.path.join(tmp, "try.mortise")
    write(try_src, "package demo.freetry;\n"
                   "namespace kernel;\n"
                   "public export s32 guard(s32 x) {\n"
                   "    try { if (x < 0) { throw x; } } catch (s32 e) { return e; }\n"
                   "    return x + 1;\n"
                   "}\n")
    main_src = os.path.join(tmp, "main.mortise")
    write(main_src, "package demo.freemain;\n"
                    "s32 main() { return 0; }\n")

    # 纯导出单元：--obj --freestanding 与库单元同产物、无未定义符号
    pure_o = os.path.join(tmp, "pure.o")
    p = run([BIN, "--obj", "--freestanding", pure_src, "-o", pure_o])
    report(p.returncode == 0, "纯导出单元 --obj --freestanding 成功", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        undef = run(["nm", "-u", pure_o]).stdout.strip()
        report(undef == "", "纯导出单元 nm -u 为空", undef)
        syms = run(["nm", pure_o]).stdout
        report("_start" not in syms and re.search(r"(?m)^[0-9a-f]+ [Tt] add$", syms) is not None,
               "纯导出单元不发射 _start 且导出 add", syms.strip())
        meta = run(["readelf", "-p", ".mortise", pure_o]).stdout
        report("path demo.free.kernel" in meta and "fn add public demo.free kernel add s32 2" in meta
               and "dep runtime" not in meta,
               "纯导出单元 .mortise 记录 path/fn 且无 dep runtime", meta[:300])
        plain_o = os.path.join(tmp, "plain.o")
        p2 = run([BIN, "--obj", pure_src, "-o", plain_o])
        plain_meta = run(["readelf", "-p", ".mortise", plain_o]).stdout
        report(p2.returncode == 0 and meta == plain_meta,
               "freestanding 与库单元的 .mortise 元数据一致", (p2.stdout + p2.stderr).strip())

    # --emit --freestanding：库单元汇编形态
    p = run([BIN, "--emit", "--freestanding", pure_src])
    asm = p.stdout
    report(p.returncode == 0 and re.search(r"(?m)^\.global _start$", asm) is None,
           "--emit --freestanding 不发射 _start", (p.stdout + p.stderr).strip()[:200])
    report(p.returncode == 0 and ".section .mortise" in asm and ".global add" in asm,
           "--emit --freestanding 发射 .mortise 与导出符号", asm[:200])

    # 模式约束：仅 --obj / --emit
    mode_cases = [
        ("--elf", [BIN, "--elf", "--freestanding", pure_src, "-o", os.path.join(tmp, "x.elf")]),
        ("--shared", [BIN, "--shared", "--freestanding", pure_src, "-o", os.path.join(tmp, "x.lib")]),
        ("--check", [BIN, "--check", "--freestanding", pure_src]),
        ("--parse", [BIN, "--parse", "--freestanding", pure_src]),
        ("裸开关", [BIN, "--freestanding", pure_src]),
    ]
    for name, args in mode_cases:
        p = run(args)
        text = (p.stdout + p.stderr).strip()
        report(p.returncode == 2 and "error: --freestanding is only valid with --obj or --emit" in text,
               "模式约束：" + name + " 退出码 2", text)
    report(not os.path.exists(os.path.join(tmp, "x.elf")) and
           not os.path.exists(os.path.join(tmp, "x.lib")),
           "模式错误不写输出文件")

    # 运行时引用：堆 / 拥有型局部
    heap_o = os.path.join(tmp, "heap.o")
    p = run([BIN, "--obj", "--freestanding", heap_src, "-o", heap_o])
    text = (p.stdout + p.stderr).strip()
    report(p.returncode == 2 and "error: --freestanding: unit references runtime symbols:" in text and
           all(s in text for s in ("__alloc", "__free", "__cleanup_top", "__oom")),
           "new/拥有型局部：退出码 2 并列出运行时符号", text)
    report(not os.path.exists(heap_o), "new/拥有型局部：不生成输出文件")

    # 运行时引用：try/catch
    try_o = os.path.join(tmp, "try.o")
    p = run([BIN, "--obj", "--freestanding", try_src, "-o", try_o])
    text = (p.stdout + p.stderr).strip()
    report(p.returncode == 2 and "error: --freestanding: unit references runtime symbols:" in text and
           all(s in text for s in ("__cleanup_top", "__throw_clean", "__exc_top")),
           "try/catch：退出码 2 并列出运行时符号", text)
    report(not os.path.exists(try_o), "try/catch：不生成输出文件")

    # 既有输出文件不被截断
    keep_o = os.path.join(tmp, "keep.o")
    write(keep_o, "sentinel")
    p = run([BIN, "--obj", "--freestanding", heap_src, "-o", keep_o])
    with open(keep_o, encoding="utf-8") as fh:
        kept = fh.read()
    report(p.returncode == 2 and kept == "sentinel", "运行时引用检查在写文件前拒绝（既有文件保留）", kept)

    # --emit 同样检查、不输出文本
    bad_s = os.path.join(tmp, "bad.s")
    p = run([BIN, "--emit", "--freestanding", try_src, "-o", bad_s])
    report(p.returncode == 2 and p.stdout == "" and not os.path.exists(bad_s),
           "--emit --freestanding：运行时引用报错且无输出", (p.stdout + p.stderr).strip())

    # main 诊断
    main_o = os.path.join(tmp, "main.o")
    p = run([BIN, "--obj", "--freestanding", main_src, "-o", main_o])
    text = (p.stdout + p.stderr).strip()
    report(p.returncode == 2 and "error: --freestanding: unit has 'main'" in text and
           "hint:" in text and "export" in text and "-e" in text,
           "带 main：退出码 2 且提示 export + 链接器 -e", text)
    report(not os.path.exists(main_o), "带 main：不生成输出文件")
    p = run([BIN, "--emit", "--freestanding", main_src])
    report(p.returncode == 2 and "--freestanding: unit has 'main'" in (p.stdout + p.stderr),
           "--emit --freestanding：带 main 报错", (p.stdout + p.stderr).strip())

    # 用法文本收录新选项
    p = run([BIN, "--help"])
    report(p.returncode == 0 and "--freestanding" in p.stdout, "--help 列出 --freestanding")

    shutil.rmtree(tmp, ignore_errors=True)
    if bad:
        print("FAIL(freestanding): %d 项断言失败" % bad)
        return 1
    print("PASS(freestanding): 模式约束、main 诊断、运行时引用检查与产物形态全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
