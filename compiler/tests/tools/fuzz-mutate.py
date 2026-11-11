#!/usr/bin/env python3
"""变异 fuzz：对语料做确定性随机变异，找出会让编译器**崩溃**（信号/Sanitizer）
或长时间不返回的输入

用法：
  python3 tests/tools/fuzz-mutate.py [--iters N] [--seed S] [--bin PATH]
                                     [--mode emit|elf|check] [--corpus DIR ...]
                                     [--timeout SEC]

- 变异策略：字节级（删除/插入/替换/截断/重复行 —— 主要打词法/语法/错误恢复路径）
  与 token 级（删/重/换/移 token，把关键字换成别的关键字等 —— 能穿过语法层、
  打到语义/码生路径）；--strategy bytes|tokens|both（默认 both）
- 只把「非正常退出」视为问题：正常退出码（0 或 1）都算通过；信号（如 139）
  与超时算失败，失败输入保存到 build/fuzz-fail-<n>.mortise 供复现
- 默认预算故意小（tests/tools 的冒烟），大规模跑法见 README
"""
import argparse, os, random, signal, subprocess, sys, time

# 变异字符集：常用标点/括号/运算符/空白（下标 92 是反斜杠）
MUT_CHARS = b"{}()[];:,.<>+*/=!&|^~%#@ \n" + bytes([92])


TOKEN_RE = __import__("re").compile(
    rb'''\s+|//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|[A-Za-z_][A-Za-z0-9_]*|[0-9]+\.[0-9]+|[0-9]+|[^\sA-Za-z0-9_"]''',
    __import__("re").S)

KEYWORDS = [b"class", b"interface", b"enum", b"abstract", b"final", b"copy", b"public",
            b"private", b"self", b"extends", b"implements", b"override", b"return",
            b"if", b"else", b"while", b"for", b"foreach", b"try", b"catch", b"throw",
            b"new", b"null", b"true", b"false", b"s32", b"s64", b"f64", b"void",
            b"this", b"super", b"final", b"library", b"namespace", b"package", b"import"]


def mutate_tokens(data: bytes, rnd: random.Random) -> bytes:
    """token 级变异：保留整体结构，只做 token 层面的删/重/换/移"""
    toks = TOKEN_RE.findall(data)
    if not toks:
        return mutate(data, rnd)
    sig = [i for i, tk in enumerate(toks) if not tk.isspace() and not tk.startswith(b"//") and not tk.startswith(b"/*")]
    if not sig:
        return mutate(data, rnd)
    op = rnd.randrange(5)
    if op == 0:                                  # 删一个 token
        del toks[rnd.choice(sig)]
    elif op == 1:                                # 复制一个 token
        i = rnd.choice(sig); toks.insert(i, toks[i])
    elif op == 2:                                # 换关键字
        i = rnd.choice(sig); toks[i] = rnd.choice(KEYWORDS)
    elif op == 3 and len(sig) > 1:               # 交换相邻 token
        i = rnd.choice(sig); j = min(i + 1, len(toks) - 1)
        toks[i], toks[j] = toks[j], toks[i]
    else:                                        # 换成随机标点/标识符
        i = rnd.choice(sig)
        toks[i] = rnd.choice([b"(", b")", b"{", b"}", b";", b",", b".", b":", b"=",
                              b"<", b">", b"&", b"*", b"x", b"s32"])
    return b"".join(toks)


def mutate(data: bytes, rnd: random.Random) -> bytes:
    b = bytearray(data)
    op = rnd.randrange(6)
    if op == 0 and b:                      # 删除一段
        i = rnd.randrange(len(b)); n = rnd.randrange(1, min(16, len(b) - i) + 1)
        del b[i:i+n]
    elif op == 1:                          # 插入随机可见字符
        i = rnd.randrange(len(b) + 1)
        b[i:i] = bytes(rnd.choice(MUT_CHARS) for _ in range(rnd.randrange(1, 8)))
    elif op == 2 and b:                    # 替换单个字节
        b[rnd.randrange(len(b))] = rnd.choice(MUT_CHARS)
    elif op == 3 and b:                    # 截断
        b = b[:rnd.randrange(len(b))]
    elif op == 4 and b:                    # 重复一行
        lines = bytes(b).split(b"\n")
        if lines: lines.insert(rnd.randrange(len(lines) + 1), lines[rnd.randrange(len(lines))])
        b = bytearray(b"\n".join(lines))
    else:                                  # 数字扰动
        digits = [i for i, ch in enumerate(b) if 48 <= ch <= 57]
        if digits:
            i = rnd.choice(digits); b[i] = rnd.choice(b"0123456789")
    return bytes(b)

