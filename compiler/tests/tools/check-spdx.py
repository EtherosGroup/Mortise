#!/usr/bin/env python3
"""SPDX 短标识检查（Apache-2.0）

校验编译器源码（`src/*.c` / `src/*.h`）文件头第一行是
`/* SPDX-License-Identifier: Apache-2.0 */`——许可证全文在仓库根 `LICENSE`，
短标识让单个文件被复制/引用时也能自证许可

退出码：0 全部带标识；1 有缺失（打印文件清单与修复提示）
用法：python3 tests/tools/check-spdx.py
"""

import glob
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MARK = "SPDX-License-Identifier: Apache-2.0"


def main():
    files = sorted(glob.glob(os.path.join(ROOT, "src", "*.c")) + glob.glob(os.path.join(ROOT, "src", "*.h")))
    if not files:
        print("★ src/ 下没有 C 源文件")
        return 1
    missing = []
    for path in files:
        with open(path, encoding="utf-8") as fh:
            head = fh.readline()
        if MARK not in head:
            missing.append(os.path.relpath(path, ROOT))
    if missing:
        print("★ 以下文件头第一行缺 %s：" % MARK)
        for rel in missing:
            print("   ", rel)
        print("修复：在文件第一行加 `/* SPDX-License-Identifier: Apache-2.0 */`")
        return 1
    print("SPDX：%d 个编译器源文件头均为 Apache-2.0" % len(files))
    return 0


if __name__ == "__main__":
    sys.exit(main())
