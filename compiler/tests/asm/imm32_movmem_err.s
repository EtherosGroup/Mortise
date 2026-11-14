# imm32 字段只有 32 位且**符号扩展**：越界必须报错（GNU as 同样拒绝）。
# 此前静默截断 → 内置汇编器接受、GNU as 报错，两条路径行为不一致。
    .intel_syntax noprefix
    .global _start
_start:
    mov qword ptr [rbp-8], 8589934591
    mov edi, 0
    mov eax, 60
    syscall
