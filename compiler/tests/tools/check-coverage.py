#!/usr/bin/env python3
"""真实代码覆盖率（gcov）：把编译器用 `--coverage` 插桩后，按 `make test` 的**模式集**跑一遍
全部夹具，再对每个源文件报「已执行行数 / 总行数」

为什么按模式集跑而不是随便跑几个：`--check` / `--emit` / `--elf` / `--obj` / `--shared` / `--lib`
各自走不同代码（前端 / 码生 / 内置汇编器与 ELF 写入器 / 元数据读写信道），少一个模式就会把
整条路径算成"未覆盖"，得出的低覆盖数字就不可信

信息性检查：不设阈值、不影响 `make test`（`make check-coverage` 手动跑，约 20 秒）
"""
import gzip
import json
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
            # `test-bounds` 是**带 `--bounds-check`** 跑的：不带这个开关，边界检查的码生路径
            # 一行都不会执行（实测：补上前后 codegen.c 的覆盖差异见特性 212）
            for mode in ("--check", "--emit"):
                calls.append([COV, mode, "--bounds-check", src])
            calls.append([COV, "--elf", "--bounds-check", src, "-o", os.path.join(WORK, "out.elf")])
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
    # 库**按名字**查找（`--lib <库名>` + `--libdir`/`--syslibdir`，规范 15.4.2）：套件的 `test-lib-sysdir`
    # 走的就是这条；漏掉它，lib.c 的查找/索引代码一行都不会执行（第四处模式集缺口，特性 214）
    if os.path.exists(lib_src) and os.path.exists(app):
        sysdir = os.path.join(WORK, "sysdir")
        priv = os.path.join(WORK, "priv")
        empty = os.path.join(WORK, "empty")
        for d in (sysdir, priv, empty):
            os.makedirs(d, exist_ok=True)
        sh([COV, "--obj", lib_src, "-o", os.path.join(sysdir, "libmath.o")])
        calls.append([COV, "--check", "--libdir", priv, "--syslibdir", sysdir, "--lib", "demo.lib.libmath", app])
        calls.append([COV, "--elf", "--libdir", priv, "--syslibdir", sysdir, "--lib", "demo.lib.libmath",
                      app, "-o", os.path.join(WORK, "app2.elf")])
        calls.append([COV, "--check", "--lib", "demo.lib.libmath", app])                     # 无目录 → 默认 /sys/lib（错误路径）
        calls.append([COV, "--check", "--libdir", empty, "--syslibdir", empty, "--lib", "demo.lib.libmath", app])
        calls.append([COV, "--check", "--libdir", sysdir, "--lib", "demo.lib.libmath", app])  # 私有目录命中
        calls.append([COV, "--check", "--syslibdir", os.path.join(WORK, "nope"), "--lib", "demo.lib.libmath", app])
    # 依赖链传递解析（`test-lib-dep` 的模式）：库的 `dep` 行只有**经 `--lib` 读回**时才走
    # `mc_lib_dep_of` 的递归加载（第五处模式集缺口，特性 215）
    dep_base = os.path.join(ROOT, "tests", "lib", "lib_dep_base.mortise")
    dep_user = os.path.join(ROOT, "tests", "lib", "lib_dep_user.mortise")
    dep_app = os.path.join(ROOT, "tests", "lib", "app_libdep.mortise")
    if os.path.exists(dep_base) and os.path.exists(dep_user) and os.path.exists(dep_app):
        b_o = os.path.join(WORK, "libbase.o")
        u_o = os.path.join(WORK, "libuser.o")
        sh([COV, "--obj", dep_base, "-o", b_o])
        sh([COV, "--obj", "--lib", b_o, dep_user, "-o", u_o])
        calls.append([COV, "--check", "--lib", u_o, dep_app])                       # 成功：递归加载依赖
        calls.append([COV, "--obj", "--lib", u_o, dep_app, "-o", os.path.join(WORK, "depapp.o")])
        nodep = os.path.join(WORK, "nodep")
        os.makedirs(nodep, exist_ok=True)
        import shutil
        if os.path.exists(u_o):
            shutil.copy(u_o, os.path.join(nodep, "libuser.o"))
        if os.path.exists(b_o):
            shutil.copy(b_o, os.path.join(WORK, "libbase_copy.o"))
        calls.append([COV, "--check", "--lib", os.path.join(nodep, "libuser.o"), dep_app])   # 缺依赖错误
        calls.append([COV, "--check", "--lib", b_o, "--lib", os.path.join(WORK, "libbase_copy.o"), dep_app])
        calls.append([COV, "--check", "--lib", b_o, "--lib", b_o, dep_app])                    # 同一库不同写法（规范化路径去重）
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


def measure():
    """跑一遍 gcov，返回 {源文件: (百分比, 已执行行, 总行)}

    用 `gcov -j`（JSON）取**精确行数**：早先用 `-n` 的百分比反算行数，四舍五入会把微小增量
    吃掉（两栏只差几行时看起来"完全没变"，实测踩过）。gcov 把 JSON 写到当前目录，用完即删
    """
    got = {}
    for s in SRCS:
        gcno = os.path.join(ROOT, "build", "mortisec-cov-%s.gcno" % s)
        if not os.path.exists(gcno):
            continue
        json_path = os.path.join(ROOT, "mortisec-cov-%s.gcov.json.gz" % s)
        sh(["gcov", "-j", gcno])
        if not os.path.exists(json_path):
            continue
        try:
            with gzip.open(json_path, "rt", encoding="utf-8") as fh:
                data = json.load(fh)
        except (OSError, ValueError):
            os.unlink(json_path)
            continue
        os.unlink(json_path)
        for f in data.get("files", []):
            if f.get("file", "").replace("\\", "/").endswith("src/" + s + ".c"):
                lines = f.get("lines", [])
                tot = len(lines)
                ex = sum(1 for l in lines if l.get("count", 0) > 0)
                dead = [l.get("line_number") for l in lines if l.get("count", 0) == 0]
                if tot:
                    got[s] = (100.0 * ex / tot, ex, tot, dead)
                break
    return got


