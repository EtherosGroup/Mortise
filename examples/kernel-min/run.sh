#!/usr/bin/env bash
# 无头运行 kernel.elf；isa-debug-exit 把 kmain 返回值变成 QEMU 退出码
set -eu

cd "$(dirname "$0")"
ELF=build/kernel.elf

[ -f "$ELF" ] || { echo "错误：产物缺失：$ELF" >&2; echo "构建：build.sh" >&2; exit 1; }
command -v qemu-system-x86_64 >/dev/null 2>&1 || { echo "错误：工具缺失：qemu-system-x86_64" >&2; exit 1; }
command -v timeout >/dev/null 2>&1 || { echo "错误：工具缺失：timeout" >&2; exit 1; }

# 成功路径最终写 0x2A；QEMU 退出码 (0x2A << 1) | 1 = 85
set +e
timeout 10s qemu-system-x86_64 \
    -kernel "$ELF" \
    -display none \
    -serial none \
    -monitor none \
    -no-reboot \
    -m 64M \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04
rc=$?
set -e

if [ "$rc" -eq 85 ]; then
    echo "KERNEL_OK"
    exit 0
fi

case "$rc" in
    124) echo "错误：超时：QEMU 10s" ;;
    3)   echo "错误：multiboot magic 不符：kmain 返回值 1" ;;
    103) echo "错误：IDT / IDTR 初始化失败：init_idt 返回值非 0" ;;
    5)   echo "错误：VGA 指针为空：kmain 返回值 2" ;;
    7)   echo "错误：VGA 回读不符：kmain 返回值 3" ;;
    97)  echo "错误：中断未触发：处理函数未执行（退出码 97）" ;;
    99)  echo "错误：中断处理函数返回值不符：QEMU 退出码 99" ;;
    101) echo "错误：帧标记未写回：QEMU 退出码 101" ;;
    *)   echo "错误：QEMU 退出码：$rc" ;;
esac
exit 1
