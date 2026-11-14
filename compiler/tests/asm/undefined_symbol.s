    .intel_syntax noprefix
    .global _start
_start:
    mov eax, dword ptr [rip + nosuchsym]
    mov edi, eax
    mov eax, 60
    syscall
