/*
 * QEMU Multiboot1 加载器使用的 x86_64 BSP 引导代码。
 *
 * 引导协议（Multiboot1，启用地址字段）：
 *   - QEMU 以 32 位保护模式进入此处，此时分页关闭。
 *   - 镜像被加载到其物理链接地址 0x00200000。
 *   - 我们建立平坦 GDT 与恒等页表，进入长模式，清零 BSS，
 *     然后调用 kernel_main(magic, info_phys)。
 *
 * 进入 C 代码前建立的不变量：
 *   - 恒等映射：0..1 GiB RAM 使用 2 MiB 页（P|RW|PS），
 *     LAPIC 与 IOAPIC 的 2 MiB 窗口映射为 uncached；
 *   - 入口时 IF=0、DF=0；后续初始化只有在 IDT 与 per-CPU
 *     状态就绪后才开启中断；
 *   - 绝不使用 MSR/AVX/SIMD 指令（以 -mno-sse 等选项编译）；
 *   - 启动栈为 16 KiB，在调用点处 16 字节对齐。
 */

.set MB_MAGIC,      0x1BADB002
.set MB_FLAGS,      0x00010002   /* bit1：内存信息，bit16：地址字段 */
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
 * .text.boot 是第一个 LOAD 段中的第一个节，因此 Multiboot 头
 * 位于裸二进制的文件偏移 0。
 */
.section .text.boot, "ax", @progbits
.code32

.balign 4
multiboot_header:
    .long MB_MAGIC
    .long MB_FLAGS
    .long MB_CHECKSUM
    .long multiboot_header     /* 本头的物理地址 */
    .long _skernel             /* 物理加载地址 */
    .long _edata               /* 已加载数据的物理末尾 */
    .long _ebss                /* BSS 的物理末尾 */
    .long _start               /* 物理入口地址 */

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

    /* 在向 CR3 加载长模式根页表之前，必须先设置 PAE。 */
    movl %cr4, %eax
    orl $CR4_PAE, %eax
    movl %eax, %cr4

    movl $boot_pml4, %eax
    movl %eax, %cr3

    /* IA32_EFER.LME = 1；分页要到下面设置 CR0.PG 时才开启。 */
    movl $EFER_MSR, %ecx
    rdmsr
    orl $EFER_LME, %eax
    wrmsr

    movl %cr0, %eax
    orl $(CR0_PE | CR0_MP | CR0_NE | CR0_PG), %eax
    andl $~(CR0_EM | CR0_TS | CR0_CD | CR0_NW), %eax
    movl %eax, %cr0

    /* 64 位代码段选择子 0x10。此时分页已开启。 */
    ljmp $0x10, $boot64_entry

.code64
boot64_entry:
    movw $0x18, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    /* 32 位 GDTR 基址在低地址恒等执行时够用，但离开这段
     * 低地址映射之前必须换成 64 位 GDTR。 */
    lgdt boot_gdtr64(%rip)

    /* 清零 BSS。rep stosq 不触碰栈，因此启动栈本身位于
     * 被清零范围内也是安全的。 */
    lea boot_stack_top(%rip), %rsp
    cld
    lea __bss_start(%rip), %rdi
    lea __bss_end(%rip), %rcx
    subq %rdi, %rcx
    shrq $3, %rcx             /* rep stosq 按 qword 计数，而不是按字节 */
    xorl %eax, %eax
    rep stosq

    /* BSS 清零后重新建立栈，并加载参数。 */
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
 * 引导数据：可写，属于已加载镜像的一部分（不是 BSS）。
 * 页表中的地址依赖恒等映射：物理地址就是链接地址。
 */
.section .data.boot, "aw", @progbits

.balign 4
saved_magic:
    .long 0
saved_info:
    .long 0

.balign 16
boot_gdt:
    .quad 0x0000000000000000   /* 0x00：空描述符 */
    .quad 0x00cf9b000000ffff   /* 0x08：32 位代码段，平坦 */
    .quad 0x00af9b000000ffff   /* 0x10：64 位代码段，平坦 */
    .quad 0x00cf93000000ffff   /* 0x18：数据段，平坦 */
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
 * 页表。
 *
 * PML4[0] -> PDPT[0] -> PD0：0..1 GiB 恒等映射，2 MiB WB 页。
 * PML4[0] -> PDPT[3] -> PD3：仅映射 IOAPIC 与 LAPIC 的 2 MiB
 * 窗口，映射为 uncached（PWT+PCD，PS）。1 GiB 以上的 RAM 目前
 * 刻意不做映射；QEMU 以 256 MiB 启动。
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
    .quad 0xFEC00000 | 0x9B    /* IOAPIC 窗口，uncached，PS */
    .quad 0xFEE00000 | 0x9B    /* LAPIC 窗口，uncached，PS */
    .zero 8 * 8

.section .bss, "aw", @nobits
.balign 16
.globl boot_stack_bottom
.globl boot_stack_top
boot_stack_bottom:
    .space 16384
boot_stack_top:

.section .note.GNU-stack, "", @progbits
