    .intel_syntax noprefix
    .global _start
_start:
    .long 1
    mov edi, 0
    mov eax, 60
    syscall
