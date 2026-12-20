#!/usr/bin/env python3
"""阶段 C 对拍：自持汇编器 / ELF 写入（ET_EXEC）

oracle：
    build/mortisec --emit --no-gc --no-opt --no-icf -o <tmp>/x.s <src>
    build/mortisec --elf  --no-gc --no-opt --no-icf <src> -o <tmp>/oracle.elf
impl：
    build/selfhost-elf <tmp>/x.s -o <tmp>/impl.elf     文件模式
    build/selfhost-elf -o <tmp>/impl-stdin.elf          stdin 模式（无输入参数）
比较：ELF 逐字节；差异报首个偏移、两侧长度与附近字节；impl 失败报未实现指令/伪指令

用法：
    python3 tests/tools/selfhost-elf-diff.py --inventory
    python3 tests/tools/selfhost-elf-diff.py --check --impl build/selfhost-elf
    python3 tests/tools/selfhost-elf-diff.py --check --all-supported --limit 20
    python3 tests/tools/selfhost-elf-diff.py --check --only ret0,call --keep

退出码：0 全一致 / 1 有差异 / 2 用法或环境错误
"""

import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
BIN = os.path.join(ROOT, "build", "mortisec")
DEFAULT_IMPL = os.path.join(ROOT, "build", "selfhost-elf")

FLAGS = ["--emit", "--no-gc", "--no-opt", "--no-icf"]
ELF_FLAGS = ["--elf", "--no-gc", "--no-opt", "--no-icf"]

DEFAULT_SELECTED = [
    "ret0",
    "call",
    "arith",
    "fib",
    "string",
    "while",
    "class",
    "switch_default",
    "trycatch",
    "generic_fn_nested",
    "args_spill_ctor7",
    "uncaught_exception_exit70",
    "globals_runtime",
    "attrs_layout_section",
    "asm_func_runtime",
    "inline_asm_runtime",
]

CC = [
    "o", "no", "b", "c", "nae", "ae", "nb", "nc",
    "e", "z", "ne", "nz", "be", "na", "a", "nbe",
    "s", "ns", "p", "pe", "np", "po",
    "l", "nge", "ge", "nl", "le", "ng", "g", "nle",
]

