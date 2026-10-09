#!/usr/bin/env python3
"""变异健壮性扫描：对 tests/ 里的 Mortise 语料做随机变异，交给 **ASan 构建**跑

只关心「编译器不该有的行为」：
  - 信号退出（SIGSEGV/SIGABRT/SIGBUS…，退出码 ≥ 128 或负数）
  - sanitizer / UBSan 报告
  - 超时（默认 10 秒）
编译错误、语义错误、正常的非零退出都是**期望结果**，不算失败

用法：
    cd compiler && make check-asan            # 先出 build/mortisec-asan
    python3 tests/fuzz/mutate.py --count 4000 --seed 20261009
    python3 tests/fuzz/mutate.py --count 200 --jobs 8 --keep /tmp/fuzz-fail

失败输入会写到 --keep 目录（默认 /tmp/mortise-fuzz），脚本退出码 1 表示发现了问题
"""

import argparse
import glob
import os
import random
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
MORTISEC = os.path.join(ROOT, "build", "mortisec-asan")

# 与 `make check-asan` 一致：编译器按 arena 设计从不释放 AST，泄漏检测只会产生噪音；
# 关掉之后剩下的才是真正要抓的内存错误
SAN_ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=0",
               UBSAN_OPTIONS="halt_on_error=0")

KEYWORDS = ["class", "interface", "abstract", "enum", "final", "extends", "implements",
            "override", "transform", "from", "namespace", "import", "library", "self",
            "public", "private", "protected", "new", "return", "if", "else", "while",
            "for", "foreach", "switch", "case", "break", "continue", "throw", "try",
            "catch", "finally", "construct", "final", "T", "s32", "f64", "char"]

PUNCT = ["{", "}", "(", ")", "[", "]", ";", ",", ":", "::", ".", "<", ">", "=", "+",
         "-", "*", "/", "&", "|", "!", "?", "%", "^", "~", "@", "\"", "'"]


BODY_HINTS = (";", "=", "return", "if", "while", "for", "this.", "new ")


def pick_body_line(lines, rnd):
    """挑一行「像是语句」的行（活得越久压得越深）。挑不到返回 -1"""
    cands = [i for i, l in enumerate(lines)
             if l.strip() and not l.strip().startswith(("package", "namespace", "import", "library"))
             and any(h in l for h in BODY_HINTS)]
    return rnd.choice(cands) if cands else -1


def mutate_deep(text, rnd):
    """温和变异：只动函数体里的语句（删/复制/换标识符/换字面量），更容易进到 sema / codegen"""
    lines = text.split("\n")
    i = pick_body_line(lines, rnd)
    if i < 0:
        return mutate(text, rnd)
    kind = rnd.choice(["del_stmt", "dup_stmt", "rename_ident", "swap_oper", "drop_paren", "lit"])
    if kind == "del_stmt":
        del lines[i]
    elif kind == "dup_stmt":
        lines.insert(i, lines[i])
    elif kind == "rename_ident":
        lines[i] = lines[i].replace("this.", "thiz.", 1) if "this." in lines[i] else "if (1) { " + lines[i].strip() + " }"
    elif kind == "swap_oper":
        for a, b in (("==", "!="), ("+", "-"), ("<", ">"), ("*", "/")):
            if a in lines[i]:
                lines[i] = lines[i].replace(a, b, 1)
                break
    elif kind == "drop_paren":
        j = lines[i].find("(")
        if j >= 0:
            k = lines[i].find(")", j)
            if k > j:
                lines[i] = lines[i][:j] + lines[i][k:]
    elif kind == "lit":
        lines[i] = lines[i].replace("0", "999999999999999999999", 1)
    return "\n".join(lines), "deep:" + kind


