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
import re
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

# 与 `make check-asan` 的 SKIP 同源：该夹具 3000 层嵌套，ASan 构建的栈帧更宽 ⇒ 编译器自身栈溢出
# （普通构建由 tests/sema 锁定）。变异体保留同样的深度，故整份 base 不进语料
ASAN_STACK_OVERFLOW_BASES = {"deep_nesting_3000.mortise"}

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


DECL_HINTS = ("public", "self ", "final", "override", "class ", "interface ", "enum ", "=", "(")
TYPE_TOKENS = ("s32", "u8", "s64", "f32", "f64", "u32", "usize", "ssize", "u16", "s8")


def pick_decl_line(lines, rnd):
    """挑一行「像是声明」的行：字段 / 方法签名 / 变量声明

    语句层面的策略（`pick_body_line`）碰不到 **可见性修饰符**（`public`/`self`，写在成员上）
    与**借用修饰符**（`final Foo&`）—— 那两类要走访问检查与所有权/借用检查分支
    """
    cands = [i for i, l in enumerate(lines)
             if l.strip() and not l.strip().startswith(("package", "namespace", "import", "library", "//", "/*"))
             and not l.strip().startswith(("{", "}"))
             and any(h in l for h in DECL_HINTS)]
    return rnd.choice(cands) if cands else -1


def mutate_deep(text, rnd):
    """温和变异：只动函数体里的语句（删/复制/换标识符/换字面量），更容易进到 sema / codegen"""
    lines = text.split("\n")
    i = pick_body_line(lines, rnd)
    if i < 0:
        return mutate(text, rnd)
    kind = rnd.choice(["del_stmt", "dup_stmt", "rename_ident", "swap_oper", "drop_paren", "lit", "swap_type",
                       "swap_vis", "drop_borrow", "negate_cond", "dup_member"])
    if kind == "del_stmt":
        del lines[i]
    elif kind == "dup_stmt":
        lines.insert(i, lines[i])
    elif kind == "dup_member":
        # 复制一条**声明行**（字段/方法签名/枚举常量）：这条家族出过真 bug ——
        # 重复的 `override`（两份同名函数）与重复的枚举常量（两条 `.LEN_*` 标签）都是这么露头的
        j = pick_decl_line(lines, rnd)
        if j >= 0:
            lines.insert(j, lines[j])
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
        # 小值扰动：**不**用超出 64 位的天文数字 —— 那样在字面量范围检查后必然报错，
        # 变异体活不过 --check，等于白扫（实测该策略存活率因此只有 53%）
        for a, b in ((" 0", " 1"), (" 1", " 0"), (" 2", " 7"), (" 1)", " 2)")):
            if a in lines[i]:
                lines[i] = lines[i].replace(a, b, 1)
                break
    elif kind == "negate_cond":
        # 条件取反：`if (X)` → `if (!X)`（合法变异，会活过 --check 并改变运行路径）
        for key in ("if (", "while (", "for ("):
            j = lines[i].find(key)
            if j >= 0:
                p = j + len(key)
                lines[i] = lines[i][:p] + "!" + lines[i][p:]
                break
    elif kind == "swap_type":
        # 换一个基础标量类型：现有策略都不动类型 → 这条专门走隐式转换/窄化/符号性/宽度选择的分支
        for a, b in (("s32", "u8"), ("u8", "s32"), ("s64", "f32"), ("f64", "s32"), ("u32", "s64")):
            if a in lines[i]:
                lines[i] = lines[i].replace(a, b, 1)
                break
    elif kind == "swap_vis":
        # 可见性修饰符（`public` / 无修饰符=同 package / `private` / `self`=同文件，规范 6.2）
        j = pick_decl_line(lines, rnd)
        if j >= 0:
            l = lines[j]
            if "public " in l:
                lines[j] = l.replace("public ", "self ", 1)
            elif "self " in l:
                lines[j] = l.replace("self ", "", 1)
            elif "private " in l:
                lines[j] = l.replace("private ", "public ", 1)
            else:
                lines[j] = l.replace(" ", " public ", 1)
    elif kind == "drop_borrow":
        # 借用/所有权修饰符：`final T& x` → `T& x` → `T x`（走所有权与借用检查分支）
        j = pick_decl_line(lines, rnd)
        if j >= 0:
            l = lines[j]
            if "final " in l:
                lines[j] = l.replace("final ", "", 1)
            elif "&" in l:
                lines[j] = l.replace("&", "", 1)
            elif "*" in l:
                lines[j] = l.replace("*", "", 1)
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


def warn_if_stale(san_bin, src_dir):
    """ASan 构建早于源码改动时必须提示：否则扫描结果反映的是**旧编译器**，
    会拿已经修好的问题当新发现问题（本轮就踩过一次）"""
    try:
        newest_src = max(os.path.getmtime(os.path.join(src_dir, f))
                         for f in os.listdir(src_dir) if f.endswith(".c") or f.endswith(".h"))
        if os.path.getmtime(san_bin) < newest_src:
            print("警告: %s 早于 src/ 里的最新改动 —— 先 `make check-asan` 再扫，否则结果反映旧编译器"
                  % san_bin)
    except OSError:
        pass


