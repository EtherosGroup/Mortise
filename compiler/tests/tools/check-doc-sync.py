#!/usr/bin/env python3
"""文档漂移检查：源码 / 构建 / 交接文档与 README、docs 一致

检查项：
  1 Makefile `test:` 的每个 target 出现在 `compiler/README.md` 里
  2 编译器选项（`src/main.c` 的 `strcmp(a, "--…")`）出现在 usage 文本与 README 里
  3 `docs/*.md` 与 README 提到的 `--选项` 是编译器真实认识的选项
  4 PASS 基线彼此一致；check-asan 输入数不写死 —— 按 Makefile `check-asan` 的
    循环口径现场推导（Makefile 的语料循环变了也报漂移），文档里写死数字且与
    当前语料不符即报漂移

退出码：0 一致；1 有漂移（逐个打印）
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
README = os.path.join(ROOT, "README.md")
MAKEFILE = os.path.join(ROOT, "Makefile")
MAIN_C = os.path.join(ROOT, "src", "main.c")
DOCS = os.path.join(os.path.dirname(ROOT), "docs")

# 其他工具的开关（非编译器）：docs/tools/check-examples.mjs --two-paths/--report
# tests/fuzz/* --deep/--count/--seed/--keep；tests/tools/check-asm-parity.py --harness/--asan
# mutate_lib.py --base/--check-only；docs/13 的 --library / --impl / --inventory 为自持对拍
# （selfhost-*.py）的开关：--mode / --impl-icf / --impl-opt / --all-supported / --only /
# --dump / --summary（libmeta 原型模式）；--default（selfhost-obj-diff.py）；
# --corpus / --allow-oracle-weak-ub（selfhost-shared-diff.py、selfhost-debug-diff.py）；
# --quick / --full / --jobs / --only / --list（selfhost-all.sh 统一回归入口）；
# --features / --variant / --limit / --oracle / --selfhost / --json（selfhost-selfcompile.py
# 阶段 D 就绪度探针）；--impl / --compiler / --limit / --verbose（selfhost-stdlib-warnings.py
# 的 --stdlib / --stdlib-exclude 对拍）；--inventory / --only / --stdlib / --timeout / --keep
# 已在上面或为主编译器选项
TOOL_FLAGS = {"--two-paths", "--report", "--deep", "--count", "--seed", "--keep", "--jobs", "--timeout",
              "--harness", "--asan", "--base", "--check-only", "--dead", "--help", "--library",
              "--impl", "--inventory", "--mode", "--impl-icf", "--impl-opt", "--all-supported",
              "--only", "--dump", "--summary", "--default", "--corpus", "--allow-oracle-weak-ub",
              "--quick", "--full", "--list", "--features", "--variant", "--limit", "--oracle",
              "--selfhost", "--json", "--verbose", "--compiler"}


def read(p):
    with open(p, encoding="utf-8") as fh:
        return fh.read()


def known_flags():
    src = read(MAIN_C)
    flags = set(re.findall(r'strcmp\(a,\s*"(--[a-z-]+)"\)', src))
    if re.search(r'strcmp\(a,\s*"-o"\)', src):
        flags.add("-o")
    if re.search(r'strcmp\(a,\s*"-h"\)', src):
        flags.add("-h")
    return flags


def usage_text():
    """usage() 函数体原文（按整段判断，含 -o / -h）"""
    src = read(MAIN_C)
    m = re.search(r"static void usage\(.*?\n\}", src, re.S)
    return m.group(0) if m else ""


def baseline_pass_count():
    """README 里的权威 PASS 基线（当前 <N> PASS）"""
    txt = read(README)
    m = re.search(r"当前\s*(\d+)\s*PASS", txt)
    return int(m.group(1)) if m else None


def asan_input_count():
    """按 Makefile `check-asan` 的循环口径现场推导 ASan 语料输入数。

    与 check-asan 的 6 个 for 循环一一对应：
      tests/codegen|sema|bounds|lib 的 *.mortise 各 2 次（--emit、--elf；deep_nesting_3000 跳过）
      tests/multi/*.files 各 1 次
      tests/stdlib/*.files（有同名 .exit）各 2 次
      tests/lib/*.mortise 各 1 次（--obj）
      build/asan-lib 的 *.o + *.so 各 1 次（数量由 tests/lib/*.mortise 推出）
      tests/asm/*.s 各 1 次
    Makefile 的语料循环形态变了（找不到这些 glob）时返回 None，由调用方报漂移。
    """
    mk = read(MAKEFILE)
    m = re.search(r"^check-asan:[ \t]*(.*?)(?=^[^ \t])", mk, re.M | re.S)
    if not m:
        return None
    recipe = m.group(1)
    required = ("tests/codegen/*.mortise", "tests/sema/*.mortise",
                "tests/bounds/*.mortise", "tests/lib/*.mortise",
                "tests/multi/*.files", "tests/stdlib/*.files", "tests/asm/*.s")
    for pat in required:
        if pat not in recipe:
            return None

    def glob_files(pat):
        return sorted(glob.glob(os.path.join(ROOT, pat)))

    front = (glob_files("tests/codegen/*.mortise") + glob_files("tests/sema/*.mortise")
             + glob_files("tests/bounds/*.mortise") + glob_files("tests/lib/*.mortise"))
    front = [f for f in front if not f.endswith("/deep_nesting_3000.mortise")]
    n_multi = len(glob_files("tests/multi/*.files"))
    n_stdlib = len([f for f in glob_files("tests/stdlib/*.files")
                    if os.path.exists(f[:-len(".files")] + ".exit")])
    n_lib = len(glob_files("tests/lib/*.mortise"))
    n_asm = len(glob_files("tests/asm/*.s"))
    return 2 * len(front) + n_multi + 2 * n_stdlib + n_lib + 2 * n_lib + n_asm


def main():
    bad = []
    rd = read(README)
    flags = known_flags()

    # 1. `test:` 的每个目标出现在 README
    mk = read(MAKEFILE)
    m = re.search(r"^test:\s*(.*)$", mk, re.M)
    targets = m.group(1).split() if m else []
    for t in targets:
        if t not in rd:
            bad.append("Makefile 的 `make test` 成员 `%s` 未出现在 compiler/README.md" % t)

    # 2. 选项：usage 文本与 README 各一份
    ut = usage_text()
    for f in sorted(flags):
        if f not in ut:
            bad.append("选项 %s 未出现在 usage() 文本里" % f)
        if f not in rd:
            bad.append("选项 %s 未出现在 compiler/README.md 里" % f)

    # 3. docs/*.md 与 README 提到的选项须真实存在（其他工具的开关走白名单）
    checkfiles = [README] + ([os.path.join(DOCS, f) for f in sorted(os.listdir(DOCS))
                              if f.endswith(".md")] if os.path.isdir(DOCS) else [])
    for p in checkfiles:
        txt = read(p)
        for f in sorted(set(re.findall(r"(?<![\w-])--[a-z][a-z-]+", txt))):
            if f not in flags and f not in TOOL_FLAGS:
                bad.append("%s 提到不存在的选项 %s" % (os.path.relpath(p, os.path.dirname(ROOT)), f))

    # 4. 基线数字：PASS 数对齐 README；check-asan 输入数由语料现场推导，文档不写死
    n_pass = baseline_pass_count()
    n_asan = asan_input_count()
    if n_asan is None:
        bad.append("Makefile check-asan 的语料循环形态变了，无法按 glob 推导输入数"
                   "（请同步 tests/tools/check-doc-sync.py 的 asan_input_count）")
    for p in checkfiles:
        txt = read(p)
        rel = os.path.relpath(p, os.path.dirname(ROOT))
        if n_pass is not None:
            for mt in re.finditer(r"当前\s*(\d+)\s*PASS", txt):
                if int(mt.group(1)) != n_pass:
                    bad.append("%s 写的 PASS 数 %s ≠ README 基线 %d" % (rel, mt.group(1), n_pass))
        if n_asan is not None:
            for mt in re.finditer(r"check-asan[^\n]*?(\d+)\s*个输入", txt):
                if int(mt.group(1)) != n_asan:
                    bad.append("%s 写死 check-asan 输入数 %s，当前语料 %d 个输入"
                               "（请改写为「输入数由语料决定」，不要写死数字）"
                               % (rel, mt.group(1), n_asan))

    # 5. tests/ 下每个目录出现在 README
    tdir = os.path.join(ROOT, "tests")
    dirs = []
    if os.path.isdir(tdir):
        dirs = sorted(d for d in os.listdir(tdir) if os.path.isdir(os.path.join(tdir, d)))
        for d in dirs:
            if ("tests/%s/" % d) not in rd:
                bad.append("tests/%s/ 未出现在 compiler/README.md" % d)

    for b in bad:
        print("★", b)
    print("文档同步：%d 个 test 目标、%d 个选项、%d 个文件、%d 个夹具目录已核对，"
          "check-asan 语料 %s 个输入（按 glob 推导），漂移 %d 处"
          % (len(targets), len(flags), len(checkfiles), len(dirs),
             n_asan if n_asan is not None else "?", len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
