# LEA 内存操作数 base+index（SIB）编码：此前 [base+index] 的变址被当 disp 解析 → 静默丢变址
    .intel_syntax noprefix
    .global _start
    jmp .Lcode
.buf:
    .asciz "ABCDE"
.Lcode:
_start:
    lea rax, [rip + .buf]
    mov ecx, 2
    lea rax, [rax + rcx]
    movzx edi, byte ptr [rax]
    mov eax, 60
    syscall
