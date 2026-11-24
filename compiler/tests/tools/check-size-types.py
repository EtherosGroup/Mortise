#!/usr/bin/env python3
"""尺寸类类型的类型约定检查（规范 §3.2）：长度/容量/个数必须用 `usize`，下标哨兵用 `ssize`

## 为什么需要这条门禁

`s32` 与 `usize`/`ssize` **全部可隐式转换**，所以把长度写成 `s32` 编译器**不会报错** ——
这类「语义对但类型不精确」的问题只能靠约定或人眼发现

实测代价：定下「容器尺寸统一 `usize`」时**只扫了标准库**，
于是示例、编辑器样例、以及后续新写的夹具与文档示例里长期留着 `s32`；
更隐蔽的是标准库自己也有遗漏 —— `strings::length()`（同族的 `String.length()` 是
`usize`）、`strings::countChar()`。全是用户读代码时一眼看出来的

（这条门禁最先抓到的三处正是三个标量容器 `IntList`/`Int64List`/`FloatList` 的
`capacity()`；那三个类已整体删除，改由 `List<T>` 统一提供。）

## 检查范围（只查**跨单元契约**，不查函数内部）

1. `public` 函数/方法的**返回类型**：名字是尺寸语义（length/count/size/capacity/…）
   却声明为 `s32`/`s64`
2. `public` / `self` 字段：名字是尺寸语义却声明为 `s32`/`s64`

**故意不查函数体内的局部变量** —— 那里不构成契约，且数量极多（实测标准库 60+ 处），
强行统一只会制造噪音、挡住真正的调用方可见问题

**也不查 `ssize`**：下标用 `ssize` 是正确写法（`-1` 哨兵），不属于违规

## 允许的例外

- 位计数类 API（`popcount*` / `parity`）按位运算语义返回窄类型是合理的 ——
  它们不是「尺寸」而是「位模式属性」。列入 `ALLOW` 名单并注明理由
- `compare` 返回 `s32`（-1/0/1 三值）不是尺寸

退出码：0 全部合规；1 有违规（逐个打印 file:line + 建议改法）
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
STDLIB = os.path.join(ROOT, "mortise", "stdlib") if False else os.path.join(
    os.path.dirname(ROOT), "stdlib", "mortise", "lang")

# 尺寸语义的名字（按前缀匹配，`count` 也匹配 `countChar`/`countLines`）
SIZE_NAMES = r"(?:length|len|count|size|capacity|cap|used|bytes|chars|lines|elements|items|entries|slots)"

# `public <ret> <name>(` —— 只看公开 API 的返回类型
RET = re.compile(r"^\s*public\s+(s32|s64)\s+(" + SIZE_NAMES + r"[A-Za-z0-9_]*)\s*\(", re.I)
# `public|self <ret> <name>;` 或 `= ...` —— 看字段
FLD = re.compile(r"^\s*(?:public|self)\s+(s32|s64)\s+(" + SIZE_NAMES + r")\s*[;=]", re.I)

# 允许的例外：name -> 理由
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
