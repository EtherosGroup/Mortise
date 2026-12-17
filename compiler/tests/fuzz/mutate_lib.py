#!/usr/bin/env python3
"""库元数据健壮性扫描：对**合法的库对象**做变异，压 `--lib` 的元数据读取路径

`mortisec --lib` 读的是外部 `.o`（可能是损坏/敌意的），所以 ELF 表项与 `.mortise` 文本都必须
当不可信数据。`tests/lib/craft_meta.py` 覆盖 8 个**针对性**场景；本脚本做**随机变异**找漏网的

只关心「编译器不该有的行为」：信号退出 / sanitizer 报告 / 超时。干净报错是期望结果

用法：
    cd compiler && make check-asan
    python3 tests/fuzz/mutate_lib.py --count 3000 --seed 20261010
    python3 tests/fuzz/mutate_lib.py --count 500 --check-only      # 只跑 --check（更快）

失败对象写到 --keep 目录（默认 /tmp/mortise-fuzz-lib）
"""

import argparse
import os
import random
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
MORTISEC = os.path.join(ROOT, "build", "mortisec-asan")
BIN = os.path.join(ROOT, "build", "mortisec")
LIB_SRC = os.path.join(ROOT, "tests", "lib", "lib_math.mortise")
APP = os.path.join(ROOT, "tests", "lib", "app_libmath.mortise")

SAN_ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=0",
               UBSAN_OPTIONS="halt_on_error=0")

SHOFF, SHENTSIZE, SHNUM, SHSTRNDX = 0x28, 0x3A, 0x3C, 0x3E


def elf_sections(b):
    """返回 [(节名, sh_name 偏移, sh_offset, sh_size, 节头文件偏移)]"""
    base = int.from_bytes(b[SHOFF:SHOFF + 8], "little")
    entsize = int.from_bytes(b[SHENTSIZE:SHENTSIZE + 2], "little")
    num = int.from_bytes(b[SHNUM:SHNUM + 2], "little")
    strndx = int.from_bytes(b[SHSTRNDX:SHSTRNDX + 2], "little")
    out = []
    if entsize <= 0 or base + entsize * num > len(b):
        return out
    def hdr(i):
        o = base + i * entsize
        return (o,
                int.from_bytes(b[o:o + 4], "little"),          # sh_name
                int.from_bytes(b[o + 24:o + 32], "little"),    # sh_offset
                int.from_bytes(b[o + 32:o + 40], "little"))    # sh_size
    strt = hdr(strndx)
    for i in range(num):
        o, nameoff, off, size = hdr(i)
        end = b.find(b"\0", strt[2] + nameoff, len(b)) if strt[2] + nameoff < len(b) else -1
        name = b[strt[2] + nameoff:end].decode("utf-8", "replace") if end > 0 else ""
        out.append((name, nameoff, off, size, o))
    return out


def find_meta(b):
    secs = elf_sections(b)
    if not secs:
        return None
    for name, _, off, size, o in secs:
        if name == ".mortise":
            return off, size
    return None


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


