# .asciz 的转义族：\t \r \0 \\ \" \' \xNN（十六进制）与未知转义的 default
# 逐字节累加其值；退出码取低 8 位：9+13+0+92+34+39+65+113 = 365 → 109
    .intel_syntax noprefix
    .global _start
_start:
    lea rsi, [msg]
    xor edi, edi
    movzx eax, byte ptr [rsi+1]
    add edi, eax
    movzx eax, byte ptr [rsi+3]
    add edi, eax
    movzx eax, byte ptr [rsi+5]
    add edi, eax
    movzx eax, byte ptr [rsi+7]
    add edi, eax
    movzx eax, byte ptr [rsi+9]
    add edi, eax
    movzx eax, byte ptr [rsi+11]
    add edi, eax
    movzx eax, byte ptr [rsi+13]
    add edi, eax
    movzx eax, byte ptr [rsi+15]
    add edi, eax
    mov eax, 60
    syscall
msg:
    .asciz "A\tB\rC\0D\\E\"F\'G\x41H\qI"
