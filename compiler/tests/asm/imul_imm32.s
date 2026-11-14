# imul r, imm32（0x69 分支：立即数超出 imm8 范围）
    .intel_syntax noprefix
    .global _start
_start:
    mov eax, 3
    imul eax, 300
    mov edi, eax
    mov eax, 60
    syscall