def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--iters", type=int, default=3, help="每个语料文件的变异次数")
    ap.add_argument("--seed", type=int, default=20240101)
    ap.add_argument("--bin", default="build/mortisec")
    ap.add_argument("--mode", choices=["emit", "elf", "check"], default="emit")
    ap.add_argument("--corpus", action="append", default=None)
    ap.add_argument("--timeout", type=float, default=10.0)
    ap.add_argument("--strategy", choices=["bytes", "tokens", "both"], default="both")
    a = ap.parse_args()

    corpus = a.corpus or ["tests/codegen", "tests/sema"]
    files = []
    for d in corpus:
        for fn in sorted(os.listdir(d)):
            if fn.endswith(".mortise"):
                files.append(os.path.join(d, fn))
    if not files:
        print("FAIL(fuzz): 语料为空"); return 1

    os.makedirs("build", exist_ok=True)
    # 复制一份可执行文件再跑：`make` 正在重建 ./build/mortisec 时直接 exec 原路径会
    # 触发 PermissionError/ETXTBSY（实测与 make 并发时频繁发生）。快照到
    # build/fuzz-bin 后与构建解耦
    import shutil
    fuzz_bin = os.path.join("build", "fuzz-bin")
    try:
        shutil.copyfile(a.bin, fuzz_bin)
        os.chmod(fuzz_bin, 0o755)
        a.bin = fuzz_bin
    except OSError:
        pass
    rnd = random.Random(a.seed)
    fails, runs = 0, 0
    t0 = time.time()
    for f in files:
        try:
            data = open(f, "rb").read()
        except OSError:
            continue
        for it in range(a.iters):
            use_tokens = a.strategy == "tokens" or (a.strategy == "both" and it % 2 == 1)
            m = mutate_tokens(data, rnd) if use_tokens else mutate(data, rnd)
            tmp = "build/fuzz-input.mortise"
            with open(tmp, "wb") as fh:
                fh.write(m)
            argv = [a.bin]
            if a.mode == "emit":
                argv += ["--emit", tmp]
            elif a.mode == "elf":
                argv += ["--elf", tmp, "-o", "build/fuzz-out.elf"]
            else:
                argv += ["--check", tmp]
            runs += 1
            env = dict(os.environ)
            if "asan" in os.path.basename(a.bin):
                # ASan 构建默认开泄漏检测：编译器有意长期持有内存（AST/符号表），
                # 泄漏报告会把每次运行都标红 ⇒ 只关心越界/UAF/UB，关掉泄漏检测
                env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=0"
                env["UBSAN_OPTIONS"] = "halt_on_error=0"
            try:
                p = subprocess.run(argv, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                   env=env, timeout=a.timeout)
                rc = p.returncode
                err = (p.stderr or b"").decode("utf-8", "replace")
            except subprocess.TimeoutExpired:
                rc, err = -999, ""
            # ASan/UBSan 用 halt_on_error=0 时退出码可能仍正常 —— 必须扫 stderr
            if ("AddressSanitizer" in err or "runtime error:" in err or
                    ("Sanitizer" in err and "LeakSanitizer" not in err)):
                rc = -998
            # 0/1 是正常结果（编译成功 / 语法错误）；其它一律视为异常
            if rc not in (0, 1):
                fails += 1
                out = f"build/fuzz-fail-{fails}.mortise"
                with open(out, "wb") as fh:
                    fh.write(m)
                print(f"FAIL(fuzz): {f} iter={it} rc={rc} → {out}")
                print(f"  缩减：python3 tests/tools/fuzz-reduce.py {out} --mode {a.mode} "
                      f"--rc {rc}" + (" --bin " + a.bin if a.bin != "build/mortisec" else ""))
                if fails >= 20:
                    print("FAIL(fuzz): 失败过多，提前停止"); return 1
    dt = time.time() - t0
    print(f"fuzz：{runs} 次运行（{len(files)} 文件 × {a.iters} 次变异），"
          f"异常 {fails} 个，用时 {dt:.1f}s")
    if fails:
        print("FAIL(fuzz)：存在崩溃/超时输入"); return 1
    print("PASS(fuzz)：未发现崩溃/超时输入")
    return 0

if __name__ == "__main__":
    sys.exit(main())
