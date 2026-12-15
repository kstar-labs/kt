/*
 * AP 低地址 trampoline。
 *
 * 该二进制块会被复制到 AP_TRAMPOLINE_PHYS，由 SIPI 在实模式下以
 * CS:IP = (vector << 8):0 进入。它：
 *   1. 在低地址页顶部建立临时 16 位栈；
 *   2. 从复制过去的块中加载自己的临时 GDT；
 *   3. 进入 32 位保护模式，启用 PAE，加载内核 PML4，
 *      启用 LME 与分页；
 *   4. 进入 64 位长模式，加载内核 GDT，切换到 mailbox 中的
 *      每核栈，并调用 cpu_ap_entry(index)。
 *
 * 对内核符号的引用都是绝对地址（块自身的标签只通过相对于
 * AP_TRAMPOLINE_PHYS 的常量使用），因此把该块复制到 0x7000
 * 是安全的。trampoline 必须能放进 4 KiB。
 */

#include "arch/x86_64/ap_boot.h"

.set CR0_PE, 0x00000001
.set CR0_MP, 0x00000002
.set CR0_EM, 0x00000004
.set CR0_TS, 0x00000008
.set CR0_NE, 0x00000020
.set CR0_NW, 0x20000000
.set CR0_CD, 0x40000000
.set CR0_PG, 0x80000000
.set CR4_PAE, 0x00000020
.set EFER_MSR, 0xC0000080
.set EFER_LME, 0x00000100

.extern boot_pml4
.extern boot_gdtr64
.extern cpu_ap_entry

.section .text.ap_tramp, "ax", @progbits
.code16
.balign 16
.globl ap_trampoline_start
ap_trampoline_start:
    cli
    cld
    xorw %ax, %ax
    movw %ax, %ss
    movw $0x7F00, %sp

    movw %cs, %ax
    movw %ax, %ds
    movw %ax, %es

    lgdtl ap_gdt_desc - ap_trampoline_start

    movl %cr0, %eax
    orl $CR0_PE, %eax
    movl %eax, %cr0

    ljmpl $0x08, $(AP_TRAMPOLINE_PHYS + (ap_pm32 - ap_trampoline_start))

.code32
ap_pm32:
    movw $0x18, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    movl %cr0, %eax
    andl $~(CR0_EM | CR0_TS | CR0_CD | CR0_NW), %eax
    orl $(CR0_MP | CR0_NE), %eax
    movl %eax, %cr0

    movl %cr4, %eax
    orl $CR4_PAE, %eax
    movl %eax, %cr4

    movl $boot_pml4, %eax
    movl %eax, %cr3

    movl $EFER_MSR, %ecx
    rdmsr
    orl $EFER_LME, %eax
    wrmsr

    movl %cr0, %eax
    orl $CR0_PG, %eax
    movl %eax, %cr0

    ljmpl $0x10, $(AP_TRAMPOLINE_PHYS + (ap_long64 - ap_trampoline_start))

.code64
ap_long64:
    movw $0x18, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    movabsq $boot_gdtr64, %rax
    lgdt (%rax)

    movw $0x18, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    movabsq $AP_BOOT_MAILBOX_PHYS, %rbx
    movq AP_BOOT_MAILBOX_STACK_TOP_OFF(%rbx), %rsp
    movl AP_BOOT_MAILBOX_CPU_INDEX_OFF(%rbx), %edi

    xorl %ebp, %ebp
    movabsq $cpu_ap_entry, %rax
    call *%rax

1:
    cli
    hlt
    jmp 1b

.balign 8
ap_gdt:
    .quad 0x0000000000000000
    .quad 0x00cf9b000000ffff /* 0x08：32 位代码 */
    .quad 0x00af9b000000ffff /* 0x10：64 位代码 */
    .quad 0x00cf93000000ffff /* 0x18：数据 */
ap_gdt_end:

ap_gdt_desc:
    .word ap_gdt_end - ap_gdt - 1
    .long AP_TRAMPOLINE_PHYS + (ap_gdt - ap_trampoline_start)

.globl ap_trampoline_end
ap_trampoline_end:

.section .note.GNU-stack, "", @progbits
