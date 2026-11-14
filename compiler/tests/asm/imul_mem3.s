# 3 操作数 imul 的**内存 src**（rip 相对）——修复前被编成 `[rdi]` 并 SIGSEGV。
# 两个分支都覆盖：imm8（tail=1）与 imm32（tail=4）。
#   7*3 = 21；再 7*300 = 2100 → 退出码取低 8 位 = 52
    .intel_syntax noprefix
    .global _start
_start:
    imul eax, dword ptr [rip + var], 3
    imul eax, dword ptr [rip + var], 300
    mov edi, eax
    mov eax, 60
    syscall
var:
    .quad 7
