#!/usr/bin/env python3
"""数组写进字段的所有权移交回归（sema + 运行期）

覆盖：
  - 移交后读源变量：`use of moved value` 诊断（码生置字段掩码并清源槽）
  - 先取长度再移交：`--check` 通过
  - 数组形参写进字段是借用视图：赋值后形参可读
  - 正例 `--elf` 运行：字段拿到块、退出码 0
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.environ.get("MORTISEC") or os.path.join(ROOT, "build", "mortisec")

PRELUDE = (
    "class Node { char[] s1; s32 ival; }\n"
    "s32 slen(char[] s) { s32 n = 0; while (s[n] != 0) { n = n + 1; } return n; }\n"
    "char[] mk(s32 k) {\n"
    "    char[] out = new char[k + 1];\n"
    "    out[0] = 'a'; out[1] = 0;\n"
    "    return out;\n"
    "}\n"
)


def run(args):
    return subprocess.run(args, capture_output=True, text=True)


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-own-array-field-")
    bad = 0

    def report(ok, label, detail=""):
        nonlocal bad
        if ok:
            print("PASS(own-array-field): " + label)
        else:
            bad += 1
            print("FAIL(own-array-field): " + label + (("：" + detail) if detail else ""))

    def source(name, body):
        path = os.path.join(tmp, name)
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(PRELUDE + body)
        return path

    moved_src = source("moved_use_after.mortise", (
        "void main() {\n"
        "    char[] a = mk(3);\n"
        "    Node n = new Node();\n"
        "    n.s1 = a;\n"
        "    n.ival = slen(a);\n"
        "}\n"
    ))
    p = run([BIN, "--check", moved_src])
    report(p.returncode == 1 and "use of moved value 'a'" in p.stderr
           and "semantic check failed" in p.stderr,
           "移交后读源变量报 use of moved value",
           "rc=%d stderr=%r" % (p.returncode, p.stderr[-200:]))

    moved_ok_src = source("moved_ok.mortise", (
        "void main() {\n"
        "    char[] a = mk(3);\n"
        "    s32 len = slen(a);\n"
        "    Node n = new Node();\n"
        "    n.s1 = a;\n"
        "    n.ival = len;\n"
        "}\n"
    ))
    p = run([BIN, "--check", moved_ok_src])
    report(p.returncode == 0 and "semantic check passed" in p.stdout,
           "移交前取长度：--check 通过",
           "rc=%d stderr=%r" % (p.returncode, p.stderr[-200:]))

    view_src = source("param_view.mortise", (
        "void fill(char[] v) {\n"
        "    Node n = new Node();\n"
        "    n.s1 = v;\n"
        "    n.ival = slen(v);\n"
        "}\n"
        "void main() { }\n"
    ))
    p = run([BIN, "--check", view_src])
    report(p.returncode == 0 and "semantic check passed" in p.stdout,
           "数组形参写进字段后仍可读（借用视图）",
           "rc=%d stderr=%r" % (p.returncode, p.stderr[-200:]))

    run_src = source("moved_run.mortise", (
        "s32 main() {\n"
        "    char[] a = mk(3);\n"
        "    s32 len = slen(a);\n"
        "    Node n = new Node();\n"
        "    n.s1 = a;\n"
        "    n.ival = len;\n"
        "    if (n.ival != 1) { return 1; }\n"
        "    if (slen(n.s1) != 1) { return 2; }\n"
        "    return 0;\n"
        "}\n"
    ))
    elf = os.path.join(tmp, "moved_run.elf")
    c = run([BIN, "--elf", run_src, "-o", elf])
    if c.returncode != 0 or not os.path.exists(elf):
        report(False, "正例 --elf 运行退出码 0", "compile rc=%d stderr=%r" % (c.returncode, c.stderr[-200:]))
    else:
        p = run([elf])
        report(p.returncode == 0, "正例 --elf 运行退出码 0", "run rc=%d" % p.returncode)

    shutil.rmtree(tmp, ignore_errors=True)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
