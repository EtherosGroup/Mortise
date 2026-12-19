# 立即数幅度 ≥ 2^64 必须报错（GNU as 同样拒绝；内置此前 strtoll 饱和 → 静默错值）
    .intel_syntax noprefix
    .global _start
_start:
    mov rax, 18446744073709551616
    mov edi, 0
    mov eax, 60
    syscall
