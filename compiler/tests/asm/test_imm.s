# test r/m, imm（F7 /0 id）
    .intel_syntax noprefix
    .global _start
_start:
    mov eax, 5
    test eax, 5
    mov edi, eax
    mov eax, 60
    syscall
