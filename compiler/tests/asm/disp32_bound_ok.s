# 边界对照：有符号 32 位范围内的位移照常可用（含最小的 int32）
# 用 lea —— 只算地址、不解引用，否则 -2GB 处必然 SIGSEGV
    .intel_syntax noprefix
    .global _start
_start:
    lea rax, [rbp-2147483648]
    mov edi, 5
    mov eax, 60
    syscall
