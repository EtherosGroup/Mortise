#!/usr/bin/env python3
"""真实代码覆盖率（gcov）：把编译器用 `--coverage` 插桩后，按 `make test` 的**模式集**跑一遍
全部夹具，再对每个源文件报「已执行行数 / 总行数」

为什么按模式集跑而不是随便跑几个：`--check` / `--emit` / `--elf` / `--obj` / `--shared` / `--lib`
各自走不同代码（前端 / 码生 / 内置汇编器与 ELF 写入器 / 元数据读写信道），少一个模式就会把
整条路径算成"未覆盖"，得出的低覆盖数字就不可信

信息性检查：不设阈值、不影响 `make test`（`make check-coverage` 手动跑，约 20 秒）
"""
import glob
import gzip
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRCS = ("main", "lexer", "ast", "parser", "sema", "codegen", "elf", "lib", "symbols", "icf")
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


def sweep_calls():
    """**广度扫描**：对 `tests/**` 下每个 `.mortise` 都跑一遍全部模式

    与"套件驱动"互补：套件按特性挑文件（例如只对 bounds 用例加 `--bounds-check`），
    广度扫描则**均匀**覆盖 —— 两者都要；会各漏一半（实测：只有套件时 `lexer.c` 94.3%、
    `ast.c` 81.0%；只有广度扫描时 `lib.c` 81.7%、`main.c` 91.6%；两者相加见下）
    扫描集从语料 glob 派生（新增夹具自动纳入），仍然不需要手维护"该跑哪些模式"的清单
    """
    calls = []
    modes = ("--check", "--emit", "--parse", "--elf", "--obj", "--shared",
             "--symbols-json", "--refs-json", "--tokens-json", "--deps-json")
    for f in sorted(glob.glob(os.path.join(ROOT, "tests", "**", "*.mortise"), recursive=True)):
        calls.append([COV, f])                       # 裸 `<file>`：token 流
        calls.append([COV, "--check", "--warnings", f])   # 警告路径（未使用/遮蔽/可达性等）
        for m in modes:
            if m == "--elf":
                calls.append([COV, m, f, "-o", os.path.join(WORK, "s.elf")])
            elif m == "--obj":
                calls.append([COV, m, f, "-o", os.path.join(WORK, "s.o")])
            elif m == "--shared":
                calls.append([COV, m, f, "-o", os.path.join(WORK, "s.so")])
            else:
                calls.append([COV, m, f])
        if os.sep + "bounds" + os.sep in f:
            calls.append([COV, "--check", "--bounds-check", f])
            calls.append([COV, "--emit", "--bounds-check", f])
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
                    files += ln.split()              # 每行是空格分隔的多个文件名（别按行拆）
            files = [os.path.join(mp, x) for x in files]
            calls.append([COV, "--check"] + files)
            calls.append([COV, "--emit"] + files)
            calls.append([COV, "--elf"] + files + ["-o", os.path.join(WORK, "s.elf")])
    return calls


def suite_calls():
    """**直接让套件跑在插桩编译器上**：`make test BIN=build/mortisec-cov`（约 1 分钟）

    这样"模式集"自动等于套件实际跑的东西 —— 不再手维护模式清单。此前手维护漏过五处
    （`--parse`/裸 token 流、畸形元数据、`--bounds-check`、`--lib <库名>`+`--libdir`/`--syslibdir`、
    依赖链），每一处都得出过假低覆盖。返回 (FAIL 行数, SKIP 行数, 前几条 FAIL)
    """
    # 同时把**汇编 harness** 也建成插桩版：asm 夹具（tests/asm/*.s）只经过它
    # 变量走**环境**而不是 make 命令行（含空格的 `VAR=a b c` 会被 make 当成目标名）
    env = dict(os.environ)
    env["HARNESS"] = "build/asm/harness-cov"
    env["HARNESS_CFLAGS"] = "-g --coverage -O0"
    p = sh(["make", "-k", "test", "BIN=" + os.path.relpath(COV, ROOT)], env=env)
    out = (p.stdout + p.stderr).decode("utf-8", "replace")
    fails = [l for l in out.splitlines() if l.startswith("FAIL")]
    skips = [l for l in out.splitlines() if l.startswith("SKIP")]
    return len(fails), len(skips), fails[:3]