BASE_OPS = set(
    """
    mov movzx movsx movsxd lea xadd xchg cmpxchg
    add or and sub xor cmp test
    idiv div neg not mul imul inc dec
    shl shr sar sal rol ror
    push pop call jmp
    ret leave hlt syscall
    cdq cqo cwde cdqe cwd
    mfence pause lfence sfence ud2 int3
    sysret sysretq iretq pushfq popfq
    rdmsr wrmsr cpuid rdtsc cli sti swapgs
    bswap bt bts btr btc shld shrd
    rdrand rdseed movnti movbe
    in out lgdt lidt ltr invlpg int
    rdtscp rdpmc invd wbinvd clts xgetbv xsetbv
    """.split()
)
SSE_OPS = set(
    """
    addpd addps addsd addss andnpd andnps andpd andps
    blendpd blendps blendvpd blendvps bsf bsr clflush clflushopt
    cmppd cmpps cmpsd cmpss comisd comiss cvtdq2pd cvtdq2ps
    cvtpd2dq cvtpd2ps cvtps2dq cvtps2pd cvtsd2si cvtsd2ss cvtsi2sd cvtsi2ss
    cvtss2sd cvtss2si cvttpd2dq cvttps2dq cvttsd2si cvttss2si divpd divps
    divsd divss fxrstor fxsave lddqu ldmxcsr lzcnt maskmovdqu
    maxpd maxps maxsd maxss minpd minps minsd minss
    movapd movaps movd movdqa movdqu movhlps movlhps movmskpd
    movmskps movntdq movntdqa movntpd movntps movq movsd movss
    movupd movups mulpd mulps mulsd mulss orpd orps
    pabsb pabsd pabsw packssdw packsswb packusdw packuswb paddb
    paddd paddq paddw palignr pand pandn pavgb pavgw
    pblendw pcmpeqb pcmpeqd pcmpeqq pcmpeqw pcmpgtb pcmpgtd pcmpgtq
    pcmpgtw pextrb pextrd pextrq pextrw pinsrb pinsrd pinsrq
    pinsrw pmaddwd pmaxsb pmaxsd pmaxsw pmaxub pmaxud pmaxuw
    pminsb pminsd pminsw pminub pminud pminuw pmovmskb pmulhuw
    pmulhw pmulld pmullw pmuludq popcnt por prefetchnta prefetcht0
    prefetcht1 prefetcht2 prefetchw psadbw pshufb pshufd pshufhw pshuflw
    pslld pslldq psllq psllw psrad psraw psrld psrldq
    psrlq psrlw psubb psubd psubq psubw ptest punpckhbw
    punpckhdq punpckhqdq punpckhwd punpcklbw punpckldq punpcklqdq punpcklwd pxor
    rcpps rcpss roundpd roundps roundsd roundss rsqrtps rsqrtss
    shufpd shufps sqrtpd sqrtps sqrtsd sqrtss stmxcsr subpd
    subps subsd subss tzcnt ucomisd ucomiss unpckhpd unpckhps
    unpcklpd unpcklps xorpd xorps
    """.split()
)
VEX_OPS = set(
    """
    vaddpd vaddps vaddsd vaddss vandnpd vandnps vandpd vandps
    vblendpd vblendps vblendvpd vblendvps vbroadcastsd vbroadcastss vcmppd vcmpps
    vcmpsd vcmpss vcomisd vcomiss vcvtdq2pd vcvtdq2ps vcvtpd2dq vcvtpd2ps
    vcvtps2dq vcvtps2pd vcvtsd2si vcvtsd2ss vcvtsi2sd vcvtsi2ss vcvtss2sd vcvtss2si
    vcvttpd2dq vcvttps2dq vcvttsd2si vcvttss2si vdivpd vdivps vdivsd vdivss
    vdppd vdpps vextractf128 vextracti128 vfmadd132pd vfmadd132ps vfmadd132sd vfmadd132ss
    vfmadd213pd vfmadd213ps vfmadd213sd vfmadd213ss vfmadd231pd vfmadd231ps vfmadd231sd vfmadd231ss
    vfmaddsub132pd vfmaddsub132ps vfmaddsub213pd vfmaddsub213ps vfmaddsub231pd vfmaddsub231ps vfmsub132pd vfmsub132ps
    vfmsub132sd vfmsub132ss vfmsub213pd vfmsub213ps vfmsub213sd vfmsub213ss vfmsub231pd vfmsub231ps
    vfmsub231sd vfmsub231ss vfmsubadd132pd vfmsubadd132ps vfmsubadd213pd vfmsubadd213ps vfmsubadd231pd vfmsubadd231ps
    vfnmadd132pd vfnmadd132ps vfnmadd132sd vfnmadd132ss vfnmadd213pd vfnmadd213ps vfnmadd213sd vfnmadd213ss
    vfnmadd231pd vfnmadd231ps vfnmadd231sd vfnmadd231ss vfnmsub132pd vfnmsub132ps vfnmsub132sd vfnmsub132ss
    vfnmsub213pd vfnmsub213ps vfnmsub213sd vfnmsub213ss vfnmsub231pd vfnmsub231ps vfnmsub231sd vfnmsub231ss
    vinsertf128 vinserti128 vinsertps vlddqu vldmxcsr vmaxpd vmaxps vmaxsd
    vmaxss vminpd vminps vminsd vminss vmovapd vmovaps vmovd
    vmovdqa vmovdqu vmovmskpd vmovmskps vmovntdq vmovntdqa vmovntpd vmovntps
    vmovq vmovsd vmovss vmovupd vmovups vmulpd vmulps vmulsd
    vmulss vorpd vorps vpabsb vpabsd vpabsw vpackssdw vpacksswb
    vpackusdw vpackuswb vpaddb vpaddd vpaddq vpaddw vpalignr vpand
    vpandn vpavgb vpavgw vpblendd vpblendw vpbroadcastb vpbroadcastd vpbroadcastq
    vpbroadcastw vpcmpeqb vpcmpeqd vpcmpeqq vpcmpeqw vpcmpgtb vpcmpgtd vpcmpgtq
    vpcmpgtw vperm2f128 vperm2i128 vpermd vpermilpd vpermilps vpermpd vpermps
    vpermq vpextrb vpextrd vpextrq vpextrw vpinsrb vpinsrd vpinsrq
    vpinsrw vpmaddwd vpmaxsb vpmaxsd vpmaxsw vpmaxub vpmaxud vpmaxuw
    vpminsb vpminsd vpminsw vpminub vpminud vpminuw vpmovmskb vpmuldq
    vpmulhuw vpmulhw vpmulld vpmullw vpmuludq vpor vpsadbw vpshufb
    vpshufd vpshufhw vpshuflw vpslld vpslldq vpsllq vpsllvd vpsllw
    vpsrad vpsravd vpsraw vpsrld vpsrldq vpsrlq vpsrlvd vpsrlw
    vpsubb vpsubd vpsubq vpsubw vptest vpunpckhbw vpunpckhdq vpunpckhqdq
    vpunpckhwd vpunpcklbw vpunpckldq vpunpcklqdq vpunpcklwd vpxor vrcpps vrcpss
    vroundpd vroundps vroundsd vroundss vrsqrtps vrsqrtss vshufpd vshufps
    vsqrtpd vsqrtps vsqrtsd vsqrtss vstmxcsr vsubpd vsubps vsubsd
    vsubss vtestpd vtestps vucomisd vucomiss vunpckhpd vunpckhps vunpcklpd
    vunpcklps vxorpd vxorps vzeroall vzeroupper
    """.split()
)
SUPPORTED_MNEMONICS = (
    BASE_OPS
    | SSE_OPS
    | VEX_OPS
    | {"j" + c for c in CC}
    | {"set" + c for c in CC}
    | {"cmov" + c for c in CC}
)
SUPPORTED_DIRECTIVES = {
    ".intel_syntax", ".global", ".globl", ".weak", ".section",
    ".asciz", ".string", ".ascii", ".byte", ".zero", ".quad", ".double",
    ".align", ".p2align", ".file",
}