def mutate_elf(b, rnd):
    """ELF 层变异（不动 `.mortise` 文本），返回 (bytes, 种类)"""
    kind = rnd.choice(["flip", "truncate", "append", "huge64", "sh_offset", "sh_size",
                       "sh_name", "shnum", "shstrndx", "zero_header"])
    b = bytearray(b)
    secs = elf_sections(b)
    if kind == "flip":
        i = rnd.randrange(len(b))
        b[i] ^= 1 << rnd.randrange(8)
    elif kind == "truncate":
        b = b[:rnd.randrange(1, len(b))]
    elif kind == "append":
        b += bytes(rnd.randrange(256) for _ in range(rnd.randrange(1, 64)))
    elif kind == "huge64" and secs:
        o = rnd.choice(secs)[4]
        f = rnd.choice([24, 32, 40])          # sh_offset / sh_size / sh_addralign
        b[o + f:o + f + 8] = struct.pack("<Q", 0xFFFFFFFFFFFFFFFF)
    elif kind == "sh_offset" and secs:
        o = rnd.choice(secs)[4]
        b[o + 24:o + 32] = struct.pack("<Q", rnd.randrange(0, len(b) * 2))
    elif kind == "sh_size" and secs:
        o = rnd.choice(secs)[4]
        b[o + 32:o + 40] = struct.pack("<Q", rnd.choice([0xFFFFFFFFFFFFFFFF, 1 << 40, 0]))
    elif kind == "sh_name" and secs:
        o = rnd.choice(secs)[4]
        b[o:o + 4] = struct.pack("<I", rnd.randrange(0, 1 << 32))
    elif kind == "shnum":
        b[SHNUM:SHNUM + 2] = struct.pack("<H", rnd.choice([0, 1, 0xFFFF, rnd.randrange(1, 1 << 16)]))
    elif kind == "shstrndx":
        b[SHSTRNDX:SHSTRNDX + 2] = struct.pack("<H", rnd.choice([0, 0xFFFF, rnd.randrange(1, 1 << 16)]))
    elif kind == "zero_header":
        n = rnd.randrange(1, 64)
        b[:n] = bytes(n)
    return bytes(b), "elf:" + kind


