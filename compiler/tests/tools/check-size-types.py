#!/usr/bin/env python3
"""尺寸类类型的类型约定检查（规范 §3.2）：长度 / 容量 / 个数用 `usize`，下标哨兵用 `ssize`

`s32` 与 `usize` / `ssize` 全部可隐式转换，长度写成 `s32` 时编译器不报错
「语义对但类型不精确」只能靠门禁或人眼发现

检查范围（跨单元契约，不含函数内部）：
  1 `public` 函数 / 方法的返回类型：名字为尺寸语义（length / count / size / capacity / …）
    却声明 `s32` / `s64`
  2 `public` / `self` 字段：名字为尺寸语义却声明 `s32` / `s64`
不在范围：
  函数体内的局部变量（不构成契约；标准库实测 60+ 处）
  `ssize`（下标 `-1` 哨兵的正确写法）
例外（`ALLOW` 名单）：
  `popcount*` / `parity` 等位计数 API：按位运算语义返回窄类型，属性为位模式而非尺寸
  `compare` 的 `s32`：-1 / 0 / 1 三值比较

历史：
  容器尺寸统一 `usize` 时只扫了标准库，示例、编辑器样例与后续夹具长期留 `s32`
  `strings::length()`、`strings::countChar()` 为标准库自身的遗漏
  该门禁抓到的三处为 `IntList` / `Int64List` / `FloatList` 的 `capacity()`
  这三个类删除，改由 `List<T>` 统一提供

退出码：0 全部合规；1 有违规（逐条打印 file:line）
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
STDLIB = os.path.join(os.path.dirname(ROOT), "stdlib", "mortise")

# 尺寸语义的名字（按前缀匹配，`count` 也匹配 `countChar`/`countLines`）
SIZE_NAMES = r"(?:length|len|count|size|capacity|cap|used|bytes|chars|lines|elements|items|entries|slots)"

# `public <ret> <name>(` —— 公开 API 的返回类型
RET = re.compile(r"^\s*public\s+(s32|s64)\s+(" + SIZE_NAMES + r"[A-Za-z0-9_]*)\s*\(", re.I)
# `public|self <ret> <name>;` 或 `= ...` —— 字段
FLD = re.compile(r"^\s*(?:public|self)\s+(s32|s64)\s+(" + SIZE_NAMES + r")\s*[;=]", re.I)

# 例外项：name → 理由
ALLOW = {
    "popcount64": "位计数（按位运算语义，不是元素个数）",
    "popcount32": "位计数（按位运算语义，不是元素个数）",
    "parity": "奇偶位属性（不是元素个数）",
    "compare": "三值比较（-1/0/1），不是尺寸",
}


def main():
    if not os.path.isdir(STDLIB):
        print("FAIL(size-types): 找不到标准库目录 " + STDLIB)
        return 1
    files = []
    for dirpath, _dirnames, filenames in os.walk(STDLIB):
        for fn in sorted(filenames):
            if fn.endswith(".mortise"):
                files.append(os.path.join(dirpath, fn))
    files.sort()

    bad = []
    for path in files:
        try:
            lines = open(path, encoding="utf-8").read().split("\n")
        except OSError:
            continue
        for no, line in enumerate(lines, 1):
            st = line.strip()
            if st.startswith(("*", "/*", "//")):
                continue
            m = RET.match(line) or FLD.match(line)
            if not m:
                continue
            name = m.group(2)
            if name in ALLOW:
                continue
            kind = "返回类型" if RET.match(line) else "字段"
            bad.append((os.path.relpath(path, os.path.dirname(ROOT)), no, m.group(1), name, kind, st[:72]))

    if bad:
        print("FAIL(size-types): %d 处尺寸类%s仍是 s32/s64（应为 usize）" % (len(bad), "API/字段"))
        for rel, no, ty, name, kind, txt in bad:
            print("  %s:%d  %s %s（%s）" % (rel, no, ty, name, kind))
            print("      %s" % txt)
        print("  说明：规范 §3.2 要求长度/容量/个数用 `usize`；s32 能隐式互转，编译器不会报错，")
        print("        所以靠这条门禁兜住。下标（可为 -1）用 `ssize`。")
        return 1

    print("PASS(size-types): 标准库 %d 个文件的公开尺寸类 API 与字段均使用 usize/ssize" % len(files))
    return 0


if __name__ == "__main__":
    sys.exit(main())