def corpus():
    out = []
    for p in sorted(glob.glob(os.path.join(ROOT, "tests", "codegen", "*.mortise"))):
        name = os.path.basename(p)[: -len(".mortise")]
        out.append((name, os.path.relpath(p, ROOT)))
    return out


def c_emit(src):
    p = subprocess.run(
        [BIN] + FLAGS + [src],
        capture_output=True, cwd=ROOT, timeout=60,
    )
    return p.returncode, p.stdout, p.stderr


def emit_to(src, asm_path):
    p = subprocess.run(
        [BIN] + FLAGS + ["-o", asm_path, src],
        capture_output=True, cwd=ROOT, timeout=60,
    )
    return p.returncode, p.stderr


def scan_asm(text):
    """返回 (unsupported_tokens, unsupported_directives, ops, dirs)"""
    bad_ops = set()
    bad_dirs = set()
    ops = set()
    dirs = set()
    for raw in text.splitlines():
        s = raw.strip()
        if not s or s.startswith("#") or s.endswith(":"):
            continue
        if s.startswith("."):
            d = s.split()[0]
            dirs.add(d)
            if d not in SUPPORTED_DIRECTIVES:
                bad_dirs.add(d)
            continue
        parts = s.split()
        op = parts[0]
        if op == "lock" and len(parts) > 1:
            op = parts[1]
        ops.add(op)
        if op not in SUPPORTED_MNEMONICS:
            bad_ops.add(op)
    return bad_ops, bad_dirs, ops, dirs


def classify():
    entries = []
    bad_counts = {}
    bad_fixtures = 0
    for name, rel in corpus():
        rc, out, _err = c_emit(rel)
        if rc != 0:
            continue
        text = out.decode("utf-8", "replace")
        bad_ops, bad_dirs, ops, dirs = scan_asm(text)
        bad = sorted(bad_ops | bad_dirs)
        for tok in bad:
            bad_counts[tok] = bad_counts.get(tok, 0) + 1
        if bad:
            bad_fixtures += 1
        entries.append({
            "name": name,
            "rel": rel,
            "text": text,
            "bad": bad,
            "ops": ops,
            "dirs": dirs,
        })
    return entries, bad_counts, bad_fixtures