def run_exe(exe, timeout):
    """跑一个产物，返回 (状态, 退出码)。状态 ∈ ok / timeout"""
    try:
        os.chmod(exe, 0o755)
    except OSError:
        return "timeout", None
    try:
        p = subprocess.run([exe], capture_output=True, timeout=timeout)
        return "ok", p.returncode
    except subprocess.TimeoutExpired:
        return "timeout", None


def gcc_path(path, work, timeout):
    """第二条路径：`--emit` → 汇编里 `_start` 的 hlt 换成 exit 系统调用 → gcc -c → ld
    返回产物路径，失败返回 None。与套件 test-codegen 的 gcc 路径同构"""
    p = subprocess.run([MORTISEC, "--emit", path], capture_output=True, timeout=timeout, env=SAN_ENV)
    if p.returncode != 0:
        return None
    asm = (p.stdout or b"").decode("utf-8", "replace")
    s_path = os.path.join(work, "m.s")
    o_path = os.path.join(work, "m.o")
    e_path = os.path.join(work, "m.gcc")
    with open(s_path, "w", encoding="utf-8") as fh:
        fh.write(re.sub(r"^    hlt$", "    mov edi, eax\n    mov eax, 60\n    syscall", asm, count=1, flags=re.M))
    for cmd in (["gcc", "-c", s_path, "-o", o_path], ["ld", o_path, "-o", e_path]):
        if subprocess.run(cmd, capture_output=True, timeout=timeout).returncode != 0:
            return None
    return e_path


