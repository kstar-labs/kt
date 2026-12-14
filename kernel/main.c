#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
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

    /* Per-CPU addressing must exist before the IDT handler can use it. */
    cpu_init_local(0);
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

    cpu_init_bsp();

    if (!has_selftest(cmdline)) {
        console_write("idle: no selftest requested; entering idle loop\n");
        cpu_idle_loop();
    }

    /*
     * Basic IDT test: INT3 must reach trap_dispatch() and return through
     * IRETQ.  The handler counts the trap in this CPU's block; the count
     * proves the C handler ran, not just that the marker was printed.
     */
    trap_breakpoint_test();
    if (atomic_load_acquire_u32(&this_cpu()->breakpoint_count) != 1U)
        panic("breakpoint handler did not run");
    console_write("TEST PASS: interrupts\n");

    if (this_cpu() != &cpus[0] ||
        atomic_load_acquire_u32(&cpus[0].self_ok) != 1U)
        panic("per-CPU self check failed");
    console_write("TEST PASS: per-cpu\n");

    /*
     * Leave interrupts disabled, send a self-IPI and execute STI;HLT.
     * The pending IPI must wake the CPU, run the handler, and return to
     * the instruction after HLT.  The same STI;HLT primitive is used by
     * cpu_idle_loop().
     */
    {
        uint32_t before = atomic_load_acquire_u32(&this_cpu()->ipi_count);

        arch_irq_disable();
        lapic_send_ipi(this_cpu()->apic_id, (uint8_t)TRAP_VECTOR_IPI);
        arch_irq_enable_and_halt();

        while (atomic_load_acquire_u32(&this_cpu()->ipi_count) == before)
            arch_cpu_relax();
    }
    console_write("TEST PASS: ipi\n");
    console_write("TEST PASS: idle\n");

    /*
     * The PASS line is printed only after the loader contract checks above
     * succeeded and the serial console produced the boot transcript.
     */
    console_write("TEST PASS: boot-serial\n");
    platform_exit(PLATFORM_EXIT_PASS);
}
