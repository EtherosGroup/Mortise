# disp32 是符号扩展的 32 位字段：越界必须报错（GNU as 同样拒绝）。
# 此前解析处 (int) 截断 + 低 4 字节照写 → 静默编出错值。
    .intel_syntax noprefix
    .global _start
_start:
    mov rax, [rbp+4294967296]
    mov edi, 0
    mov eax, 60
    syscall
