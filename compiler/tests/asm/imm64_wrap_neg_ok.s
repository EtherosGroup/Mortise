# 负值按模 2^64 绕回（GNU as 语义）：-18446744073709551615 → 1
    .intel_syntax noprefix
    .global _start
_start:
    mov rax, -18446744073709551615
    mov edi, eax
    mov eax, 60
    syscall
