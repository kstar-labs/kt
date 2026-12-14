/*
 * Low-memory AP trampoline.
 *
 * The blob is copied to AP_TRAMPOLINE_PHYS and entered by SIPI in real
 * mode at CS:IP = (vector << 8):0.  It:
 *   1. sets up a temporary 16-bit stack at the top of the low page;
 *   2. loads its own temporary GDT from the copied blob;
 *   3. enters 32-bit protected mode, enables PAE, loads the kernel PML4,
 *      enables LME and paging;
 *   4. enters 64-bit long mode, loads the kernel GDT, switches to the
 *      per-CPU stack from the mailbox, and calls cpu_ap_entry(index).
 *
 * References to kernel symbols are absolute (the blob's own labels are
 * only used through AP_TRAMPOLINE_PHYS-relative constants), so copying
 * the blob to 0x7000 is safe.  The trampoline must fit in 4 KiB.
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
    .quad 0x00cf9b000000ffff /* 0x08: 32-bit code */
    .quad 0x00af9b000000ffff /* 0x10: 64-bit code */
    .quad 0x00cf93000000ffff /* 0x18: data */
ap_gdt_end:

ap_gdt_desc:
    .word ap_gdt_end - ap_gdt - 1
    .long AP_TRAMPOLINE_PHYS + (ap_gdt - ap_trampoline_start)

.globl ap_trampoline_end
ap_trampoline_end:

.section .note.GNU-stack, "", @progbits
