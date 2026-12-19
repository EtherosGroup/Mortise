# 边界对照：有符号 32 位范围内的写法必须照常可用（GNU as 也接受）
    .intel_syntax noprefix
    .global _start
_start:
    push -1                 # imm8 形式：-1 走 0x6A
    pop rdi
    add rax, -1             # imm8 形式
    mov eax, 60
    syscall
