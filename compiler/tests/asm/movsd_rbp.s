.intel_syntax noprefix
.global _start
.section .text
_start:
    push rbp
    mov rbp, rsp
    sub rsp, 256
    mov eax, 9
    cvtsi2sd xmm0, eax
    movsd [rbp-200], xmm0
    movsd xmm1, [rbp-200]
    cvttsd2si eax, xmm1
    mov edi, eax
    mov eax, 60
    syscall
