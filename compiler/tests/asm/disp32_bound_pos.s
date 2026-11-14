# 正的边界：+2147483647 也应可用（同样用 lea）
    .intel_syntax noprefix
    .global _start
_start:
    lea rax, [rbp+2147483647]
    mov edi, 6
    mov eax, 60
    syscall
