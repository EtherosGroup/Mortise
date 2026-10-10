#!/usr/bin/env python3
"""诊断质量扫描：实跑编译器收集诊断，检查「能不能定位」与「说不说怎么改」

硬性检查（失败即退出码 1）：
  - 每条 `sema error` / `parse error` / `lex error` 都必须带 `line <n≥1> col <m≥0>`；
    位置缺失或 `line 0` 都会让人无法定位
软性清单（只报告，不失败）：
  - 消息里没有任何可操作线索（use / add / remove / instead / declare / 需要 / 请 / 规范 …）
  - 消息里出现内部术语（node / NULL / internal / unexpected …）—— 用户读不懂

用法：
    cd compiler && make
    python3 tests/tools/check-diagnostics.py            # 扫 tests/ 全部 .mortise 与 multi 文件清单
    python3 tests/tools/check-diagnostics.py --verbose
"""

import argparse
import glob
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))          # compiler/
# 尊重 Makefile 传入的 `BIN=`（默认仍是普通构建）：否则本目标的执行不计入覆盖率
# （查明，与 check-determinism.py 同源）
_BIN_ENV = os.environ.get("BIN")
BIN = (os.path.join(ROOT, _BIN_ENV) if _BIN_ENV and not os.path.isabs(_BIN_ENV)
       else (_BIN_ENV or os.path.join(ROOT, "build", "mortisec")))

LOC = re.compile(r"^line ([0-9]+) col ([0-9]+):")
ERR = re.compile(r"^(sema|parse|lex) error\b")
# 「可操作」的判据要覆盖提示助手的实际用词：可见性/作用域/导入/歧义/文件局部
# （例如 name_hint 会给 "(a class with this name exists but is not visible here? import its namespace)"）
HINT = re.compile(r"use\b|add\b|remove\b|instead|declare|must\b|requires?\b|expected\b|"
                  r"not visible|file-local|import|namespace|ambiguous|not declared|"
                  r"需要|请|规范|改|建议|提示")
JARGON = re.compile(r"\bnode\b|\bNULL\b|\binternal\b|\bunexpected\b|assert", re.I)
# 级联起点：import / 未知类型 / 未定义名字 一旦出现，后续诊断多半是同一个根因的余波
# 单独编译多文件用例里的某一个文件时尤其明显（比如只编 string_main.mortise 会把
# 库命名空间解析失败之后的诊断全变成 'String' is not a class）
CASCADE = re.compile(r"cannot resolve import|unknown type|undefined identifier|"
                     r"is not visible in this file|unknown namespace")
MAX_SOFT = 15


def run(args):
    try:
        p = subprocess.run(args, capture_output=True, timeout=60, cwd=ROOT)
        return (p.stderr or b"").decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        return ""


def collect_inputs():
    """(命令行参数列表, 说明) 列表：单文件 + multi 的 .files 清单"""
    groups = []
    grouped = set()
    for f in sorted(glob.glob(os.path.join(ROOT, "tests", "**", "*.files"), recursive=True)):
        with open(f, encoding="utf-8") as fh:
            # 每行可以是**空格分隔的多个文件名**（Makefile 用 cat + 词拆分读取），
            # 按行拆会把整行当成一个含空格的文件名 → 那些多文件用例会被静默跳过
            files = []
            for ln in fh:
                if ln.strip().startswith("#"):
                    continue
                files += ln.split()
        if not files:
            continue
        groups.append((files, os.path.relpath(f, ROOT)))
        for x in files:
            grouped.add(os.path.normpath(os.path.join(ROOT, x)))
    out = []
    for f in sorted(glob.glob(os.path.join(ROOT, "tests", "**", "*.mortise"), recursive=True)):
        if "/fuzz/" in f or "/tools/" in f:
            continue
        # 出现在 .files 清单里的文件不单独编译：脱离上下文会制造大量级联噪音
        # （例如只编 string_main.mortise 时库命名空间解析失败，后面全变成 'String' is not a class）
        if os.path.normpath(f) in grouped:
            continue
        out.append(([os.path.relpath(f, ROOT)], os.path.relpath(f, ROOT)))
    return out + groups


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    if not os.path.exists(BIN):
        print(f"缺少编译器 {BIN}（先 cd compiler && make）")
        return 2

    inputs = collect_inputs()
    total, bad, vague, jargon, cascaded = 0, [], {}, {}, 0
    for files, label in inputs:
        err = run([BIN, "--check"] + files)
        seen_cascade = False
        for line in err.splitlines():
            if not ERR.match(line):
                continue
            total += 1
            rest = line.split(":", 1)[1] if ":" in line else line
            m = LOC.match(rest.lstrip())
            if not m or int(m.group(1)) < 1:
                bad.append(f"{label}: 缺位置 → {line[:100]}")
                continue
            msg = rest.lstrip()[m.end():].strip()
            if CASCADE.search(msg):
                seen_cascade = True
            elif seen_cascade:
                cascaded += 1
                continue                       # 同一根因的余波，不计入文案评估
            if not HINT.search(msg):
                vague[msg] = vague.get(msg, 0) + 1
            if JARGON.search(msg):
                jargon[msg] = jargon.get(msg, 0) + 1

    print(f"扫描 {len(inputs)} 个输入：共 {total} 条诊断（sema/parse/lex）")
    print(f"  缺位置 / line 0：{len(bad)}")
    print(f"  无可操作线索：{len(vague)} 种")
    print(f"  含内部术语：{len(jargon)} 种")
    print(f"  判定为级联（同一根因余波，不计入文案评估）：{cascaded} 条")
    if bad:
        print("\n需处理（位置）：")
        for b in bad:
            print(f"- {b}")
    if vague:
        print(f"\n无可操作线索（软性，只列前 {MAX_SOFT} 种；本项目文案本就简短，仅供人工判断）：")
        for m, n in sorted(vague.items(), key=lambda x: -x[1])[:MAX_SOFT]:
            print(f"- {n}× {m}")
    if jargon:
        print("\n内部术语（软性）：")
        for m, n in sorted(jargon.items(), key=lambda x: -x[1]):
            print(f"- {n}× {m}")
    if args.verbose:
        print("\n全部输入：")
        for _, label in inputs:
            print(f"- {label}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