def first_diff(a, b):
    n = min(len(a), len(b))
    for i in range(n):
        if a[i] != b[i]:
            return i, a[i], b[i]
    if len(a) != len(b):
        return n, None, None
    return -1, None, None


def hex_context(data, off, radius=8):
    lo = max(0, off - radius)
    hi = min(len(data), off + radius)
    chunk = data[lo:hi]
    return " ".join(f"{x:02x}" for x in chunk)


def explain_impl_failure(stderr, text):
    msg = stderr.decode("utf-8", "replace").strip().splitlines()
    first = msg[0] if msg else ""
    bad_ops, bad_dirs, _ops, _dirs = scan_asm(text)
    missing = sorted(bad_ops | bad_dirs)
    parts = []
    if first:
        parts.append(first[:200])
    if missing:
        parts.append("未实现标记：" + " ".join(missing))
    m = re.search(r"unknown instruction (\S+)", first)
    if m:
        parts.append("未实现指令：" + m.group(1))
    m = re.search(r"unknown directive (\S+)", first)
    if m:
        parts.append("未实现伪指令：" + m.group(1))
    return " | ".join(parts)


def run_impl(impl, args, stdin_bytes=None):
    return subprocess.run(
        [impl] + args,
        input=stdin_bytes,
        capture_output=True,
        cwd=ROOT,
        timeout=120,
    )


def print_support():
    print("支持指令：" + " ".join(sorted(SUPPORTED_MNEMONICS)))
    print("支持伪指令：" + " ".join(sorted(SUPPORTED_DIRECTIVES)))


def cmd_inventory(args):
    entries, bad_counts, bad_fixtures = classify()
    total = len(entries)
    ok = total - bad_fixtures
    print(f"语料：compiler/tests/codegen/*.mortise {total}（C --emit 成功）")
    print(f"支持子集：{ok} 个夹具；不支持：{bad_fixtures} 个夹具")
    if bad_counts:
        tops = sorted(bad_counts.items(), key=lambda kv: (-kv[1], kv[0]))
        print("未实现标记：" + "、".join(f"{k} {v}" for k, v in tops))
    print_support()
    return 0


def pick_selected(args, entries=None):
    names = [n for n, _rel in corpus()]
    if args.only:
        want = [x.strip() for x in args.only.split(",") if x.strip()]
        unknown = [x for x in want if x not in names]
        if unknown:
            print("未知夹具：" + " ".join(unknown), file=sys.stderr)
            return None
        selected = want
    elif args.all_supported:
        if entries is None:
            entries, _bad, _bf = classify()
        selected = [e["name"] for e in entries if not e["bad"]]
    else:
        selected = list(DEFAULT_SELECTED)
        missing = [x for x in selected if x not in names]
        if missing:
            print("默认夹具缺失：" + " ".join(missing), file=sys.stderr)
            return None
    if args.limit:
        selected = selected[: args.limit]
    return selected


