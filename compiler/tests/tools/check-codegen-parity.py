#!/usr/bin/env python3
"""两条后端路径的**指令级等价**回归：同一份 `.mortise`（或同一组多文件），
  A 路径 `--elf`：内置汇编器 + 可执行 ELF 写入器
  B 路径 `--emit` → gcc -c → ld（GNU as 编码）
归一化后逐条比较反汇编指令序列

覆盖输入：`tests/{codegen,bounds,stdlib}/*.mortise`（单文件）+ `tests/multi/*.files`（多文件组，
按空白拆词 —— 每行是空格分隔的多个文件名）；构建失败者算「跳过」（负向用例）
当前规模：246 个用例比对 / 18 个跳过

归一化只抹掉**地址相关**与**填充**：符号注解、RIP 相对/绝对地址、立即数取值、对齐填充
（nop / add %al,(%rax) / int3 / xchg %ax,%ax / data16）。保留的是**指令形状**
（助记符 + 操作数类型）—— 编码差异（历史上有过 `shl reg,cl` 只发 D1）会在这里现形
立即数**取值**的正确性由退出码断言（tests/codegen/*.exit）与文档示例负责

`--elf` 产物没有节表（只有程序头），故按 LOAD R E 段从文件里切出代码，再用
`objdump -D -b binary` 反汇编
"""
import os
import re
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# 尊重 Makefile 传入的 `BIN=`（默认仍是普通构建）：否则本目标的执行不计入覆盖率
# （查明，与 check-determinism.py 同源）
_BIN_ENV = os.environ.get("BIN")
BIN = (os.path.join(ROOT, _BIN_ENV) if _BIN_ENV and not os.path.isabs(_BIN_ENV)
       else (_BIN_ENV or os.path.join(ROOT, "build", "mortisec")))
WORK = "/tmp/mortise-codegen-parity"
PAD = re.compile(r"^(nop|add\s+%al,\(%rax\)|int3|xchg\s+%ax,%ax|data16|rex\.W?)")
HDR = re.compile(r"\s+[0-9a-f]+:\s+(?:[0-9a-f]{2} )+\s*(.*)$")


def norm(t):
    t = t.split("#")[0].strip()
    t = re.sub(r"<[^>]*>", "", t)                    # 符号注解
    t = re.sub(r"0x[0-9a-f]+\(%rip\)", "T", t)      # RIP 相对（与绝对地址同属"地址渲染"）
    # 立即数 / 绝对地址统一成一个占位符：同一操作数在两侧的渲染不同
    # （`--elf` 侧带 `0x` 前缀，GNU as 侧对已解析目标打印裸十六进制），不能贴不同标记
    t = re.sub(r"\$?0x[0-9a-f]+", "T", t)
    t = re.sub(r"\$\-?[0-9]+\b", "T", t)
    t = re.sub(r"\b[0-9a-f]{4,}\b", "T", t)
    t = re.sub(r"\s+", " ", t)
    return t.strip()


def disasm(text, binary, vma=0):
    args = ["objdump", "-D", "-b", "binary", "-m", "i386:x86-64", "--adjust-vma=%#x" % vma, text] \
        if binary else ["objdump", "-d", text]
    out = subprocess.run(args, capture_output=True, text=True).stdout
    ins = []
    for line in out.splitlines():
        m = HDR.match(line)
        if not m:
            continue
        t = norm(m.group(1))
        if t and not PAD.match(t):
            ins.append(t)
    return ins


def elf_text(path):
    """从 `--elf` 产物里切出第一个可执行 LOAD 段，返回 (字节, vaddr)"""
    b = open(path, "rb").read()
    phoff = struct.unpack_from("<Q", b, 0x20)[0]
    entsize = struct.unpack_from("<H", b, 0x36)[0]
    phnum = struct.unpack_from("<H", b, 0x38)[0]
    for i in range(phnum):
        o = phoff + i * entsize
        ptype, flags = struct.unpack_from("<II", b, o)
        off, vaddr, _pa, filesz = struct.unpack_from("<QQQQ", b, o + 8)
        if ptype == 1 and (flags & 1):
            return b[off:off + filesz], vaddr
    raise RuntimeError("没有可执行 LOAD 段: " + path)