def fuzz_calls(count, seed):
    """一小批**变异输入**：复用 tests/fuzz/mutate.py 里的变异函数（它本身可被 import）

    为什么要分两栏：`lib.c`/`sema.c` 的一部分防御分支只在畸形/极端输入下才走到，而畸形输入来自
    变异扫描、不在套件的调用集内 —— 不分开看就会把"被 fuzz 覆盖"误判成"缺口"
    """
    sys.path.insert(0, os.path.join(ROOT, "tests", "fuzz"))
    sys.dont_write_bytecode = True          # 别在 tests/fuzz/ 下留 __pycache__
    import mutate as fz                                   # noqa: E402
    import random                                         # noqa: E402
    rnd = random.Random(seed)
    corpus = sorted(fz.glob.glob(os.path.join(ROOT, "tests", "**", "*.mortise"), recursive=True))
    calls = []
    for n in range(count):
        base = rnd.choice(corpus)
        with open(base, encoding="utf-8", errors="replace") as fh:
            text = fh.read()
        mutated, _kind = fz.mutate_deep(text, rnd) if n % 2 else fz.mutate(text, rnd)
        p = os.path.join(WORK, "fuzz.mortise")
        with open(p, "w", encoding="utf-8", errors="surrogateescape") as fh:
            fh.write(mutated)
        calls.append([COV, "--check", p])
        calls.append([COV, "--emit", p])
        if n % 4 == 0:
            calls.append([COV, "--elf", p, "-o", os.path.join(WORK, "fuzz.elf")])
    return calls


def lib_fuzz_calls(count, seed):
    """**元数据变异**输入：源码变异碰不到 `lib.c` 的元数据防御分支，只有变异**库对象字节**才会

    复用 `tests/fuzz/mutate_lib.py` 的 `mutate_meta`/`mutate_elf`（模块可 import）。基准对象用插桩
    编译器自己造（顺便覆盖写入侧）
    """
    sys.path.insert(0, os.path.join(ROOT, "tests", "fuzz"))
    sys.dont_write_bytecode = True                        # 别在 tests/fuzz/ 下留 __pycache__
    import mutate_lib as fl                               # noqa: E402
    import random                                         # noqa: E402
    base_o = os.path.join(WORK, "cov-base.o")
    sh([COV, "--obj", fl.LIB_SRC, "-o", base_o])
    if not os.path.exists(base_o):
        return []
    with open(base_o, "rb") as fh:
        base = fh.read()
    rnd = random.Random(seed)
    calls = []
    for n in range(count):
        if n % 3 == 0 and fl.find_meta(base):
            mutated, _kind = fl.mutate_meta(base, rnd)
        else:
            mutated, _kind = fl.mutate_elf(base, rnd)
        p = os.path.join(WORK, "m.lib.o")
        with open(p, "wb") as fh:
            fh.write(mutated)
        calls.append([COV, "--check", "--lib", p, fl.APP])
        if n % 4 == 0:
            calls.append([COV, "--emit", "--lib", p, fl.APP])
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
    suite = measure()
    print("第一栏（仅 make test 的模式集）：跑了 %d 次调用" % len(calls))
    for s, (pct, ex, tot, _dead) in sorted(suite.items(), key=lambda kv: kv[1][0]):
        print("  src/%-10s %5.1f%%  %4d/%d 行" % (s + ".c", pct, ex, tot))
    fz_calls = fuzz_calls(600, 20261012) + lib_fuzz_calls(600, 20261012)
    for c in fz_calls:
        sh(c)
    both = measure()
    print("第二栏（上述 + %d 次变异输入调用：源码变异 + 元数据变异）：多出来的覆盖 = "
          "只有畸形/极端输入才走到的分支" % len(fz_calls))
    for s in sorted(both, key=lambda x: both[x][0]):
        p0 = suite.get(s, (0.0, 0, 1, []))[0]
        p1 = both[s][0]
        mark = "  ← 仅 fuzz 覆盖到 " if p1 > p0 + 0.05 else ""
        print("  src/%-10s %5.1f%% → %5.1f%%  %4d/%d 行%s"
              % (s + ".c", p0, p1, both[s][1], both[s][2], mark))
    tot_ex = sum(v[1] for v in both.values())
    tot_all = sum(v[2] for v in both.values())
    if tot_all:
        print("合计（两栏相加）%4d/%d 行 = %.1f%%" % (tot_ex, tot_all, 100.0 * tot_ex / tot_all))
    # 行级证据：低覆盖文件的**具体未执行行号**（只列可执行行）—— 便于判断"是缺口还是只在特殊输入下走"
    print("未覆盖行（仅列 < 88% 的文件，最多 20 行）：")
    for s in sorted(both, key=lambda x: both[x][0]):
        pct, _ex, _tot, dead = both[s]
        if pct >= 88.0 or not dead:
            continue
        print("  src/%-10s %.1f%%  未执行 %d 行：%s%s"
              % (s + ".c", pct, len(dead), ", ".join(str(x) for x in dead[:20]),
                 " …" if len(dead) > 20 else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