# 诊断文案里**已判定**的未触发项：行号 → 理由。这些是**防御分支 / 被遮蔽的重复实现**，
# 不是缺口
# 有了这份清单，`--diagnostics` 里**新增**的未触发项才是真信号
# **按文案**做键（不是行号 —— 行号会随源码增删整体位移，就踩过：
# 给 sema.c 加了个助手，三条从 1491/3016/3279 移到 1515/3048/3311）
DIAG_KNOWN_DEAD = (
    ("cannot move '%s' while borrowed",
     "被遮蔽的重复实现（同文案另有 3 处都先 return）"),
    ("unexpected expression node", "防御性 default"),
    ("unexpected statement node", "防御性 default"),
    ("expression nesting too deep",
     "防御：parser 的表达式深度上限同为 4096，解析阶段先报 ⇒ 语义阶段不可达"),
    ("statement nesting too deep",
     "防御：parser 的语句深度上限同为 4096，解析阶段先报 ⇒ 语义阶段不可达"),
    ("implemented with a type parameter outside a",
     "防御：该分支要求 `implements I<T>` 出现在**非泛型**声明里，但此时 `T` 不在类型参数表中 "
     "⇒ 前面的 resolve_type 先报 unknown type 'T'（实测 `class M implements GI2<T>` 即此路径）"),
)


def diag_known_reason(msg):
    for key, why in DIAG_KNOWN_DEAD:
        if key in msg:
            return why
    return None

cov_line_counts = {}    # {源文件: {行号: 执行次数}} —— `--diagnostics` 用它查每条 sema_err 是否触发


