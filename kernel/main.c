#include "console.h"
#include "multiboot.h"
#include "panic.h"
#include "platform.h"
#include "string.h"
#include "trap.h"
#include "types.h"

static bool has_selftest(const char *cmdline)
{
    return str_contains(cmdline, "selftest=boot-serial");
}

NORETURN void kernel_main(uint32_t magic, uint32_t info_phys)
{
    const struct multiboot_info *mbi;
    const char *cmdline = "";

    console_init();
    console_write("\n[task-lab] x86_64 BSP: entered C\n");

    idt_init();

    /* The loader contract: magic in EAX, info pointer in EBX (kept by boot.S). */
    if (magic != MULTIBOOT_BOOTLOADER_MAGIC)
        panic("bad multiboot magic 0x%x (info=0x%x)", magic, info_phys);
    if (info_phys == 0U)
        panic("multiboot info pointer is null");

    mbi = (const struct multiboot_info *)(uintptr_t)info_phys;

    console_printf("boot: BSP reached C (magic=0x%x info=0x%x flags=0x%x)\n",
                   magic, info_phys, mbi->flags);

    if ((mbi->flags & MULTIBOOT_INFO_MEMORY) == 0U)
        panic("multiboot memory info missing (flags=0x%x)", mbi->flags);
    if (mbi->mem_upper == 0U)
        panic("multiboot mem_upper is zero");
    if (mbi->flags & MULTIBOOT_INFO_CMDLINE)
        cmdline = (const char *)(uintptr_t)mbi->cmdline;

    console_printf("boot: mem lower=%u KiB upper=%u KiB\n",
                   mbi->mem_lower, mbi->mem_upper);
    console_printf("boot: cmdline \"%s\"\n", cmdline);

    if (!has_selftest(cmdline)) {
        console_write("idle: no selftest requested; halting\n");
        platform_halt();
    }

    /*
     * Basic IDT test: INT3 must reach trap_dispatch() and return through
     * IRETQ.  The handler itself prints the "trap: breakpoint" line.
     */
    trap_breakpoint_test();
    console_write("TEST PASS: interrupts\n");

    /*
     * The PASS line is printed only after the loader contract checks above
     * succeeded and the serial console produced the boot transcript.
     */
    console_write("TEST PASS: boot-serial\n");
    platform_exit(PLATFORM_EXIT_PASS);
}
