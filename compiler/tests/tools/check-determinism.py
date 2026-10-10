#!/usr/bin/env python3
"""可复现性扫描：同一输入必须产出**逐字节一致**的输出

非确定性缺陷不崩、不报错，但会让构建不可复现、缓存失效、diff 噪声不断。三件事：
  1 重复稳定：同一命令行连跑两次，stdout/stderr/退出码/ELF 字节必须完全一致
  2 环境稳定：换 TZ / LANG / LC_ALL / COLUMNS 后输出必须一致
  3 环境痕迹：输出里不应出现**绝对路径**、时间戳、裸指针地址
    —— 一律用**相对路径**调用（cwd=仓库根），这样输入自身带来的路径是相对路径；
    输出里再出现绝对路径就只可能是编译器的安装路径或环境泄漏
    元数据里的 `unit <路径>` 是**按调用时给出的路径原样记录**的（设计如此，用于跨单元诊断），
    所以同一文件用相对/绝对路径编译出的对象字节不同，构建想逐字节一致就得固定调用形式

用法：
    cd compiler && make            # 先出 build/mortisec（用普通构建，才是用户实际用的）
    python3 tests/tools/check-determinism.py                 # 扫 tests/ 全部 .mortise
    python3 tests/tools/check-determinism.py --files tests/codegen
"""

import argparse
import glob
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))          # compiler/
REPO = os.path.abspath(os.path.join(ROOT, ".."))
# 尊重 Makefile 传入的 `BIN=`：默认仍是普通构建（用户实际用的那个），
# 但 `make test BIN=build/mortisec-cov`（覆盖率工具就是这样跑的）下会改用插桩版，
# 本目标的执行**不计入覆盖率**（查明：硬编码会让工具漏计）
_BIN_ENV = os.environ.get("BIN")
BIN = (os.path.join(ROOT, _BIN_ENV) if _BIN_ENV and not os.path.isabs(_BIN_ENV)
       else (_BIN_ENV or os.path.join(ROOT, "build", "mortisec")))
WORK = "/tmp/mortise-determinism"

# 输出里出现这些就是环境痕迹（默认路径来自本机工作区）
TRACE = [REPO, os.path.expanduser("~"), "/tmp/mortise"]
HEXPTR = re.compile(rb"0x[0-9a-f]{9,}")                          # 裸指针地址
STAMP = re.compile(rb"20\d\d-\d\d-\d\d|\d\d:\d\d:\d\d")

ENVS = [
    {},                                                          # 默认
    {"TZ": "UTC"},
    {"TZ": "America/New_York", "LANG": "C", "LC_ALL": "C"},
    {"LANG": "zh_CN.UTF-8", "LC_ALL": "zh_CN.UTF-8", "COLUMNS": "40"},
]


def run(args, extra_env=None):
    env = dict(os.environ)
    env.update(extra_env or {})
    p = subprocess.run(args, capture_output=True, env=env, timeout=60, cwd=REPO)
    return p.returncode, p.stdout, p.stderr


def check_file(path, emit_out, elf_out):
    """返回问题列表；每项是一句说明"""
    problems = []
    rel = os.path.relpath(path, REPO)     # 相对调用：输入带来的路径就是相对路径

    # 1) 重复稳定（--emit 到 stdout）
    a = run([BIN, "--emit", rel])
    b = run([BIN, "--emit", rel])
    if a != b:
        problems.append(f"{rel}: --emit 两次运行不一致（stdout/stderr/退出码）")
    # 2) 环境稳定
    for extra in ENVS[1:]:
        c = run([BIN, "--emit", rel], extra)
        if c != a:
            problems.append(f"{rel}: --emit 在环境 {extra} 下与默认环境不一致")
    # 3) 环境痕迹（只看成功输出，报错里的路径是文档化的既有行为）
    if a[0] == 0:
        for what in TRACE:
            if what.encode() in a[1]:
                problems.append(f"{rel}: --emit 输出里出现环境路径 {what}")
        if HEXPTR.search(a[1]):
            problems.append(f"{rel}: --emit 输出里出现裸指针地址")
        if STAMP.search(a[1]):
            problems.append(f"{rel}: --emit 输出里出现时间戳")

    # 4) --elf 的产物字节必须一致（含错误输出）
    def elf_bytes():
        try:
            with open(elf_out, "rb") as fh:
                return fh.read()
        except FileNotFoundError:      # 编译失败时不产物，属正常
            return b""

    e1 = run([BIN, "--elf", rel, "-o", elf_out])
    bytes1 = elf_bytes()
    e2 = run([BIN, "--elf", rel, "-o", elf_out])
    bytes2 = elf_bytes()
    if e1 != e2 or bytes1 != bytes2:
        problems.append(f"{rel}: --elf 两次运行产物或诊断不一致")
    for extra in (ENVS[2],):
        e3 = run([BIN, "--elf", rel, "-o", elf_out], extra)
        bytes3 = elf_bytes()
        if e3 != e1 or bytes3 != bytes1:
            problems.append(f"{rel}: --elf 在环境 {extra} 下与默认环境不一致")
    return problems, (a[0] == 0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--files", action="append", help="只扫这些目录/文件（可重复）")
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    if not os.path.exists(BIN):
        print(f"缺少编译器 {BIN}（先 cd compiler && make）")
        return 2
    os.makedirs(WORK, exist_ok=True)
    roots = args.files or [os.path.join(ROOT, "tests")]
    corpus = []
    for r in roots:
        r = r if os.path.isabs(r) else os.path.join(ROOT, r)
        if os.path.isfile(r):
            corpus.append(r)
        else:
            corpus += glob.glob(os.path.join(r, "**", "*.mortise"), recursive=True)
    corpus = sorted(set(corpus))
    if args.limit:
        corpus = corpus[:args.limit]
    if not corpus:
        print("语料为空")
        return 2

    t0 = time.time()
    bad, ok_compiled = [], 0
    for i, path in enumerate(corpus):
        probs, compiled = check_file(path, os.path.join(WORK, "out.s"), os.path.join(WORK, "out.elf"))
        ok_compiled += 1 if compiled else 0
        bad += probs
        if (i + 1) % 100 == 0:
            print(f"  ... {i + 1}/{len(corpus)}（{time.time() - t0:.0f}s，问题 {len(bad)}）", flush=True)

    print(f"\n扫描 {len(corpus)} 个输入（{time.time() - t0:.0f}s）：其中 {ok_compiled} 个编译通过")
    if bad:
        print("\n需处理：")
        for b in bad:
            print(f"- {b}")
        return 1
    print("可复现性：全部一致（重复运行 / 环境变化 / 无环境痕迹）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