def measure():
    """跑一遍 gcov，返回 {源文件: (百分比, 已执行行, 总行)}，并填充 `cov_line_counts`

    用 `gcov -j`（JSON）取**精确行数**：早先用 `-n` 的百分比反算行数，四舍五入会把微小增量
    吃掉（两栏只差几行时看起来"完全没变"，实测踩过）。gcov 把 JSON 写到当前目录，用完即删
    """
    got = {}
    cov_line_counts.clear()
    for s in SRCS:
        gcnos = [os.path.join(ROOT, "build", "mortisec-cov-%s.gcno" % s)]
        if s == "elf":
            gcnos.append(os.path.join(ROOT, "build", "asm", "harness-cov-elf.gcno"))
        merged = {}
        for gcno in gcnos:
            if not os.path.exists(gcno):
                continue
            # gcov 把 JSON 写到**当前目录**、名字取自 gcno 的 basename（不在 gcno 旁边）
            json_path = os.path.join(ROOT, os.path.basename(gcno)[:-len(".gcno")] + ".gcov.json.gz")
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
                    for l in f.get("lines", []):
                        ln = l.get("line_number")
                        merged[ln] = max(merged.get(ln, 0), l.get("count", 0))
        if merged:
            tot = len(merged)
            ex = sum(1 for v in merged.values() if v > 0)
            dead = [ln for ln, v in merged.items() if v == 0]
            cov_line_counts[s] = merged
            if tot:
                got[s] = (100.0 * ex / tot, ex, tot, dead)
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
    nfail, nskip, fails = suite_calls()
    sweep = sweep_calls()
    for c in sweep:
        sh(c)
    suite = measure()
    print("第一栏（**套件本身**跑在插桩编译器上 `make test BIN=…`：FAIL %d / SKIP %d，"
          "**加** %d 次广度扫描：tests/** 每个 .mortise × 全模式）：模式集自动与语料/套件同步，不再手维护"
          % (nfail, nskip, len(sweep)))
    for l in fails:
        print("   " + l)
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
    # 诊断文案覆盖：`sema_err(` 调用点里多少被触发过（默认打印一行；`--diagnostics` 打印完整清单）
    diag_hit, diag_miss = 0, []
    diag_total = 0
    if "sema" in both:
        counts = cov_line_counts.get("sema", {})
        sema_lines = open(os.path.join(ROOT, "src", "sema.c"), encoding="utf-8").read().split("\n")
        for n, line in enumerate(sema_lines, 1):
            if "sema_err(" in line and "static void sema_err" not in line:
                diag_total += 1
                if counts.get(n, 0) > 0:
                    diag_hit += 1
                else:
                    # 文案可能写在下一行（多行调用）：拼上看文案； DIAG_KNOWN_DEAD 的
                    # 文案匹配永远打不中（只拿到 `sema_err(s, ...` 这一截）
                    msg = line.strip()
                    # 多行调用：引号数不成对说明文案续到下一行，拼上（最多 2 行）
                    k = n
                    while k < len(sema_lines) and k < n + 3:
                        if '"' in msg and msg.count('"') % 2 == 0:
                            break
                        msg = msg + " " + sema_lines[k].strip()
                        k += 1
                    diag_miss.append((n, 0, msg[:200]))
    # 行级证据：低覆盖文件的**具体未执行行号**（只列可执行行）—— 便于判断"是缺口还是只在特殊输入下走"
    # `--dead <名>` 可对指定文件（不受 88% 阈值限制）打印**完整**清单 —— 逐行分类时要用全量，别用截断的
    want = None
    if "--dead" in sys.argv:
        i = sys.argv.index("--dead")
        if i + 1 < len(sys.argv):
            want = sys.argv[i + 1]
    if want:
        s = want.replace("src/", "").replace(".c", "")
        if s in both:
            pct, _ex, _tot, dead = both[s]
            # 两栏语义：只有**两栏都没覆盖**才算暗（此前只取第二栏，偏悲观）
            dead = sorted(set(dead) & set(suite.get(s, (0.0, 0, 1, []))[3]))
            print("src/%s.c 未执行 %d 行（全量）：%s" % (s, len(dead), ", ".join(str(x) for x in dead)))
            # 按**所属函数**分组（大括号配对，不是"缩进看起来像"）—— 未覆盖行常常整族集中在
            # 一个函数的少数分支上，先看分布再决定读哪一段，比从头翻 300 行快得多
            funcs = []
            srcl = open(os.path.join(ROOT, "src", s + ".c"), encoding="utf-8").read().split("\n")
            # 定义行可能**跨行**（返回类型一行、函数名一行），故用"列 0 起始 + 往后几行凑齐
            # `(` 与 `{`"来识别 —— 只按单行匹配会漏掉这类定义，把它们内部的未覆盖行全算成
            # "不在任何函数内"（早先版本就这样漏了 92 行）
            for i, l in enumerate(srcl):
                if not l or l[0].isspace() or l.startswith(("#", "}", "/*", "*", "//")):
                    continue
                sig = l
                j = i
                while j < len(srcl) and "{" not in sig:
                    j += 1
                    if j < len(srcl):
                        sig += " " + srcl[j]
                if j >= len(srcl) or "(" not in sig:
                    continue
                depth, k = 0, j
                while k < len(srcl):
                    depth += srcl[k].count("{") - srcl[k].count("}")
                    if depth == 0 and k >= j:
                        break
                    k += 1
                m = re.search(r"\b([a-z_][a-z0-9_]*)\(", sig)
                if m:
                    funcs.append((i + 1, k + 1, m.group(1)))
            hist = {}
            for t in dead:
                owner = "(不在任何函数内)"
                for fs, fe, fn in funcs:
                    if fs <= t <= fe:
                        owner = fn
                        break
                hist[owner] = hist.get(owner, 0) + 1
            print("按所属函数分布（大括号配对）：")
            for fn, n in sorted(hist.items(), key=lambda kv: -kv[1]):
                print("  %-34s %d" % (fn, n))
        else:
            print("没有这个源文件：", want)
        return 0
    # `--diagnostics`：**诊断文案覆盖** —— `sema_err(` 调用点里有多少被真正触发过
    # 行覆盖率会被"没走到的普通分支"稀释；这个指标直接对应"每条错误文案是否都有用例"
    _known = sum(1 for _n, _c, _m in diag_miss if diag_known_reason(_m))
    print("诊断文案覆盖：%d/%d 条 `sema_err(` 调用点被触发（%.0f%%）；"
          "未触发 %d 条，其中 **%d 条已判定为非缺口**（防御/被遮蔽，见 DIAG_KNOWN_DEAD）"
          % (diag_hit, diag_total, 100.0 * diag_hit / max(1, diag_total),
             len(diag_miss), _known))
    if "--diagnostics" in sys.argv:
        _new = [x for x in diag_miss if not diag_known_reason(x[2])]
        _kn = [x for x in diag_miss if diag_known_reason(x[2])]
        print("未触发（**未判定**，行号 + 文案开头）：%d 条%s"
              % (len(_new), "" if _new else " ✓ 无"))
        for n, _c, msg in _new:
            print("  %5d  %s" % (n, msg))
        if _kn:
            print("未触发（**已判定**为非缺口）：%d 条" % len(_kn))
            for n, _c, msg in _kn:
                print("  %5d  %s\n         └ 判定：%s" % (n, msg, diag_known_reason(msg)))
        fams = [("所有权/借用", ("borrow", "move", "moved", "dangle", "own")),
                ("泛型/类型参数", ("type parameter", "generic", "Type argument", "type argument", "constraint")),
                ("接口/继承", ("interface", "override", "extends", "base class", "implements")),
                ("可见性/作用域", ("not visible", "not accessible", "file-local", "namespace", "ambiguous")),
                ("数值/指针", ("numeric", "integer", "pointer", "dereference", "operand")),
                ("标量与转换", ("type mismatch", "conversion", "narrow", "implicit", "assignable")),
                ("枚举", ("enum",)),
                ("注解", ("annotation", "@")),
                ("内存接口", ("memory::", "alloc", "free")),
                ("结构/成员", ("member", "field", "constructor", "method"))]
        print("未触发诊断的族分布（按族计数，一族可重复命中则取首个匹配）：")
        counts = {}
        for _n, _c, msg in diag_miss:
            fam = "其他"
            for name, keys in fams:
                if any(k in msg for k in keys):
                    fam = name
                    break
            counts[fam] = counts.get(fam, 0) + 1
        for fam, cnt in sorted(counts.items(), key=lambda kv: -kv[1]):
            print("  %-14s %d" % (fam, cnt))
        # 收敛提示：清单越短，剩下的越是"成对路径的第二半 / 防御性兜底"，不必每轮重新判断一遍
        print("收敛提示：剩余项多为① 成对路径的第二半（读/写、裸名/限定名、表达式/声明初始化）；"
              "② 防御性兜底（`unexpected expression|statement node`，读码 + 探针支持不可达）；"
              "③ 需 `--lib` 构造的库侧诊断。挑用例时**按行号**取，且先读该分支的到达条件。")
        return 0
    print("未覆盖行（仅列 < 88% 的文件，最多 20 行；`--dead <名>` 可看某文件全量）：")
    for s in sorted(both, key=lambda x: both[x][0]):
        pct, _ex, _tot, dead = both[s]
        dead = sorted(set(dead) & set(suite.get(s, (0.0, 0, 1, []))[3]))
        if pct >= 88.0 or not dead:
            continue
        print("  src/%-10s %.1f%%  未执行 %d 行：%s%s"
              % (s + ".c", pct, len(dead), ", ".join(str(x) for x in dead[:20]),
                 " …" if len(dead) > 20 else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
