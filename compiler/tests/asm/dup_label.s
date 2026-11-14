# 同一符号定义两次：内置汇编器此前静默覆盖（GNU as 会报 symbol already defined）。
# 夹具按 .err 断言必须拒绝并给出这条消息。
    .intel_syntax noprefix
    .global _start
_start:
    xor edi, edi
    mov eax, 60
    syscall
_start:
    mov edi, 7
    mov eax, 60
    syscall