def mutate_meta(b, rnd):
    """`.mortise` 文本层变异（保持节大小不变，避免顺带改坏 ELF 表项）"""
    m = find_meta(b)
    if not m:
        return mutate_elf(b, rnd)
    off, size = m
    text = bytearray(b[off:off + size])
    lines = bytes(text).split(b"\0", 1)[0].split(b"\n")
    kind = rnd.choice(["drop_line", "dup_line", "corrupt_num", "corrupt_tok", "append_line",
                       "swap_prefix", "header", "garbage_lines"])
    if kind == "drop_line" and len(lines) > 1:
        del lines[rnd.randrange(len(lines))]
    elif kind == "dup_line" and lines:
        i = rnd.randrange(len(lines))
        lines.insert(i, lines[i])
    elif kind == "corrupt_num":
        i = rnd.randrange(len(lines))
        lines[i] = b" ".join(w if not w.isdigit() else str(rnd.choice([0, 1 << 40, 1 << 62, 999999999999])).encode()
                             for w in lines[i].split(b" "))
    elif kind == "corrupt_tok":
        i = rnd.randrange(len(lines))
        toks = lines[i].split(b" ")
        if toks:
            toks[rnd.randrange(len(toks))] = rnd.choice([b"", b"zzz", b"fld", b"mth", b"cls",
                                                         b"impl", b"vtb", b"param", b"ann", b"aparam", b"aext",
                                                         b"path", b"unit", b"dep", b"\xff\xfe"])
            lines[i] = b" ".join(toks)
    elif kind == "append_line":
        lines.append(rnd.choice([b"fld nope n 0 8 s32 self", b"mth nope 1 x", b"param s32",
                                 b"cls x class public a b C 48 24 0 1 - 1 5",
                                 b"ann public a b Marked 1", b"  aparam tag char[] 1",
                                 b"  aparam tag char[]", b"  aparam", b"  aext Marked", b"  aext",
                                 b"ann", b"ann public a b Marked 999999", b"\xff" * 32]))
    elif kind == "swap_prefix":
        i = rnd.randrange(len(lines))
        lines[i] = rnd.choice([b"fld", b"mth", b"cls", b"impl", b"vtb"]) + b" " + lines[i]
    elif kind == "header":
        lines[0] = rnd.choice([b"MORTISE 1 x86_64 little", b"MORTISE 2 x86_64 big", b"MORTISE 4 x86_64 little",
                               b"MORTISE", b"", b"MORTISE 1 arm64 little"])
    elif kind == "garbage_lines":
        for _ in range(rnd.randrange(1, 20)):
            lines.append(bytes(rnd.randrange(256) for _ in range(rnd.randrange(1, 40))))
    blob = b"\n".join(lines)
    if len(blob) > size:
        blob = blob[:size]
    blob = blob + b"\0" * (size - len(blob))     # 文本区补 0，节大小保持不变
    return bytes(b[:off]) + blob + bytes(b[off + size:]), "meta:" + kind


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--count", type=int, default=3000)
    ap.add_argument("--seed", type=int, default=20261010)
    ap.add_argument("--timeout", type=float, default=10.0)
    ap.add_argument("--keep", default="/tmp/mortise-fuzz-lib")
    ap.add_argument("--check-only", action="store_true", help="只跑 --check（不进入码生）")
    ap.add_argument("--base", choices=["obj", "shared"], default="obj",
                    help="基准库产物形态：--obj（ET_REL）或 --shared（ET_DYN，段表布局不同）")
    args = ap.parse_args()

    if not os.path.exists(MORTISEC):
        print(f"缺少 ASan 构建 {MORTISEC}（先 cd compiler && make check-asan）")
        return 2
    os.makedirs(args.keep, exist_ok=True)
    warn_if_stale(MORTISEC, os.path.join(ROOT, "src"))
    base_o = os.path.join(args.keep, "base.o")
    base_flag = "--shared" if args.base == "shared" else "--obj"
    r = subprocess.run([BIN, base_flag, LIB_SRC, "-o", base_o], capture_output=True)
    if r.returncode != 0 or not os.path.exists(base_o):
        print(f"造库对象失败：{r.stderr.decode('utf-8', 'replace')[:200]}")
        return 2
    with open(base_o, "rb") as fh:
        base = fh.read()

    rnd = random.Random(args.seed)
    bad, kinds, accepted = [], {}, 0
    t0 = time.time()
    for n in range(args.count):
        b = rnd.random()
        if b < 0.35 and find_meta(base):
            mutated, kind = mutate_meta(base, rnd)
        else:
            mutated, kind = mutate_elf(base, rnd)
        kinds[kind] = kinds.get(kind, 0) + 1
        obj = os.path.join(args.keep, "case.o")
        with open(obj, "wb") as fh:
            fh.write(mutated)

        stages = [[MORTISEC, "--check", "--lib", obj, APP]]
        if not args.check_only:
            stages.append([MORTISEC, "--emit", "--lib", obj, APP])
        status, info = "ok", "check"
        for st in stages:
            tag = st[1]
            try:
                p = subprocess.run(st, capture_output=True, timeout=args.timeout, env=SAN_ENV)
            except subprocess.TimeoutExpired:
                status, info = "timeout", tag
                break
            err = (p.stderr or b"").decode("utf-8", "replace")
            if "AddressSanitizer" in err or "runtime error:" in err:
                status, info = "sanitizer", f"{tag}: {err.strip().splitlines()[0][:120]}"
                break
            if p.returncode < 0 or p.returncode >= 128:
                status, info = "crash", f"{tag}: 退出码 {p.returncode} {err.strip().splitlines()[:1]}"
                break
            if p.returncode != 0:
                break            # 干净拒绝 = 期望结果
            if tag == "--check":
                accepted += 1    # 变异后的元数据被完整接受 → 读取路径整条走完
        if status != "ok":
            keep = os.path.join(args.keep, f"fail-{len(bad)}-{status}-{kind.replace(':', '_')}.o")
            os.replace(obj, keep)
            bad.append((status, kind, info, keep))
            print(f"[{n}] {status}: {kind}  {info}")
        if (n + 1) % 200 == 0:
            print(f"  ... {n + 1}/{args.count}（{time.time() - t0:.0f}s，问题 {len(bad)}）", flush=True)

    print(f"\n扫描 {args.count} 例（base={args.base}，seed={args.seed}，{time.time() - t0:.0f}s）："
          f"崩溃/超时/sanitizer {len(bad)} 例")
    print(f"其中变异后仍被接受（读取路径整条走完）的有 {accepted} 例")
    print("变异分布：" + "，".join(f"{k}={v}" for k, v in sorted(kinds.items(), key=lambda x: -x[1])))
    if bad:
        print("\n需处理：")
        for status, kind, info, keep in bad:
            print(f"- {status}（{kind}）→ {keep}\n  {info}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
