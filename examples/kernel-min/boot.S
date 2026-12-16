/*
 * 最小内核样例启动路径：Multiboot v1 → 32 位保护模式 → 64 位长模式 → kmain
 *
 * 链接脚本把加载基址固定在 1 MiB，只恒等映射前 2 MiB
 * 页表、栈、IDT 与中断结果都在 .bss
 */

.set MB_MAGIC,    0x1BADB002
.set MB_FLAGS,    0x00000003          /* 模块页对齐 + 内存图 */
.set MB_CHECKSUM, -(MB_MAGIC + MB_FLAGS)

.section .multiboot, "a"
.align 4
.long MB_MAGIC
.long MB_FLAGS
.long MB_CHECKSUM

.section .text
.code32
.global _start
_start:
    /* multiboot 入口寄存器：eax = magic，ebx = info */
    movl %eax, boot_magic
    movl %ebx, boot_info

    /* 清 PML4 / PDPT / PD */
    movl $boot_pml4, %edi
    xorl %eax, %eax
    movl $(3 * 4096 / 4), %ecx
    cld
    rep stosl

    /* PML4[0] → PDPT，PDPT[0] → PD，PD[0] = 2 MiB 恒等页 */
    movl $boot_pdpt, %eax
    orl $0x3, %eax
    movl %eax, boot_pml4
    movl $boot_pd, %eax
    orl $0x3, %eax
    movl %eax, boot_pdpt
    movl $0x00000083, boot_pd

    /* PAE */
    movl %cr4, %eax
    orl $(1 << 5), %eax
    movl %eax, %cr4

    /* CR3 = PML4 */
    movl $boot_pml4, %eax
    movl %eax, %cr3

    /* EFER.LME = 1 */
    movl $0xC0000080, %ecx
    rdmsr
    orl $(1 << 8), %eax
    wrmsr

    lgdt boot_gdt_desc

    /* CR0.PG = 1 */
    movl %cr0, %eax
    orl $0x80000000, %eax
    movl %eax, %cr0

    ljmp $0x08, $long_mode

.code64
long_mode:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    movq $boot_stack_top, %rsp
    andq $-16, %rsp
    cld

    /* IDT：清 256 项，装向量 0x80 的 64 位中断门（DPL 0） */
    leaq int_idt(%rip), %rdi
    xorl %eax, %eax
    movl $(256 * 16 / 8), %ecx
    rep stosq

    leaq int80_stub(%rip), %rax
    leaq int_idt(%rip), %rdi
    addq $(0x80 * 16), %rdi
    movw %ax, 0(%rdi)                  /* offset 0-15 */
    movw $0x08, 2(%rdi)                /* selector */
    movb $0, 4(%rdi)                   /* IST = 0 */
    movb $0x8E, 5(%rdi)                /* P=1，type=0xE */
    shrq $16, %rax
    movw %ax, 6(%rdi)                  /* offset 16-31 */
    shrq $16, %rax
    movl %eax, 8(%rdi)                 /* offset 32-63 */
    movl $0, 12(%rdi)                  /* 保留 */
    leaq int_idt_desc(%rip), %rax
    lidt (%rax)

    /* kmain(u64 magic, u32* vga) */
    movl boot_magic(%rip), %edi
    movl $0x000B8000, %esi
    call kmain

    /* kmain 约定返回 0x2A；失败值 1 / 2 / 3 原样退出 */
    cmpq $0x2A, %rax
    jne .Lkmain_fail

    /* 软件 int 0x80 触发：r15 放帧标记，r14 留给 on_int 写回；IF 保持 0 */
    movq $0, int_seen(%rip)
    movq $0, int_result(%rip)
    movq $0, %r14
    movq $0xC0DE, %r15
    int $0x80

    cmpq $1, int_seen(%rip)
    jne .Lint_not_seen
    cmpq $0x2A, int_result(%rip)
    jne .Lint_bad_result
    cmpq $0x2A, %r14
    jne .Lint_bad_frame
    movl $0x2A, %eax
    jmp .Lexit

.Lkmain_fail:
    /* rax = kmain 的失败返回值 */
    jmp .Lexit
.Lint_not_seen:
    movl $0x30, %eax
    jmp .Lexit
.Lint_bad_result:
    movl $0x31, %eax
    jmp .Lexit
.Lint_bad_frame:
    movl $0x32, %eax
    jmp .Lexit

.Lexit:
    /* isa-debug-exit：QEMU 退出码 (value << 1) | 1 */
    movw $0xF4, %dx
    outb %al, %dx

2:
    cli
    hlt
    jmp 2b

/*
 * 向量 0x80 入口：保存 15 个通用寄存器，按 SysV 调 on_int(vec, frame)
 *
 * 帧布局（低地址起）：r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax
 * 调前对齐栈，调后恢复帧与寄存器，iretq 回到 int 之后的代码
 */
int80_stub:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, %r12                    /* 帧基址；r12 已入栈 */
    movq %rsp, %rsi                    /* frame */
    movl $0x80, %edi                   /* vec */
    cld
    andq $-16, %rsp                    /* 调用前 16 字节对齐 */
    call on_int
    movq %rax, int_result(%rip)
    movq $1, int_seen(%rip)
    movq %r12, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    iretq

.section .rodata
.align 8
boot_gdt:
    .quad 0
    .quad 0x00AF9A000000FFFF          /* 0x08：64 位代码段 */
    .quad 0x00CF92000000FFFF          /* 0x10：平坦数据段 */
boot_gdt_end:

boot_gdt_desc:
    .word boot_gdt_end - boot_gdt - 1
    .long boot_gdt

.align 8
int_idt_desc:
    .word 256 * 16 - 1
    .quad int_idt

.section .bss
.align 16
boot_stack:
    .zero 16384
boot_stack_top:

boot_magic:
    .zero 4
boot_info:
    .zero 4

.balign 4096
boot_pml4:
    .zero 4096
boot_pdpt:
    .zero 4096
boot_pd:
    .zero 4096

.balign 16
int_idt:
    .zero 256 * 16
int_seen:
    .zero 8
int_result:
    .zero 8

.section .note.GNU-stack, "", @progbits
