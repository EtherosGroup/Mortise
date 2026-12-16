#!/usr/bin/env bash
# 构建最小内核样例：kernel.mortise --obj → boot.S → ld -T linker.ld → ELF32 容器
set -eu

cd "$(dirname "$0")"
ROOT=$(cd ../.. && pwd)
MORTISEC=${MORTISEC:-"$ROOT/compiler/build/mortisec"}
OUT=build

[ -x "$MORTISEC" ] || { echo "错误：缺少编译器：$MORTISEC" >&2; exit 1; }
for t in gcc ld objcopy nm readelf; do
    command -v "$t" >/dev/null 2>&1 || { echo "错误：缺少工具：$t" >&2; exit 1; }
done

mkdir -p "$OUT"

"$MORTISEC" --obj kernel.mortise -o "$OUT/kernel.o"
gcc -c -m64 -nostdlib boot.S -o "$OUT/boot.o"

# 先按 ELF64 链接；QEMU 的 multiboot 加载器只收 32 位 ELF，再把最终镜像
# 重封成 ELF32 容器；代码与地址不变，内核自己切长模式
ld -T linker.ld -e _start -z max-page-size=0x1000 --build-id=none \
    -o "$OUT/kernel64.elf" "$OUT/boot.o" "$OUT/kernel.o"
objcopy -O elf32-i386 "$OUT/kernel64.elf" "$OUT/kernel.elf"

echo "kernel.o 未定义符号"
nm -u "$OUT/kernel.o"

extra=$(nm -u "$OUT/kernel.o" | awk '{print $2}' | grep -vxE '__cleanup_top|__throw_clean' || true)
if [ -n "$extra" ]; then
    echo "错误：kernel.o 存在 boot.S 未提供的运行时引用" >&2
    echo "$extra" | sed 's/^/  /' >&2
    exit 1
fi

if ! LC_ALL=C readelf -h "$OUT/kernel.elf" | grep -q 'ELF32'; then
    echo "错误：kernel.elf 不是 QEMU multiboot 可加载的 ELF32 容器" >&2
    exit 1
fi

if LC_ALL=C readelf -SW "$OUT/kernel.elf" | grep -q '\.mortise'; then
    echo "错误：.mortise 节仍留在 kernel.elf" >&2
    exit 1
fi

echo "kernel.elf 节信息"
LC_ALL=C readelf -SW "$OUT/kernel.elf"
