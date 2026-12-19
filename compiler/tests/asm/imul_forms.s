# imul 的**可用**形式：2 操作数（寄存器 / 内存）
# eax=2；imul eax, ecx（ecx=7）→ 14；imul eax, [rip+var]（var=7）→ 98
    .intel_syntax noprefix
    .global _start
_start:
    mov eax, 2
    mov ecx, 7
    imul eax, ecx
    imul eax, dword ptr [rip + var]
    mov edi, eax
    mov eax, 60
    syscall
var:
    .quad 7