def cmd_check(args):
    impl = args.impl if os.path.isabs(args.impl) else os.path.join(ROOT, args.impl)
    if not os.path.exists(BIN):
        print(f"找不到 C 编译器：{BIN}", file=sys.stderr)
        return 2
    if not os.path.exists(impl):
        print(f"找不到实现：{impl}", file=sys.stderr)
        return 2

    entries = None
    if args.all_supported:
        entries, _bad_counts, _bf = classify()
    selected = pick_selected(args, entries)
    if selected is None:
        return 2

    tmp = tempfile.mkdtemp(prefix="selfhost-elf-diff-")
    by_name = {n: rel for n, rel in corpus()}
    file_ok = 0
    stdin_ok = 0
    fixtures_ok = 0
    diff_count = 0
    print(f"临时目录：{tmp}")
    for name in selected:
        rel = by_name[name]
        src = os.path.join("/", rel) if rel.startswith("/") else rel
        asm_path = os.path.join(tmp, "x.s")
        oracle_elf = os.path.join(tmp, name + ".oracle.elf")
        impl_elf = os.path.join(tmp, name + ".impl.elf")
        impl_stdin = os.path.join(tmp, name + ".stdin.elf")

        rc, err = emit_to(src, asm_path)
        if rc != 0:
            print(f"SKIP {name}：C --emit 失败：{err.decode('utf-8', 'replace').strip()[:160]}")
            continue
        asm_bytes = open(asm_path, "rb").read()
        text = asm_bytes.decode("utf-8", "replace")
        bad_ops, bad_dirs, _ops, _dirs = scan_asm(text)

        p = subprocess.run(
            [BIN] + ELF_FLAGS + [src, "-o", oracle_elf],
            capture_output=True, cwd=ROOT, timeout=60,
        )
        rc = p.returncode
        err = p.stderr
        if rc != 0:
            print(f"SKIP {name}：C --elf 失败：{err.decode('utf-8', 'replace').strip()[:160]}")
            continue
        oracle = open(oracle_elf, "rb").read()

        r_file = run_impl(impl, [asm_path, "-o", impl_elf])
        r_stdin = run_impl(impl, ["-o", impl_stdin], stdin_bytes=asm_bytes)
        file_ok_this = False
        stdin_ok_this = False

        for label, r, out_path in (("文件", r_file, impl_elf), ("stdin", r_stdin, impl_stdin)):
            if r.returncode != 0:
                reason = explain_impl_failure(r.stderr, text)
                print(f"FAIL {name} [{label}]：impl 退出码 {r.returncode}，{reason}")
                if bad_ops or bad_dirs:
                    print("  输入含未实现标记：" + " ".join(sorted(bad_ops | bad_dirs)))
                diff_count += 1
                continue
            if not os.path.exists(out_path):
                print(f"FAIL {name} [{label}]：impl 未写出 ELF")
                diff_count += 1
                continue
            data = open(out_path, "rb").read()
            off, x, y = first_diff(oracle, data)
            if off < 0:
                if label == "文件":
                    file_ok_this = True
                else:
                    stdin_ok_this = True
                continue
            diff_count += 1
            if x is None:
                print(f"FAIL {name} [{label}]：长度不同 oracle={len(oracle)} impl={len(data)}（首个差异偏移 {off}）")
            else:
                print(f"FAIL {name} [{label}]：首个差异字节 {off}（0x{off:x}）oracle=0x{x:02x} impl=0x{y:02x}")
                print(f"  oracle[{max(0, off - 8)}:{off + 8}]={hex_context(oracle, off)}")
                print(f"  impl  [{max(0, off - 8)}:{off + 8}]={hex_context(data, off)}")
        if file_ok_this:
            file_ok += 1
        if stdin_ok_this:
            stdin_ok += 1
        if file_ok_this and stdin_ok_this:
            fixtures_ok += 1
            print(f"PASS {name}：文件/stdin 逐字节一致 {len(oracle)} B")
        elif bad_ops or bad_dirs:
            print("  输入未实现标记：" + " ".join(sorted(bad_ops | bad_dirs)))

    all_ok = fixtures_ok == len(selected) and diff_count == 0
    print(f"比对结果(elf)：夹具 {fixtures_ok}/{len(selected)} 通过；文件 {file_ok}/{len(selected)}；stdin {stdin_ok}/{len(selected)}；差异 {diff_count}")
    if args.keep or not all_ok:
        print(f"保留临时目录：{tmp}")
    else:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0 if all_ok else 1


def main():
    ap = argparse.ArgumentParser(description="自持汇编器/ELF 写入对拍")
    ap.add_argument("--inventory", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl", default=DEFAULT_IMPL)
    ap.add_argument("--only", help="逗号分隔的夹具名")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--all-supported", action="store_true", help="自动选取汇编全部在支持范围内的夹具")
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    args = ap.parse_args()

    if args.check:
        return cmd_check(args)
    return cmd_inventory(args)


if __name__ == "__main__":
    sys.exit(main())
