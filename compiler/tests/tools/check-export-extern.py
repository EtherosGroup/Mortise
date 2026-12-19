#!/usr/bin/env python3
"""export / extern 回归：诊断、真实链接、库元数据消费与 GC 根

覆盖：
  - 顶层 export/extern 的正例 --check
  - export 用在 class/enum/interface/annotation/instance 与类成员时的明确诊断
  - --obj 目标文件里的简单全局符号与 extern 未定义引用
  - C / 汇编调用方链接 export 函数、Mortise 调 extern 返回值
  - 库单元元数据记录导出函数的简单符号名，--lib 消费方按元数据调用
  - --gc 保留 export 函数、extern 声明不产生定义
  - 无清理需求的导出函数省略函数清理帧；有清理需求对照保留；dep runtime 按运行时引用条件化
  - 嵌套块清理帧按直接拥有变量判定；拥有型局部异常回绕析构对照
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


def symbols(path):
    p = run(["nm", path])
    if p.returncode != 0:
        return {}
    out = {}
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2:
            out[parts[-1]] = parts[-2]
    return out


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-export-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(export-extern): " + label)
        else:
            bad += 1
            print("FAIL(export-extern): " + label + (("：" + detail) if detail else ""))

    # 顶层 export/extern 正例
    ok_src = os.path.join(tmp, "ok.mortise")
    write(ok_src, "package demo.api;\n"
                  "namespace kernel;\n"
                  "public export void start(u64 magic) { return; }\n"
                  "export s32 local_only(s32 x) { return x + 1; }\n"
                  "extern s32 ext_c(s32 a, s32 b);\n"
                  "s32 use() { return ext_c(local_only(1), 2); }\n")
    p = run([BIN, "--check", ok_src])
    report(p.returncode == 0 and "semantic check passed" in p.stdout,
           "顶层 export/extern --check 通过", (p.stdout + p.stderr).strip())

    # 不支持位置的诊断
    cases = {
        "export class": "export class Foo { }\n",
        "export enum": "export enum E { A }\n",
        "export interface": "export interface I { }\n",
        "export annotation": "export annotation A { }\n",
        "export instance": "export instance Box<s32>;\n",
        "class member export": "class Foo { public export void m() { } }\n",
        "class member extern": "class Foo { extern void m(); }\n",
    }
    for name, src in cases.items():
        path = os.path.join(tmp, "bad.mortise")
        write(path, src)
        p = run([BIN, "--check", path])
        text = p.stdout + p.stderr
        report(p.returncode != 0 and "only allowed on top-level functions" in text,
               "明确诊断：" + name, text.strip())

    # 可执行单元 --obj + C / 汇编调用方：C 调 export、Mortise 调 extern
    ext_src = os.path.join(tmp, "extlink.mortise")
    write(ext_src, "package demo.ext;\n"
                   "extern s32 c_inc(s32 x);\n"
                   "extern s32 asm_add(s32 a, s32 b);\n"
                   "extern s32 c_entry(s32 x);\n"
                   "export s32 add7(s32 x) { return c_inc(x) + 4; }\n"
                   "s32 main() { return c_entry(21) + asm_add(0, 7); }\n")
    caller_c = os.path.join(tmp, "caller.c")
    write(caller_c, "int add7(int x);\n"
                    "int c_inc(int x) { return x + 3; }\n"
                    "int c_entry(int x) { return add7(x) + 7; }\n")
    provider_s = os.path.join(tmp, "provider.s")
    write(provider_s, ".intel_syntax noprefix\n"
                      ".global asm_add\n"
                      "asm_add:\n"
                      "    lea eax, [rdi + rsi]\n"
                      "    ret\n")
    ext_o = os.path.join(tmp, "extlink.o")
    p = run([BIN, "--obj", ext_src, "-o", ext_o])
    report(p.returncode == 0, "--obj 编出含 export 的目标文件", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        sym = symbols(ext_o)
        report(sym.get("add7") in ("T", "t") and sym.get("c_entry") == "U" and
               sym.get("asm_add") == "U",
               "目标文件：export 为定义符号，extern 为未定义引用",
               str({k: sym.get(k) for k in ("add7", "c_entry", "asm_add")}))

    p = run([BIN, "--emit", ext_src])
    asm = p.stdout
    report(p.returncode == 0 and re.search(r"(?m)^\.global add7$", asm) is not None and
           re.search(r"(?m)^add7:$", asm) is not None,
           "--emit：export 函数发 .global 并作为 GC 根保留", (p.stdout + p.stderr).strip()[:200])
    report(p.returncode == 0 and
           re.search(r"(?m)^(c_inc|asm_add|c_entry):$", asm) is None,
           "extern 声明不发射函数定义", (p.stdout + p.stderr).strip()[:200])

    caller_o = os.path.join(tmp, "caller.o")
    provider_o = os.path.join(tmp, "provider.o")
    report(run(["gcc", "-c", caller_c, "-o", caller_o]).returncode == 0,
           "C 调用方编译通过")
    report(run(["gcc", "-c", provider_s, "-o", provider_o]).returncode == 0,
           "汇编提供方编译通过")
    ext_elf = os.path.join(tmp, "extlink.elf")
    p = run(["ld", "-e", "_start", "-o", ext_elf, ext_o, caller_o, provider_o])
    report(p.returncode == 0, "gcc/ld 与 C/汇编调用方链接", p.stderr.strip())
    if p.returncode == 0:
        os.chmod(ext_elf, 0o755)
        rr = subprocess.run([ext_elf], capture_output=True)
        report(rr.returncode == 42, "C 调 export + Mortise 调 extern 运行退出码 42",
               "got %d" % rr.returncode)

    # 库单元元数据 + --lib 消费
    lib_src = os.path.join(tmp, "libexp.mortise")
    write(lib_src, "package demo.extlib;\n"
                   "library namespace api;\n"
                   "public export s32 api_add7(s32 x) { return x + 7; }\n")
    lib_o = os.path.join(tmp, "libexp.o")
    p = run([BIN, "--obj", lib_src, "-o", lib_o])
    report(p.returncode == 0, "库单元 --obj 编译通过", (p.stdout + p.stderr).strip())
    sym = symbols(lib_o)
    report(sym.get("api_add7") in ("T", "t") and
           "demo$extlib$api$api_add7" not in sym,
           "库单元：export 符号名为简单名", str({k: sym.get(k) for k in ("api_add7",)}))
    meta = run(["readelf", "-p", ".mortise", lib_o]).stdout
    report("fn api_add7 public demo.extlib api api_add7 s32 1" in meta,
           "库元数据记录导出函数的实际符号名", meta[:300])
    undef = run(["nm", "-u", lib_o]).stdout
    report("__cleanup_top" not in undef and "__throw_clean" not in undef,
           "纯算术 export 函数 --obj 不引用清理链", undef.strip())
    report("dep runtime" not in meta,
           "无运行时引用的库元数据不含 dep runtime", meta[:300])

    # 清理需求对照：try/catch 与拥有型局部变量保留函数清理帧与 dep runtime
    clean_src = os.path.join(tmp, "libclean.mortise")
    write(clean_src, "package demo.extclean;\n"
                     "library namespace api;\n"
                     "class Box { public s32 v; public Box(s32 x) { this.v = x; } }\n"
                     "public s32 guard(s32 x) {\n"
                     "    try { if (x < 0) { throw x; } } catch (s32 e) { return e; }\n"
                     "    return x + 1;\n"
                     "}\n"
                     "public s32 owned(s32 x) { Box b = new Box(x); return b.v + 1; }\n")
    clean_o = os.path.join(tmp, "libclean.o")
    p = run([BIN, "--obj", clean_src, "-o", clean_o])
    report(p.returncode == 0, "清理需求对照库 --obj 编译通过", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        undef = run(["nm", "-u", clean_o]).stdout
        report("__cleanup_top" in undef and "__throw_clean" in undef,
               "try/catch 与拥有型局部保留清理链引用", undef.strip())
        clean_meta = run(["readelf", "-p", ".mortise", clean_o]).stdout
        report("dep runtime" in clean_meta,
               "引用运行时的库元数据保留 dep runtime", clean_meta[:300])

    # 嵌套块：无拥有型变量省略清理帧与 handler；直接拥有对象保留；异常回绕析构对照
    block_pure_src = os.path.join(tmp, "libblkpure.mortise")
    write(block_pure_src, "package demo.extblkpure;\n"
                          "library namespace api;\n"
                          "public s32 nested(s32 x) {\n"
                          "    s32 y = x + 1;\n"
                          "    {\n"
                          "        s32 z = y * 2;\n"
                          "        { y = y + z; }\n"
                          "    }\n"
                          "    if (y > 100) { y = y - 100; }\n"
                          "    return y;\n"
                          "}\n")
    block_pure_o = os.path.join(tmp, "libblkpure.o")
    p = run([BIN, "--obj", block_pure_src, "-o", block_pure_o])
    report(p.returncode == 0, "嵌套块纯函数库 --obj 编译通过", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        undef = run(["nm", "-u", block_pure_o]).stdout
        report("__cleanup_top" not in undef and "__throw_clean" not in undef,
               "嵌套块无拥有型变量：--obj 不引用清理链", undef.strip())
        bmeta = run(["readelf", "-p", ".mortise", block_pure_o]).stdout
        report("dep runtime" not in bmeta,
               "嵌套块无拥有型变量：库元数据不含 dep runtime", bmeta[:300])

    block_own_src = os.path.join(tmp, "libblkown.mortise")
    write(block_own_src, "package demo.extblkown;\n"
                         "library namespace api;\n"
                         "class Box { public s32 v; public Box(s32 x) { this.v = x; } ~Box() { } }\n"
                         "public s32 owned_block(s32 x) {\n"
                         "    s32 r = 0;\n"
                         "    { Box b = new Box(x); r = b.v; }\n"
                         "    return r;\n"
                         "}\n")
    block_own_o = os.path.join(tmp, "libblkown.o")
    p = run([BIN, "--obj", block_own_src, "-o", block_own_o])
    report(p.returncode == 0, "嵌套块拥有型局部库 --obj 编译通过", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        undef = run(["nm", "-u", block_own_o]).stdout
        report("__cleanup_top" in undef and "__throw_clean" in undef,
               "嵌套块直接拥有对象：--obj 保留清理链引用", undef.strip())

    unwind_src = os.path.join(tmp, "blkrun.mortise")
    write(unwind_src, "package demo.extunwind;\n"
                      "class Box {\n"
                      "    public s32* c;\n"
                      "    public Box(s32* p) { this.c = p; }\n"
                      "    ~Box() { *this.c = *this.c + 1; }\n"
                      "}\n"
                      "s32 main() {\n"
                      "    s32* c = memory::alloc(4);\n"
                      "    *c = 0;\n"
                      "    try {\n"
                      "        {\n"
                      "            Box b = new Box(c);\n"
                      "            { s32 inner = 7; if (inner > 0) { throw 5; } }\n"
                      "        }\n"
                      "    } catch (s32 e) {\n"
                      "        if (e != 5) return 9;\n"
                      "    }\n"
                      "    s32 v = *c;\n"
                      "    memory::free(c);\n"
                      "    return v;\n"
                      "}\n")
    unwind_elf = os.path.join(tmp, "blkrun.elf")
    p = run([BIN, "--elf", unwind_src, "-o", unwind_elf])
    report(p.returncode == 0, "嵌套块异常回绕对照程序编译通过", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        os.chmod(unwind_elf, 0o755)
        rr = subprocess.run([unwind_elf], capture_output=True)
        report(rr.returncode == 1,
               "嵌套块拥有型局部异常回绕析构一次", "got %d" % rr.returncode)

    # 纯 while/for 与纯 switch：循环快照省略，--obj 不引用清理链
    loop_pure_src = os.path.join(tmp, "liblooppure.mortise")
    write(loop_pure_src, "package demo.extlooppure;\n"
                         "library namespace api;\n"
                         "public export s32 sum_while(s32 n) {\n"
                         "    s32 s = 0;\n"
                         "    while (n > 0) { s = s + n; n = n - 1; }\n"
                         "    return s;\n"
                         "}\n"
                         "public export s32 sum_for(s32 n) {\n"
                         "    s32 s = 0;\n"
                         "    for (s32 i = 0; i < n; i = i + 1) { s = s + i; }\n"
                         "    return s;\n"
                         "}\n")
    loop_pure_o = os.path.join(tmp, "liblooppure.o")
    p = run([BIN, "--obj", loop_pure_src, "-o", loop_pure_o])
    report(p.returncode == 0, "纯 while/for 循环库 --obj 编译通过", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        undef = run(["nm", "-u", loop_pure_o]).stdout
        report("__cleanup_top" not in undef and "__throw_clean" not in undef,
               "纯 while/for 循环 --obj 不引用清理链", undef.strip())
        lmeta = run(["readelf", "-p", ".mortise", loop_pure_o]).stdout
        report("dep runtime" not in lmeta,
               "纯 while/for 循环库元数据不含 dep runtime", lmeta[:300])

    switch_pure_src = os.path.join(tmp, "libswitchpure.mortise")
    write(switch_pure_src, "package demo.extswitchpure;\n"
                           "library namespace api;\n"
                           "public export s32 pick(s32 x) {\n"
                           "    switch (x) {\n"
                           "        case 1: return 10;\n"
                           "        case 2: return 20;\n"
                           "        default: return 30;\n"
                           "    }\n"
                           "}\n")
    switch_pure_o = os.path.join(tmp, "libswitchpure.o")
    p = run([BIN, "--obj", switch_pure_src, "-o", switch_pure_o])
    report(p.returncode == 0, "纯 switch 库 --obj 编译通过", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        undef = run(["nm", "-u", switch_pure_o]).stdout
        report("__cleanup_top" not in undef and "__throw_clean" not in undef,
               "纯 switch --obj 不引用清理链", undef.strip())

    # 循环快照保留对照：块直接拥有变量 + 循环 + break 跨块，析构一次且恢复栈/链
    loop_own_src = os.path.join(tmp, "loopown.mortise")
    write(loop_own_src, "package demo.extloopown;\n"
                        "class Box {\n"
                        "    public s32* c;\n"
                        "    public Box(s32* p) { this.c = p; }\n"
                        "    ~Box() { *this.c = *this.c + 1; }\n"
                        "}\n"
                        "s32 main() {\n"
                        "    s32* c = memory::alloc(4);\n"
                        "    *c = 0;\n"
                        "    s32 i = 0;\n"
                        "    while (i < 5) {\n"
                        "        i = i + 1;\n"
                        "        {\n"
                        "            Box b = new Box(c);\n"
                        "            if (i == 2) { break; }\n"
                        "        }\n"
                        "    }\n"
                        "    s32 v = *c;\n"
                        "    memory::free(c);\n"
                        "    return v;\n"
                        "}\n")
    loop_own_elf = os.path.join(tmp, "loopown.elf")
    p = run([BIN, "--elf", loop_own_src, "-o", loop_own_elf])
    report(p.returncode == 0, "循环块拥有型局部 break 对照程序编译通过", (p.stdout + p.stderr).strip())
    if p.returncode == 0:
        os.chmod(loop_own_elf, 0o755)
        rr = subprocess.run([loop_own_elf], capture_output=True)
        report(rr.returncode == 2,
               "循环块拥有型局部 break 跨块析构一次", "got %d" % rr.returncode)

    app_src = os.path.join(tmp, "appuse.mortise")
    write(app_src, "package demo.extapp;\n"
                   "import demo.extlib.api::*;\n"
                   "s32 main() { return api_add7(35); }\n")
    p = run([BIN, "--check", "--lib", lib_o, app_src])
    report(p.returncode == 0 and "semantic check passed" in p.stdout,
           "消费方 import 导出函数（--lib --check）", (p.stdout + p.stderr).strip())
    app_o = os.path.join(tmp, "appuse.o")
    p = run([BIN, "--obj", "--lib", lib_o, app_src, "-o", app_o])
    report(p.returncode == 0 and symbols(app_o).get("api_add7") == "U",
           "消费方按元数据符号名发调用", (p.stdout + p.stderr).strip())
    app_elf = os.path.join(tmp, "appuse.elf")
    p = run(["ld", "-e", "_start", "-o", app_elf, app_o, lib_o])
    report(p.returncode == 0, "消费方与库对象链接", p.stderr.strip())
    if p.returncode == 0:
        os.chmod(app_elf, 0o755)
        rr = subprocess.run([app_elf], capture_output=True)
        report(rr.returncode == 42, "--lib 消费路径运行退出码 42", "got %d" % rr.returncode)

    shutil.rmtree(tmp, ignore_errors=True)
    if bad:
        print("FAIL(export-extern): %d 项断言失败" % bad)
        return 1
    print("PASS(export-extern): export/extern 诊断、链接与库消费全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
