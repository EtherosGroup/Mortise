# setp/setnp/jp/jnp 编码（NaN 比较的修法依赖它们）
# 0-1 的低字节 0xFF 有 8 个 1 → PF=1 → setp=1；1-0 = 1（奇校验）→ PF=0 → setnp=1
    .intel_syntax noprefix
    .global _start
_start:
    mov eax, 0
    cmp eax, 1
    setp al
    movzx ecx, al
    mov eax, 1
    cmp eax, 0
    setnp al
    movzx edx, al
    cmp ecx, edx
    jnp .Lbad
    mov edi, ecx
    add edi, edx
    mov eax, 60
    syscall
.Lbad:
    mov edi, 99
    mov eax, 60
    syscall
