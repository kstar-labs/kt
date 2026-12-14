/*
 * x86_64 identity-mapped kernel layout.
 *
 * The Multiboot1 header (in .text.boot) supplies these physical addresses
 * to QEMU, so the ELF virtual addresses and physical addresses are equal.
 * _skernel must be the first byte of the raw binary; boot.S relies on that
 * for the header scan and for the identity page-table entries.
 */

OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

SECTIONS
{
    . = 0x200000;
    _skernel = .;

    .text : ALIGN(4096)
    {
        _stext = .;
        KEEP(*(.text.boot))
        *(.text .text.*)
        . = ALIGN(4096);
        _etext = .;
    }

    .rodata : ALIGN(4096)
    {
        *(.rodata .rodata.*)
    }

    .data : ALIGN(4096)
    {
        _sdata = .;
        KEEP(*(.data.boot))
        *(.data .data.*)
        . = ALIGN(4096);
        _edata = .;            /* end of file-backed image */
    }

    .bss : ALIGN(4096)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
        _ebss = .;             /* end of zeroed memory */
    }

    _ekernel = .;

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame .eh_frame_hdr)
    }
}
/* The AP trampoline is copied into one 4 KiB low-memory page. */
ASSERT(ap_trampoline_end - ap_trampoline_start <= 4096,
       "AP trampoline must fit in the 4 KiB low-memory page")
