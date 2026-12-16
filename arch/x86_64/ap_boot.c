#include "ap_boot.h"

#include "arch/x86_64/ap_boot.h"
#include "barrier.h"
#include "delay.h"
#include "lapic.h"
#include "panic.h"
#include "string.h"
#include "kt/types.h"

extern uint8_t ap_trampoline_start[];
extern uint8_t ap_trampoline_end[];

void arch_ap_prepare(void)
{
    size_t size = (size_t)(ap_trampoline_end - ap_trampoline_start);

    if (size > AP_TRAMPOLINE_MAX_SIZE)
        panic("AP trampoline too large: %lu bytes", size);

    memset((void *)(uintptr_t)AP_TRAMPOLINE_PHYS, 0, AP_TRAMPOLINE_MAX_SIZE);
    memcpy((void *)(uintptr_t)AP_TRAMPOLINE_PHYS, ap_trampoline_start, size);
    barrier_sync();
}

void arch_ap_start(uint32_t cpu_index, uintptr_t stack_top)
{
    volatile struct ap_boot_mailbox *mailbox =
        (volatile struct ap_boot_mailbox *)(uintptr_t)AP_BOOT_MAILBOX_PHYS;

    /*
     * 阶段 1a 假定固件暴露的 LAPIC ID 为 0..N-1，与逻辑 CPU 索引
     * 一致（QEMU 默认 -smp 拓扑确实如此）。ACPI MADT 枚举留待后续实现；
     * 参见 docs/adr/0002-smp-bringup.md。
     */
    mailbox->stack_top = (uint64_t)stack_top;
    mailbox->cpu_index = cpu_index;
    barrier_sync();

    lapic_send_init(cpu_index);
    arch_delay_ms(10);
    lapic_send_sipi(cpu_index, (uint8_t)AP_TRAMPOLINE_VECTOR);
    arch_delay_us(200);
    lapic_send_sipi(cpu_index, (uint8_t)AP_TRAMPOLINE_VECTOR);
}
