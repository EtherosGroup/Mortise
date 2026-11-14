    .intel_syntax noprefix
    .global _start
_start:
    mov rax, -18446744073709551616
    mov edi, 0
    mov eax, 60
    syscall