def build(name, src):
    elf = os.path.join(WORK, name + ".elf")
    s = os.path.join(WORK, name + ".s")
    o = os.path.join(WORK, name + ".o")
    g = os.path.join(WORK, name + ".gcc")
    if subprocess.run([BIN, "--elf", src, "-o", elf], capture_output=True).returncode != 0:
        return None, None, "路径 A（--elf）失败"
    p = subprocess.run([BIN, "--emit", src], capture_output=True)
    if p.returncode != 0:
        return None, None, "路径 B（--emit）失败"
    asm = p.stdout.decode("utf-8", "replace")
    # 与套件同构：_start 里的 hlt 换成 exit 系统调用（用户态跑会崩）
    with open(s, "w", encoding="utf-8") as fh:
        fh.write(re.sub(r"^    hlt$", "    mov edi, eax\n    mov eax, 60\n    syscall", asm, count=1, flags=re.M))
    if subprocess.run(["gcc", "-c", s, "-o", o], capture_output=True).returncode != 0:
        return None, None, "路径 B gcc -c 失败"
    if subprocess.run(["ld", o, "-o", g], capture_output=True).returncode != 0:
        return None, None, "路径 B ld 失败"
    return elf, g, None


def collect():
    """(名字, 源文件列表) 的清单：单文件用例 + `.files` 多文件组

    `.files` 每行是**空格分隔的多个文件名**（Makefile 用 cat + 词拆分读），按行拆会把整行当成
    一个含空格的文件名 —— 这个坑在诊断扫描器上踩过一次，这里同样按空白拆
    """
    cases = []
    for d in ("codegen", "bounds", "stdlib"):
        p = os.path.join(ROOT, "tests", d)
        if not os.path.isdir(p):
            continue
        for f in sorted(os.listdir(p)):
            if f.endswith(".mortise"):
                cases.append((d + "/" + os.path.splitext(f)[0], [os.path.join(p, f)]))
    mp = os.path.join(ROOT, "tests", "multi")
    if os.path.isdir(mp):
        for f in sorted(os.listdir(mp)):
            if not f.endswith(".files"):
                continue
            files = []
            with open(os.path.join(mp, f), encoding="utf-8") as fh:
                for ln in fh:
                    if ln.strip().startswith("#"):
                        continue
                    files += ln.split()
            if files:
                cases.append(("multi/" + f[:-6], [os.path.join(mp, x) for x in files]))
    return cases


def build_multi(name, srcs):
    """多文件组：所有文件一起交给两条路径（与套件的 test-multi 同构）"""
    key = name.replace("/", "_")
    elf = os.path.join(WORK, key + ".elf")
    s = os.path.join(WORK, key + ".s")
    o = os.path.join(WORK, key + ".o")
    g = os.path.join(WORK, key + ".gcc")
    if subprocess.run([BIN, "--elf"] + srcs + ["-o", elf], capture_output=True).returncode != 0:
        return None, None, "路径 A（--elf）失败"
    p = subprocess.run([BIN, "--emit"] + srcs, capture_output=True)
    if p.returncode != 0:
        return None, None, "路径 B（--emit）失败"
    asm = p.stdout.decode("utf-8", "replace")
    with open(s, "w", encoding="utf-8") as fh:
        fh.write(re.sub(r"^    hlt$", "    mov edi, eax\n    mov eax, 60\n    syscall", asm, count=1, flags=re.M))
    if subprocess.run(["gcc", "-c", s, "-o", o], capture_output=True).returncode != 0:
        return None, None, "路径 B gcc -c 失败"
    if subprocess.run(["ld", o, "-o", g], capture_output=True).returncode != 0:
        return None, None, "路径 B ld 失败"
    return elf, g, None


def main():
    os.makedirs(WORK, exist_ok=True)
    cases = collect()
    bad = skipped = 0
    for f, srcs in cases:
        os.makedirs(WORK, exist_ok=True)
        if len(srcs) == 1:
            elf, g, err = build(f.replace("/", "_"), srcs[0])
        else:
            elf, g, err = build_multi(f, srcs)
        if err:
            # 负向用例（sema/codegen 报错）不参与比对
            skipped += 1
            continue
        code, vma = elf_text(elf)
        t = os.path.join(WORK, "text.bin")
        with open(t, "wb") as fh:
            fh.write(code)
        a = disasm(t, True, vma)
        b = disasm(g, False)
        if a == b:
            continue
        bad += 1
        print("★指令序列不一致：%s（A %d 条 / B %d 条）" % (f, len(a), len(b)))
        for i in range(min(len(a), len(b))):
            if a[i] != b[i]:
                print("   第 %d 条：A=%s  B=%s" % (i + 1, a[i], b[i]))
                break
        else:
            print("   前 %d 条一致，长度不同" % min(len(a), len(b)))
    print("指令级等价：%d 个用例比对，%d 个不一致，%d 个跳过（负向/构建失败）" % (len(cases) - skipped, bad, skipped))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
