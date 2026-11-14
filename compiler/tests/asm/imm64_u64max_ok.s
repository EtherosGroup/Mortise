# u64 上限的位模式必须完整：0xFFFF…>>63 == 1（此前 strtoll 饱和成 INT64_MAX → 得 0）
    .intel_syntax noprefix
    .global _start
_start:
    mov rax, 18446744073709551615
    mov cl, 63
    shr rax, cl
    mov edi, eax
    mov eax, 60
    syscall
