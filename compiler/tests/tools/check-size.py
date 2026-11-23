#!/usr/bin/env python3
"""产物体积预算（防止码生/标准库改动让产物意外膨胀）

阈值刻意留足余量（当前实测值的 ~2×）：失败只说明「显著变大」，需要人工确认为何
基准（实测，含 --gc 的类/方法裁剪、泛型骨架 P0 与函数体去重 ICF P1）：
  hello（最小程序）           11 934 B
  wordcount --stdlib（隐含 gc） 20 141 B
  grep --stdlib                25 482 B
  jsoncfg --stdlib             46 608 B
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.path.join(ROOT, "build", "mortisec")
STDLIB = os.path.join(ROOT, "..", "stdlib", "mortise", "lang")
EXAMPLES = os.path.join(ROOT, "..", "examples")

HELLO = 'package app;\ns32 main() { return 0; }\n'


def build(args, out):
    p = subprocess.run([BIN, "--elf"] + args + ["-o", out], capture_output=True)
    if p.returncode != 0:
        print("构建失败：", " ".join(args), p.stderr.decode("utf-8", "replace")[:200])
        return None
    return os.path.getsize(out)


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    tmp = tempfile.mkdtemp(prefix="mortise-size-check-")
    hello = os.path.join(tmp, "hello.mortise")
    with open(hello, "w", encoding="utf-8") as fh:
        fh.write(HELLO)
    cases = [
        ("hello（最小程序）", [hello], 20 * 1024),
        ("wordcount --stdlib", ["--stdlib", STDLIB, os.path.join(EXAMPLES, "wordcount.mortise")], 40 * 1024),
        ("grep --stdlib", ["--stdlib", STDLIB, os.path.join(EXAMPLES, "grep.mortise")], 50 * 1024),
        ("jsoncfg --stdlib", ["--stdlib", STDLIB, os.path.join(EXAMPLES, "jsoncfg.mortise")], 80 * 1024),
    ]
    bad = 0
    parts = []
    # 注释里的类名不能影响 GC 裁剪（修）：
    # `--gc` 的类裁剪用「文本是否出现该标识符」判断某个类是否被引用，但原先**注释里的出现
    # 也算引用** ⇒ 注释提到某个类名就会让该类被保留、产物变大（实测 25 540 B → 56 145 B）
    # 这里把同一段程序写成两种输入：注释提到库里的类 vs 不提，尺寸必须一致
    cmt_dir = os.path.join(tmp, "gccmt")
    os.makedirs(cmt_dir, exist_ok=True)
    methods = "\n".join(f"    public s32 m{i}(s32 a) {{ return a + {i}; }}" for i in range(30))
    with open(os.path.join(cmt_dir, "lib.mortise"), "w", encoding="utf-8") as fh:
        fh.write("package p;\nlibrary namespace x;\npublic class Big {\n    public s32 v;\n"
                 + methods + "\n}\n")
    with open(os.path.join(cmt_dir, "main.mortise"), "w", encoding="utf-8") as fh:
        fh.write("package app;\ns32 main() { return 0; }\n")
    with open(os.path.join(cmt_dir, "anno.mortise"), "w", encoding="utf-8") as fh:
        # 注释里提到 Big，但代码里从不使用它（helper 也不被调用）
        fh.write("package app;\n/* 这里提到 Big，纯注释。 */\ns32 helper() { return 1; }\n")
    size_cmt = build(["--stdlib", cmt_dir,
                      os.path.join(cmt_dir, "anno.mortise"),
                      os.path.join(cmt_dir, "main.mortise")], os.path.join(tmp, "c.elf"))
    with open(os.path.join(cmt_dir, "anno.mortise"), "w", encoding="utf-8") as fh:
        fh.write("package app;\ns32 helper() { return 1; }\n")
    size_plain = build(["--stdlib", cmt_dir,
                        os.path.join(cmt_dir, "anno.mortise"),
                        os.path.join(cmt_dir, "main.mortise")], os.path.join(tmp, "p.elf"))
    if size_cmt is None or size_plain is None:
        print("FAIL(size): 注释裁剪回归用例构建失败")
        bad += 1
    elif size_cmt != size_plain:
        print(f"FAIL(size): 注释里的类名影响了 GC 裁剪（含注释 {size_cmt} B ≠ 无注释 {size_plain} B）")
        bad += 1
    else:
        parts.append(f"注释不影响裁剪={size_cmt}B")

    for name, args, limit in cases:
        size = build(args, os.path.join(tmp, "a.elf"))
        if size is None:
            bad += 1
            continue
        if size > limit:
            print(f"FAIL(size): {name} = {size} B > 预算 {limit} B")
            bad += 1
        else:
            parts.append(f"{name}={size}B")
    if not bad:
        print("PASS(size): 产物在预算内（" + "，".join(parts) + "）")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
