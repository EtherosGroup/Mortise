#!/usr/bin/env python3
"""构造 `.lib` 依赖链夹具（`--shared` 产物），用于测试 `dep` 传递解析的边界

用法：python3 tests/tools/lib_chain.py --chain <层数> <输出目录>
      python3 tests/tools/lib_chain.py --circular <输出目录>

- `--chain N`：生成 N 个库 l0..l(N-1)，每个导入上一层并调用其函数（于是元数据里有
  `dep chain.l<k>.l<k>`）。打印顶层库路径（供 Makefile 断言用）
- `--circular`：先建 A（无依赖）、再建 B（依赖 A），最后尝试用 B 重建 A
  （A 源码导入 B）——本语言**拒绝**这种自引用：加载 B 会连带加载它依赖的 A，
  A 的导出 `f` 与源码里重新声明的 `f` 同名 ⇒ `duplicate declaration`
  该模式只验证"循环无法被构造出来"，退出码 0/1 表示是否被拒
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
_BIN_ENV = os.environ.get("BIN")
BIN = (os.path.join(ROOT, _BIN_ENV) if _BIN_ENV and not os.path.isabs(_BIN_ENV)
       else (_BIN_ENV or os.path.join(ROOT, "build", "mortisec")))


def run(args):
    return subprocess.run(args, capture_output=True, text=True)


def write(path, text):
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def build_chain(n, outdir):
    os.makedirs(outdir, exist_ok=True)
    for i in range(n):
        src = os.path.join(outdir, "l%d.mortise" % i)
        lib = os.path.join(outdir, "l%d.lib" % i)
        if i == 0:
            write(src, "package chain.l0;\nlibrary namespace l0;\n"
                       "public s32 f0() { return 0; }\n")
            r = run([BIN, "--shared", src, "-o", lib])
        else:
            p = i - 1
            write(src, "package chain.l%d;\nlibrary namespace l%d;\n"
                       "import chain.l%d.l%d::*;\n"
                       "public s32 f%d() { return f%d() + 1; }\n"
                       % (i, i, p, p, i, p))
            r = run([BIN, "--shared", "--lib", os.path.join(outdir, "l%d.lib" % p),
                     src, "-o", lib])
        if r.returncode != 0:
            sys.stderr.write("build l%d failed: %s\n" % (i, r.stderr.strip()))
            return 1
    print(os.path.join(outdir, "l%d.lib" % (n - 1)))
    return 0


def build_circular(outdir):
    os.makedirs(outdir, exist_ok=True)
    a = os.path.join(outdir, "A.mortise")
    alib = os.path.join(outdir, "A.lib")
    b = os.path.join(outdir, "B.mortise")
    blib = os.path.join(outdir, "B.lib")
    write(a, "package cyc.aa;\nlibrary namespace aa;\n"
             "public s32 f() { return 1; }\n")
    if run([BIN, "--shared", a, "-o", alib]).returncode != 0:
        sys.stderr.write("build A failed\n"); return 1
    write(b, "package cyc.bb;\nlibrary namespace bb;\n"
             "import cyc.aa.aa::*;\npublic s32 g() { return f() + 1; }\n")
    if run([BIN, "--shared", "--lib", alib, b, "-o", blib]).returncode != 0:
        sys.stderr.write("build B failed\n"); return 1
    # 尝试用「依赖 B」的源码重建 A：应被拒（自引用链无法构造）
    write(a, "package cyc.aa;\nlibrary namespace aa;\n"
             "import cyc.bb.bb::*;\npublic s32 f() { return g() - 1; }\n")
    r = run([BIN, "--shared", "--lib", blib, a, "-o", alib])
    return 0 if r.returncode != 0 else 2


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--chain", type=int)
    ap.add_argument("--circular", action="store_true")
    ap.add_argument("dir")
    ns = ap.parse_args()
    if ns.chain:
        return build_chain(ns.chain, ns.dir)
    if ns.circular:
        return build_circular(ns.dir)
    ap.error("need --chain N or --circular")
    return 2


if __name__ == "__main__":
    sys.exit(main())
