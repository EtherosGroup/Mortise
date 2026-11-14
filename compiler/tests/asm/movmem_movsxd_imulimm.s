# mov [mem], reg（内存目的地/寄存器源）· movsxd（0x63）· imul 带立即数（0xF7 /5 ib）
# eax=7 → 存入 [rsp+4] 再读回 → movsxd → eax=3 → imul eax, 5 = 15
    .intel_syntax noprefix
    .global _start
    .section .data
msg:
    .asciz "x\ny"          # .asciz 的 \n 转义（case 'n'）
    .section .text
_start:
    sub rsp, 16
    mov eax, 7
    mov dword ptr [rsp + 4], eax
    mov eax, dword ptr [rsp + 4]
    movsxd rax, eax
    mov eax, 3
    imul eax, 5
    mov edi, eax
    mov eax, 60
    syscall
