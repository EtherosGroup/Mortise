# 8 位 ALU 立即数形式（`cmp byte ptr [mem], imm8`）：必须编成 0x80 /7 ib，
# 早期误编成 0x83（dword）→ 比较了 4 字节（第 748 轮实测：sys::getenv 的 '=' 判断失效）
    .intel_syntax noprefix
    .global _start
_start:
    lea rcx, [rip + buf]
    cmp byte ptr [rcx], 61        # '=' → ZF=1
    jne .Lfail1
    cmp byte ptr [rcx], 62        # '>' → ZF=0
    je .Lfail2
    mov edi, 7
    mov eax, 60
    syscall
.Lfail1:
    mov edi, 8
    mov eax, 60
    syscall
.Lfail2:
    mov edi, 9
    mov eax, 60
    syscall
.section .rodata
buf:
    .byte 61
