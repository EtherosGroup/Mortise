#!/usr/bin/env python3
"""文档漂移检查：源码/构建/交接文档与 README、docs 之间必须一致

检查项（都是"改一边忘另一边"的高发处）：
  1. Makefile `test:` 里的每个 target 都要在 `compiler/README.md` 里出现 ——
     新增回归 target 却忘了写进 README 是常态
  2. 编译器认识的选项（从 `src/main.c` 的 `strcmp(a, "--…")` 解析）必须
     ① 出现在 usage 文本里，② 出现在 README 里 —— 选项加了、文档没加同样高发
  3. `docs/*.md` 与 README 里提到的 `--选项` 都必须是编译器真实认识的 ——
     防止文档在讲一个不存在的开关
  4. README/文档里写的 `check-asan` 输入数必须与 基线行一致 ——
     这个数字每轮都在变，最容易写死

退出码：0 一致；1 有漂移（打印每处不一致）
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
README = os.path.join(ROOT, "README.md")
MAKEFILE = os.path.join(ROOT, "Makefile")
MAIN_C = os.path.join(ROOT, "src", "main.c")
 = os.path.join
DOCS = os.path.join(os.path.dirname(ROOT), "docs")

# 别的工具自己的开关（不是编译器的）：文档里出现属正常
# docs/tools/check-examples.mjs --two-paths/--report；tests/fuzz/* --deep/--count/--seed/--keep；
# tests/tools/check-asm-parity.py --harness/--asan；mutate_lib.py --base/--check-only
TOOL_FLAGS = {"--two-paths", "--report", "--deep", "--count", "--seed", "--keep", "--jobs", "--timeout",
              "--harness", "--asan", "--base", "--check-only", "--dead", "--help"}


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
    """usage() 函数体原文 —— 按整段判断，单横线选项（`-o`/`-h`）也算"""
    src = read(MAIN_C)
    m = re.search(r"static void usage\(.*?\n\}", src, re.S)
    return m.group(0) if m else ""


def baseline_counts():
    txt = read
    m = re.search(r"当前基线：`(\d+) PASS[^`]*`（\+ `check-asan` (\d+) 输入", txt)
    if not m:
        m = re.search(r"当前基线：`(\d+) PASS.*?check-asan\D+(\d+)", txt, re.S)
    if not m:
        return None, None
    return int(m.group(1)), int(m.group(2))


def main():
    bad = []
    rd = read(README)
    flags = known_flags()

    # 1. Makefile 的 test: 目标都要在 README 里
    mk = read(MAKEFILE)
    m = re.search(r"^test:\s*(.*)$", mk, re.M)
    targets = m.group(1).split() if m else []
    for t in targets:
        if t not in rd:
            bad.append("Makefile 的 `make test` 成员 `%s` 未出现在 compiler/README.md" % t)

    # 2. 选项：usage 文本与 README 都要有
    ut = usage_text()
    for f in sorted(flags):
        if f not in ut:
            bad.append("选项 %s 未出现在 usage() 文本里" % f)
        if f not in rd:
            bad.append("选项 %s 未出现在 compiler/README.md 里" % f)

    # 3. docs/*.md 提到的选项必须真实存在（README 同样）；别的工具的开关用白名单放行
    checkfiles = [README] + ([os.path.join(DOCS, f) for f in sorted(os.listdir(DOCS))
                              if f.endswith(".md")] if os.path.isdir(DOCS) else [])
    for p in checkfiles:
        txt = read(p)
        for f in sorted(set(re.findall(r"(?<![\w-])--[a-z][a-z-]+", txt))):
            if f not in flags and f not in TOOL_FLAGS:
                bad.append("%s 提到不存在的选项 %s" % (os.path.relpath(p, os.path.dirname(ROOT)), f))

    # 4. check-asan 输入数与 PASS 数要与 基线一致
    n_pass, n_asan = baseline_counts()
    if n_asan is not None:
        for p in checkfiles:
            txt = read(p)
            for mt in re.finditer(r"check-asan[^\n]*?(\d+)\s*个输入", txt):
                if int(mt.group(1)) != n_asan:
                    bad.append("%s 写的 check-asan 输入数 %s ≠ 基线 %d"
                               % (os.path.relpath(p, os.path.dirname(ROOT)), mt.group(1), n_asan))
            for mt in re.finditer(r"当前\s*(\d+)\s*PASS", txt):
                if n_pass is not None and int(mt.group(1)) != n_pass:
                    bad.append("%s 写的 PASS 数 %s ≠ 基线 %d"
                               % (os.path.relpath(p, os.path.dirname(ROOT)), mt.group(1), n_pass))

    # 5. tests/ 下的每个目录都要在 README 里出现（新增夹具目录常常忘了写）
    tdir = os.path.join(ROOT, "tests")
    dirs = []
    if os.path.isdir(tdir):
        dirs = sorted(d for d in os.listdir(tdir) if os.path.isdir(os.path.join(tdir, d)))
        for d in dirs:
            if ("tests/%s/" % d) not in rd:
                bad.append("tests/%s/ 未出现在 compiler/README.md" % d)

    for b in bad:
        print("★", b)
    print("文档同步：%d 个 test 目标、%d 个选项、%d 个文件、%d 个夹具目录已核对，漂移 %d 处"
          % (len(targets), len(flags), len(checkfiles), len(dirs), len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
