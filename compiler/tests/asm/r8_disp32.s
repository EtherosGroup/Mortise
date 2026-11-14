.intel_syntax noprefix
.global _start
.section .text
_start:
    push rbp
    mov rbp, rsp
    sub rsp, 256
    mov rax, 42
    mov [rbp-192], rax
    mov r8, [rbp-192]        /* 复核 S1 根因：enc_mem 不掩 ModRM.reg 时这里会丢 disp32 */
    mov r9, [rbp-208]
    mov rdi, r8
    mov eax, 60
    syscall
