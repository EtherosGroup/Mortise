    .intel_syntax noprefix
    .global _start
_start:
    frobnicate eax
    mov edi, 0
    mov eax, 60
    syscall
