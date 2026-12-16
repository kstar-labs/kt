#include "platform.h"

#include "arch/x86_64/io.h"

/*
 * QEMU isa-debug-exit：向 0xf4 写入 32 位值会以状态
 * (value << 1) | 1 退出 QEMU。这是测试框架使用的设备，
 * 不是真正的关机。
 */
#define QEMU_DEBUG_EXIT_PORT 0xF4U

KT_NORETURN void platform_exit(uint32_t status)
{
    outl(QEMU_DEBUG_EXIT_PORT, status);
    platform_halt();
}

KT_NORETURN void platform_halt(void)
{
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}