def run_one(path, elf_out, timeout, two_paths=False):
    """返回 (状态, 说明)。状态 ∈ ok / crash / timeout / sanitizer / diverge"""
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
    if not two_paths:
        return "ok", "both"
    # 第二条路径必须**也构建成功**：内置汇编器接受而 GNU as 拒绝（或反之）是真差异
    #
    # （本轮的结论，别改回去）：这里**不能**比较两条路径的**运行**结果。变异体会引入未定义行为
    # （最常见的两种：`void main` 的返回值不定、读未初始化字段/堆），两侧产物的内存布局不同 →
    # 未初始化读到的内容不同 → 退出码天然不一致。实测 400 例里 2 例"分歧"全部属此类
    # （`--elf` 侧 SIGFPE(-8) vs gcc 侧 128，源程序是 `void main` + 未初始化字段）
    # 运行期一致性该由**语义明确的测试用例**与文档示例（--two-paths）来保证，不是靠变异体
    if gcc_path(path, os.path.dirname(elf_out) or ".", timeout) is None:
        return "diverge", "gcc 路径构建失败（--elf 成功）"
    return "ok", "two-paths"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--count", type=int, default=2000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--timeout", type=float, default=10.0)
    ap.add_argument("--keep", default="/tmp/mortise-fuzz")
    ap.add_argument("--two-paths", action="store_true",
                    help="侥幸通过 --check 的变异体再走 --emit+gcc+ld，要求两条路径都能构建成功")
    ap.add_argument("--corpus", default=os.path.join(ROOT, "tests"))
    ap.add_argument("--deep", action="store_true", help="温和变异：只改函数体语句，压 sema/codegen")
    ap.add_argument("--all-bases", action="store_true",
                    help="--deep 时也不过掉编译不过的 base（旧行为；默认只从原样能过 --check 的语料出发）")
    args = ap.parse_args()

    if not os.path.exists(MORTISEC):
        print(f"缺少 ASan 构建 {MORTISEC}（先 cd compiler && make check-asan）")
        return 2
    corpus = sorted(glob.glob(os.path.join(args.corpus, "**", "*.mortise"), recursive=True))
    if not corpus:
        print(f"语料为空：{args.corpus}")
        return 2
    skipped = [p for p in corpus if os.path.basename(p) in ASAN_STACK_OVERFLOW_BASES]
    if skipped:
        corpus = [p for p in corpus if os.path.basename(p) not in ASAN_STACK_OVERFLOW_BASES]
        print(f"语料：跳过 {len(skipped)} 个 ASan 栈溢出 base"
              f"（{', '.join(os.path.basename(p) for p in skipped)}；与 make check-asan 的 SKIP 同源）")
    os.makedirs(args.keep, exist_ok=True)
    warn_if_stale(MORTISEC, os.path.join(ROOT, "src"))

    # `--deep` 的目标是压 sema/codegen，所以先把"原样都过不了 --check"的 base 滤掉 ——
    # 语料是 tests/**/*.mortise 全递归，其中大量 sema 负例原样就编译不过，对"活着进码生"毫无贡献，
    # 只会把深变异的存活率稀释掉。`--all-bases` 可关掉这个过滤（复现旧行为 / 专门压解析器时用）
    if args.deep and not args.all_bases:
        env0 = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=0", UBSAN_OPTIONS="halt_on_error=0")
        tmp_elf = os.path.join(args.keep, "base.elf")
        ok = [p for p in corpus
              if subprocess.run([MORTISEC, "--check", p], capture_output=True, env=env0).returncode == 0]
        # 第二道过滤：`--check` 过但**原样 --elf 构建失败**的 base 也排除 ——
        # 典型是库单元（无 main）与「需要 --lib 才能链接」的 app 单元：深变异体即使在
        # 语义层存活，也永远进不了码生/链接，只会把"零存活 base"数量堆高（上轮 27/532）
        ok_elf = []
        for p in ok:
            r = subprocess.run([MORTISEC, "--elf", p, "-o", tmp_elf], capture_output=True, env=env0)
            if r.returncode == 0:
                ok_elf.append(p)
        print(f"语料：{len(corpus)} 个 .mortise；--deep 只用其中**原样 --check 且 --elf 都能过**的 "
              f"{len(ok_elf)} 个（跳过 {len(corpus) - len(ok)} 个纯负例、"
              f"{len(ok) - len(ok_elf)} 个无 main/需 --lib 的单元；--all-bases 可关闭该过滤）")
        corpus = ok_elf or ok or corpus

    rnd = random.Random(args.seed)
    reached_elf = 0
    bad = []
    kinds = {}
    survived = {}   # 策略 → 活过 --check 的例数（只看"被选中次数"看不出某条策略是否从未活过）
    base_tot = {}   # base 文件 → 被选中次数（看语料是否偏斜：少数 base 贡献了大多数存活体）
    base_surv = {}  # base 文件 → 产出存活体的次数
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
        elf_path = os.path.join(args.keep, "case.elf")
        status, info = run_one(path, elf_path, args.timeout, args.two_paths)
        base_tot[base] = base_tot.get(base, 0) + 1
        if info in ("elf", "both", "two-paths"):
            survived[kind] = survived.get(kind, 0) + 1
            base_surv[base] = base_surv.get(base, 0) + 1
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
    print(f"其中活过 --check、进入代码生成为 {reached_elf} 例"
          + ("（含两条路径比对）" if args.two_paths else ""))
    print("变异分布：" + "，".join(f"{k}={v}" for k, v in sorted(kinds.items(), key=lambda x: -x[1])))
    # 两类变异的目标不同，分开看，避免把"0% 存活"误读成策略失效：
    #   深变异（deep:*）——目标是**活着进码生**：存活 = 该变异体通过 --check（进 codegen）
    #     存活率高说明它真的在压 sema/codegen，而不只是造解析错误
    #   激进变异（浅层：truncate / bigpunct / swap_tokens …）——目标是**解析器健壮性**：
    #     变异体本就应当被拒绝，存活率近 0 是预期结果，这里的指标是崩溃/超时/sanitizer 计数
    deep_kinds = {k: v for k, v in kinds.items() if k.startswith("deep:")}
    shallow_kinds = {k: v for k, v in kinds.items() if not k.startswith("deep:")}
    if deep_kinds:
        print("深变异各策略存活率（活过 --check / 被选中）：" + "，".join(
            f"{k}={survived.get(k, 0)}/{deep_kinds[k]}" for k in sorted(deep_kinds, key=lambda x: -deep_kinds[x])))
    if shallow_kinds:
        print("激进变异（浅层，目标=解析器健壮性；存活率非指标）：" + "，".join(
            f"{k}={shallow_kinds[k]}" for k in sorted(shallow_kinds, key=lambda x: -shallow_kinds[x])))
    # 语料是否偏斜：存活体若集中在少数 base 上，说明有效覆盖面比"存活率"看起来的窄
    zero_names = sorted(os.path.relpath(b, ROOT) for b, t in base_tot.items()
                        if t >= 5 and base_surv.get(b, 0) == 0)
    zero = len(zero_names)
    top = sorted(base_surv.items(), key=lambda x: -x[1])[:8]
    if top:
        print("产出存活体最多的 base（存活/被选中）：" + "，".join(
            f"{os.path.relpath(b, ROOT)}={n}/{base_tot[b]}" for b, n in top))
    print(f"语料偏斜检查：本批选中 {len(base_tot)} 个 base，其中 **被选中 ≥5 次却零存活** 的有 {zero} 个"
          "（这些 base 对码生没有贡献；若数量大，考虑补/换语料）")
    if zero_names:   # 名单（加：只报数量不可操作，报名字才能补/换语料）
        print("  零存活 base 名单：" + "，".join(zero_names))
    if bad:
        print("\n需处理：")
        for status, kind, base, info, keep in bad:
            print(f"- {status}（{kind}，源自 {os.path.relpath(base, ROOT)}）→ {keep}\n  {info}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
