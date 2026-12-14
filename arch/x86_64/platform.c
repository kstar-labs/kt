#include "platform.h"

#include "arch/x86_64/io.h"

/*
 * QEMU isa-debug-exit: a 32-bit write to 0xf4 exits QEMU with status
 * (value << 1) | 1.  This is a test harness device, not a real poweroff.
 */
#define QEMU_DEBUG_EXIT_PORT 0xF4U

NORETURN void platform_exit(uint32_t status)
{
    outl(QEMU_DEBUG_EXIT_PORT, status);
    platform_halt();
}

NORETURN void platform_halt(void)
{
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}
