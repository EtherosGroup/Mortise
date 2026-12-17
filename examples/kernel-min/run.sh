#!/usr/bin/env bash
# 无头运行 kernel.elf；isa-debug-exit 把 kmain 返回值变成 QEMU 退出码
set -eu

cd "$(dirname "$0")"
ELF=build/kernel.elf

[ -f "$ELF" ] || { echo "错误：缺少产物：$ELF（先运行 build.sh）" >&2; exit 1; }
command -v qemu-system-x86_64 >/dev/null 2>&1 || { echo "错误：缺少 qemu-system-x86_64" >&2; exit 1; }
command -v timeout >/dev/null 2>&1 || { echo "错误：缺少 timeout" >&2; exit 1; }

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
    124) echo "KERNEL_FAIL 超时：QEMU 10s 内未退出" ;;
    3)   echo "KERNEL_FAIL multiboot magic 不符（kmain 返回 1）" ;;
    103) echo "KERNEL_FAIL IDT / IDTR 初始化失败（init_idt 返回非 0）" ;;
    5)   echo "KERNEL_FAIL VGA 指针为空（kmain 返回 2）" ;;
    7)   echo "KERNEL_FAIL VGA 回读不符（kmain 返回 3）" ;;
    97)  echo "KERNEL_FAIL 中断未触发：处理函数未执行（退出码 97）" ;;
    99)  echo "KERNEL_FAIL 中断处理函数返回值不符（退出码 99）" ;;
    101) echo "KERNEL_FAIL 中断处理函数未写帧标记（退出码 101）" ;;
    *)   echo "KERNEL_FAIL QEMU 退出码 $rc" ;;
esac
exit 1
