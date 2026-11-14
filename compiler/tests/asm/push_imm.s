.intel_syntax noprefix
.global _start
.section .text
_start:
    push 0                  /* 此前被编成 push rax */
    push 7
    pop rdi
    mov eax, 60
    syscall
