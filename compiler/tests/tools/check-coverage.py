#!/usr/bin/env python3
"""真实代码覆盖率（gcov）：把编译器用 `--coverage` 插桩后，按 `make test` 的**模式集**跑一遍
全部夹具，再对每个源文件报「已执行行数 / 总行数」

为什么按模式集跑而不是随便跑几个：`--check` / `--emit` / `--elf` / `--obj` / `--shared` / `--lib`
各自走不同代码（前端 / 码生 / 内置汇编器与 ELF 写入器 / 元数据读写信道），少一个模式就会把
整条路径算成"未覆盖"，得出的低覆盖数字就不可信

信息性检查：不设阈值、不影响 `make test`（`make check-coverage` 手动跑，约 20 秒）
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRCS = ("main", "lexer", "ast", "parser", "sema", "codegen", "elf", "lib")
COV = os.path.join(ROOT, "build", "mortisec-cov")
WORK = "/tmp/mortise-cov"


def sh(args, **kw):
    return subprocess.run(args, cwd=ROOT, capture_output=True, **kw)


def build():
    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
    cmd = ["gcc", "-O2", "-std=c11", "-Wall", "-Wextra", "-Wshadow", "-Wpointer-arith",
           "-g", "--coverage", "-Isrc"] + ["src/%s.c" % s for s in SRCS] + ["-o", COV]
    p = sh(cmd)
    if p.returncode != 0:
        print("插桩构建失败：", p.stderr.decode("utf-8", "replace")[:300])
        return False
    return True


def inputs():
    """与 `make test` 相当的输入与模式。返回 (标签, 调用参数) 列表"""
    calls = []
    for d in ("codegen", "sema", "bounds", "lib", "stdlib"):
        p = os.path.join(ROOT, "tests", d)
        if not os.path.isdir(p):
            continue
        for f in sorted(os.listdir(p)):
            if not f.endswith(".mortise"):
                continue
            src = os.path.join(p, f)
            for mode in ("--check", "--emit"):
                calls.append([COV, mode, src])
            calls.append([COV, "--elf", src, "-o", os.path.join(WORK, "out.elf")])
            calls.append([COV, "--obj", src, "-o", os.path.join(WORK, "out.o")])
            calls.append([COV, "--shared", src, "-o", os.path.join(WORK, "out.so")])
    # token 流（裸 `<file>`）与 AST 打印（`--parse`）：`test-lex` / `test-parse` 用的就是这两个模式，
    # 而 `ast.c` 的打印部分只在 `--parse` 下被执行 —— 漏掉它们会把 ast.c 的覆盖率算成 20%（实测过）
    for f in sorted(os.listdir(os.path.join(ROOT, "tests", "fixtures"))):
        if f.endswith(".mortise"):
            src = os.path.join(ROOT, "tests", "fixtures", f)
            calls.append([COV, src])
            calls.append([COV, "--parse", src])
    for d in ("codegen", "sema", "bounds"):
        p = os.path.join(ROOT, "tests", d)
        if not os.path.isdir(p):
            continue
        for f in sorted(os.listdir(p)):
            if f.endswith(".mortise"):
                calls.append([COV, "--parse", os.path.join(p, f)])
    mp = os.path.join(ROOT, "tests", "multi")
    if os.path.isdir(mp):
        for f in sorted(os.listdir(mp)):
            if not f.endswith(".files"):
                continue
            files = []
            with open(os.path.join(mp, f), encoding="utf-8") as fh:
                for ln in fh:
                    if ln.strip().startswith("#"):
                        continue
                    files += ln.split()          # 每行是空格分隔的多个文件名（别按行拆）
            files = [os.path.join(mp, x) for x in files]
            calls.append([COV, "--check"] + files)
            calls.append([COV, "--emit"] + files)
            calls.append([COV, "--elf"] + files + ["-o", os.path.join(WORK, "out.elf")])
    # `--lib` 消费侧：先造一个库对象，再让应用读它（走 lib.c 的元数据解析）
    lib_src = os.path.join(ROOT, "tests", "lib", "lib_math.mortise")
    app = os.path.join(ROOT, "tests", "lib", "app_libmath.mortise")
    if os.path.exists(lib_src) and os.path.exists(app):
        sh([COV, "--obj", lib_src, "-o", os.path.join(WORK, "lib.o")])
        calls.append([COV, "--check", "--lib", os.path.join(WORK, "lib.o"), app])
        calls.append([COV, "--elf", "--lib", os.path.join(WORK, "lib.o"), app, "-o", os.path.join(WORK, "app.elf")])
    # 畸形元数据（`test-lib-robust` 的输入）：lib.c 的**防御分支**只在这些输入下才执行；
    # 漏掉它们会低估 lib.c 的覆盖率（实测 74.1%，补上后见下）
    craft = os.path.join(ROOT, "tests", "lib", "craft_meta.py")
    if os.path.exists(craft) and os.path.exists(lib_src):
        cdir = os.path.join(WORK, "craft")
        os.makedirs(cdir, exist_ok=True)
        sh(["python3", craft, os.path.join(WORK, "lib.o"), cdir])
        for f in sorted(os.listdir(cdir)):
            calls.append([COV, "--check", "--lib", os.path.join(cdir, f), app])
    # CLI 自身：帮助与错误路径（main.c 的分支）
    calls.append([COV, "--help"])
    calls.append([COV, "--nope"])
    calls.append([COV])
    return calls


def main():
    os.makedirs(WORK, exist_ok=True)
    if not build():
        return 1
    for f in os.listdir(os.path.join(ROOT, "build")):
        if f.endswith(".gcda"):
            os.unlink(os.path.join(ROOT, "build", f))
    calls = inputs()
    for c in calls:
        sh(c)
    print("按 make test 的模式集跑了 %d 次调用（含 --check/--emit/--elf/--obj/--shared/--lib 与 CLI 错误路径）"
          % len(calls))
    total_exec = total_all = 0
    rows = []
    for s in SRCS:
        gcno = os.path.join(ROOT, "build", "mortisec-cov-%s.gcno" % s)
        if not os.path.exists(gcno):
            continue
        out = sh(["gcov", "-n", gcno]).stdout.decode("utf-8", "replace")
        # 用拼接而不是 % 格式化：正则里本身有 `% of`，会被当成格式占位符
        pat = r"File 'src/" + s + r"\.c'\nLines executed:([\d.]+)% of (\d+)"
        m = re.search(pat, out)
        if not m:
            continue
        pct, tot = float(m.group(1)), int(m.group(2))
        ex = round(pct * tot / 100.0)
        total_exec += ex
        total_all += tot
        rows.append((s, pct, ex, tot))
    for s, pct, ex, tot in sorted(rows, key=lambda r: r[1]):
        print("  src/%-10s %5.1f%%  %4d/%d 行" % (s + ".c", pct, ex, tot))
    if total_all:
        print("合计 %4d/%d 行 = %.1f%%（信息性：不设阈值；低覆盖处多为「只该在特定模式下走」的分支）"
              % (total_exec, total_all, 100.0 * total_exec / total_all))
    return 0


if __name__ == "__main__":
    sys.exit(main())
