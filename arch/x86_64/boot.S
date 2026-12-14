/*
 * x86_64 BSP bootstrap for QEMU's Multiboot1 loader.
 *
 * Boot protocol (Multiboot1, address fields enabled):
 *   - QEMU enters here in 32-bit protected mode with paging off.
 *   - The image is loaded at its physical link address, 0x00200000.
 *   - We build flat GDT + identity page tables, enter long mode, clear
 *     BSS, then call kernel_main(magic, info_phys).
 *
 * Invariants established before C runs:
 *   - identity mapping: 0..1 GiB RAM at 2 MiB pages (P|RW|PS),
 *     LAPIC and IOAPIC 2 MiB windows mapped uncached;
 *   - IF=0, DF=0 at entry; later init enables interrupts only after the
 *     IDT and per-CPU state are ready;
 *   - MSR/AVX/SIMD instructions are never used (built with -mno-sse etc.);
 *   - boot stack is 16 KiB and 16-byte aligned at the call site.
 */

.set MB_MAGIC,      0x1BADB002
.set MB_FLAGS,      0x00010002   /* bit1: memory info, bit16: address fields */
.set MB_CHECKSUM,   -(MB_MAGIC + MB_FLAGS)

.set CR0_PE,        0x00000001
.set CR0_MP,        0x00000002
.set CR0_EM,        0x00000004
.set CR0_TS,        0x00000008
.set CR0_NE,        0x00000020
.set CR0_NW,        0x20000000
.set CR0_CD,        0x40000000
.set CR0_PG,        0x80000000
.set CR4_PAE,       0x00000020
.set EFER_MSR,      0xC0000080
.set EFER_LME,      0x00000100

/*
 * .text.boot is the first section of the first LOAD segment, so the
 * Multiboot header sits at file offset 0 of the raw binary.
 */
.section .text.boot, "ax", @progbits
.code32

.balign 4
multiboot_header:
    .long MB_MAGIC
    .long MB_FLAGS
    .long MB_CHECKSUM
    .long multiboot_header     /* physical address of this header */
    .long _skernel             /* physical load address */
    .long _edata               /* physical end of loaded data */
    .long _ebss                /* physical end of BSS */
    .long _start               /* physical entry address */

.globl _start
.type _start, @function
_start:
    cli
    movl %eax, saved_magic
    movl %ebx, saved_info

    lgdt boot_gdtr32
    movw $0x18, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movl $boot_stack_top, %esp

    /* PAE must be set before CR3 is loaded with a long-mode root table. */
    movl %cr4, %eax
    orl $CR4_PAE, %eax
    movl %eax, %cr4

    movl $boot_pml4, %eax
    movl %eax, %cr3

    /* IA32_EFER.LME = 1; paging is not enabled until CR0.PG below. */
    movl $EFER_MSR, %ecx
    rdmsr
    orl $EFER_LME, %eax
    wrmsr

    movl %cr0, %eax
    orl $(CR0_PE | CR0_MP | CR0_NE | CR0_PG), %eax
    andl $~(CR0_EM | CR0_TS | CR0_CD | CR0_NW), %eax
    movl %eax, %cr0

    /* 64-bit code segment selector 0x10.  Paging is now on. */
    ljmp $0x10, $boot64_entry

.code64
boot64_entry:
    movw $0x18, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    /* The 32-bit GDTR base is fine for low identity execution, but a
     * 64-bit GDTR is required before leaving this low mapping. */
    lgdt boot_gdtr64(%rip)

    /* Clear BSS.  The rep stosq touches no stack, so it is safe that the
     * boot stack itself lives inside the cleared range. */
    lea boot_stack_top(%rip), %rsp
    cld
    lea __bss_start(%rip), %rdi
    lea __bss_end(%rip), %rcx
    subq %rdi, %rcx
    shrq $3, %rcx             /* rep stosq counts qwords, not bytes */
    xorl %eax, %eax
    rep stosq

    /* Re-establish the stack after BSS was cleared and load the arguments. */
    lea boot_stack_top(%rip), %rsp
    xorl %ebp, %ebp
    movl saved_magic(%rip), %edi
    movl saved_info(%rip), %esi
    call kernel_main

.Lhang:
    cli
    hlt
    jmp .Lhang

/*
 * Boot data: writable, part of the loaded image (not BSS).
 * Addresses in the page tables rely on the identity mapping: physical
 * addresses are the link addresses.
 */
.section .data.boot, "aw", @progbits

.balign 4
saved_magic:
    .long 0
saved_info:
    .long 0

.balign 16
boot_gdt:
    .quad 0x0000000000000000   /* 0x00: null */
    .quad 0x00cf9b000000ffff   /* 0x08: 32-bit code, flat */
    .quad 0x00af9b000000ffff   /* 0x10: 64-bit code, flat */
    .quad 0x00cf93000000ffff   /* 0x18: data, flat */
boot_gdt_end:

boot_gdtr32:
    .word boot_gdt_end - boot_gdt - 1
    .long boot_gdt

.balign 8
.globl boot_gdtr64
boot_gdtr64:
    .word boot_gdt_end - boot_gdt - 1
    .quad boot_gdt

/*
 * Page tables.
 *
 * PML4[0] -> PDPT[0] -> PD0: 0..1 GiB identity, 2 MiB WB pages.
 * PML4[0] -> PDPT[3] -> PD3: only the IOAPIC and LAPIC 2 MiB windows,
 * mapped uncached (PWT+PCD, PS).  RAM beyond 1 GiB is intentionally not
 * mapped yet; QEMU is started with 256 MiB.
 */
.balign 4096
.globl boot_pml4
boot_pml4:
    .quad boot_pdpt + 0x3
    .zero 8 * 511

.balign 4096
boot_pdpt:
    .quad boot_pd0 + 0x3
    .quad 0
    .quad 0
    .quad boot_pd3 + 0x3
    .zero 8 * 508

.balign 4096
boot_pd0:
.set page_index, 0
.rept 512
    .quad (page_index * 0x200000) | 0x83
    .set page_index, page_index + 1
.endr

.balign 4096
boot_pd3:
    .zero 8 * 502
    .quad 0xFEC00000 | 0x9B    /* IOAPIC window, uncached, PS */
    .quad 0xFEE00000 | 0x9B    /* LAPIC window, uncached, PS */
    .zero 8 * 8

.section .bss, "aw", @nobits
.balign 16
.globl boot_stack_bottom
.globl boot_stack_top
boot_stack_bottom:
    .space 16384
boot_stack_top:

.section .note.GNU-stack, "", @progbits
