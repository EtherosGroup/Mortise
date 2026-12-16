/*
 * 最小内核样例启动路径：Multiboot v1 → 32 位保护模式 → 64 位长模式 → kmain
 *
 * 链接脚本把加载基址固定在 1 MiB，只恒等映射前 2 MiB
 * 页表、栈与运行时占位符号都在 .bss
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

    /* kmain(u64 magic, u32* vga) */
    movl boot_magic(%rip), %edi
    movl $0x000B8000, %esi
    call kmain

    /* isa-debug-exit：QEMU 退出码 (value << 1) | 1 */
    movl %eax, %edi
    movw $0xF4, %dx
    outb %al, %dx

1:
    cli
    hlt
    jmp 1b

/* 库单元引用的清理链占位；无 try/throw 路径时不会进入 */
.global __throw_clean
__throw_clean:
    cli
2:
    hlt
    jmp 2b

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

.section .bss
.align 16
boot_stack:
    .zero 16384
boot_stack_top:

.align 8
.global __cleanup_top
__cleanup_top:
    .zero 8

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

.section .note.GNU-stack, "", @progbits
