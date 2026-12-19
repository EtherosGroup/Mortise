# 8 位 ALU 形式（or/and/xor al, r8）：基码 0x08/0x20/0x30，不能落成 32 位形式
    .intel_syntax noprefix
    .global _start
_start:
    mov eax, 0
    cmp eax, 1       # 0xFF 低字节 8 个 1 → PF=1
    setp al          # al=1
    mov cl, 2
    or al, cl        # al=3
    mov dl, 1
    and al, dl       # al=1
    mov bl, 3
    xor al, bl       # al=2
    movzx edi, al
    mov eax, 60
    syscall