def mutate(text, rnd):
    """返回 (变异后的文本, 变异种类名)"""
    if not text:
        return text, "empty"
    kind = rnd.choice(["drop_line", "dup_line", "truncate", "drop_char", "swap_lines",
                       "swap_tokens", "add_punct", "dup_slice", "drop_brace", "bigpunct"])
    lines = text.split("\n")

    if kind == "drop_line" and len(lines) > 1:
        del lines[rnd.randrange(len(lines))]
    elif kind == "dup_line" and lines:
        i = rnd.randrange(len(lines))
        lines.insert(i, lines[i])
    elif kind == "truncate":
        cut = rnd.randrange(1, len(text) + 1)
        # 故意允许切在 UTF-8 序列中间：源码路径也必须安全
        text = text[:cut]
        return text, kind
    elif kind == "drop_char":
        i = rnd.randrange(len(text))
        text = text[:i] + text[i + 1:]
        return text, kind
    elif kind == "swap_lines" and len(lines) > 1:
        i = rnd.randrange(len(lines) - 1)
        lines[i], lines[i + 1] = lines[i + 1], lines[i]
    elif kind == "swap_tokens":
        toks = text.split(" ")
        if len(toks) > 1:
            i = rnd.randrange(len(toks) - 1)
            toks[i], toks[i + 1] = toks[i + 1], toks[i]
            text = " ".join(toks)
            return text, kind
    elif kind == "add_punct":
        i = rnd.randrange(len(text) + 1)
        text = text[:i] + rnd.choice(PUNCT) + text[i:]
        return text, kind
    elif kind == "bigpunct":
        i = rnd.randrange(len(text) + 1)
        text = text[:i] + rnd.choice(PUNCT) * rnd.randrange(2, 40) + text[i:]
        return text, kind
    elif kind == "dup_slice" and len(text) > 8:
        a = rnd.randrange(len(text) - 4)
        b = min(len(text), a + rnd.randrange(1, 40))
        text = text[:a] + text[a:b] + text[a:]
        return text, kind
    elif kind == "drop_brace":
        for _ in range(8):
            i = rnd.randrange(len(text))
            if text[i] in "{}()[]":
                text = text[:i] + text[i + 1:]
                return text, kind
        return text, "drop_brace(none)"
    return "\n".join(lines), kind


def run_one(path, elf_out, timeout):
    """返回 (状态, 说明)。状态 ∈ ok / crash / timeout / sanitizer"""
    for args, tag in ([[MORTISEC, "--check", path], "check"],
                      [[MORTISEC, "--elf", path, "-o", elf_out], "elf"]):
        try:
            p = subprocess.run(args, capture_output=True, timeout=timeout, env=SAN_ENV)
        except subprocess.TimeoutExpired:
            return "timeout", tag
        err = (p.stderr or b"").decode("utf-8", "replace")
        if "AddressSanitizer" in err or "runtime error:" in err:
            return "sanitizer", f"{tag}: {err.strip().splitlines()[0][:120]}"
        if p.returncode < 0 or p.returncode >= 128:
            return "crash", f"{tag}: 退出码 {p.returncode} {err.strip().splitlines()[:1]}"
        if p.returncode != 0:
            return "ok", tag        # 编译/语义报错是期望结果
    return "ok", "both"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--count", type=int, default=2000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--timeout", type=float, default=10.0)
    ap.add_argument("--keep", default="/tmp/mortise-fuzz")
    ap.add_argument("--corpus", default=os.path.join(ROOT, "tests"))
    ap.add_argument("--deep", action="store_true", help="温和变异：只改函数体语句，压 sema/codegen")
    args = ap.parse_args()

    if not os.path.exists(MORTISEC):
        print(f"缺少 ASan 构建 {MORTISEC}（先 cd compiler && make check-asan）")
        return 2
    corpus = sorted(glob.glob(os.path.join(args.corpus, "**", "*.mortise"), recursive=True))
    if not corpus:
        print(f"语料为空：{args.corpus}")
        return 2
    os.makedirs(args.keep, exist_ok=True)

    rnd = random.Random(args.seed)
    reached_elf = 0
    bad = []
    kinds = {}
    t0 = time.time()
    for n in range(args.count):
        base = rnd.choice(corpus)
        with open(base, encoding="utf-8", errors="replace") as fh:
            text = fh.read()
        mutated, kind = mutate_deep(text, rnd) if args.deep else mutate(text, rnd)
        kinds[kind] = kinds.get(kind, 0) + 1
        path = os.path.join(args.keep, "case.mortise")
        with open(path, "w", encoding="utf-8", errors="surrogateescape") as fh:
            fh.write(mutated)
        status, info = run_one(path, os.path.join(args.keep, "case.elf"), args.timeout)
        if info in ("elf", "both"):
            reached_elf += 1
        if status != "ok":
            keep = os.path.join(args.keep, f"fail-{len(bad)}-{status}-{kind}-{os.path.basename(base)}.mortise")
            os.replace(path, keep)
            bad.append((status, kind, base, info, keep))
            print(f"[{n}] {status}: {kind} ← {os.path.relpath(base, ROOT)}  {info}")
        if (n + 1) % 200 == 0:
            print(f"  ... {n + 1}/{args.count}（{time.time() - t0:.0f}s，问题 {len(bad)}）", flush=True)

    print(f"\n扫描 {args.count} 例（seed={args.seed}，{time.time() - t0:.0f}s）："
          f"崩溃/超时/sanitizer {len(bad)} 例")
    print(f"其中活过 --check、进入代码生成为 {reached_elf} 例")
    print("变异分布：" + "，".join(f"{k}={v}" for k, v in sorted(kinds.items(), key=lambda x: -x[1])))
    if bad:
        print("\n需处理：")
        for status, kind, base, info, keep in bad:
            print(f"- {status}（{kind}，源自 {os.path.relpath(base, ROOT)}）→ {keep}\n  {info}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
