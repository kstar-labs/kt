#include "lapic.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/msr.h"
#include "barrier.h"
#include "mmio.h"
#include "panic.h"
#include "trap.h"
#include "types.h"

#define LAPIC_ID            0x020U
#define LAPIC_TPR           0x080U
#define LAPIC_EOI_REG       0x0B0U
#define LAPIC_SVR           0x0F0U
#define LAPIC_ESR           0x280U
#define LAPIC_ICR_LOW       0x300U
#define LAPIC_ICR_HIGH      0x310U
#define LAPIC_LVT_TIMER     0x320U
#define LAPIC_LVT_LINT0     0x350U
#define LAPIC_LVT_LINT1     0x360U
#define LAPIC_LVT_ERROR     0x370U

#define LAPIC_SVR_ENABLE    (1U << 8)
#define LAPIC_LVT_MASKED    (1U << 16)
#define LAPIC_ICR_BUSY      (1U << 12)
#define LAPIC_ICR_LEVEL     (1U << 14)

#define LAPIC_EXPECTED_BASE 0xFEE00000ULL

static uint32_t lapic_read(uint32_t reg)
{
    return mmio_read32((const volatile void *)(uintptr_t)(LAPIC_EXPECTED_BASE + reg));
}

static void lapic_write(uint32_t reg, uint32_t value)
{
    mmio_write32((volatile void *)(uintptr_t)(LAPIC_EXPECTED_BASE + reg), value);
}

void lapic_init(void)
{
    uint64_t apic_base = msr_read(MSR_IA32_APIC_BASE);
    uint64_t base;

    if (apic_base & (1ULL << 10))
        panic("x2APIC mode is not supported");

    if ((apic_base & (1ULL << 11)) == 0) {
        apic_base |= 1ULL << 11;
        msr_write(MSR_IA32_APIC_BASE, apic_base);
    }

    base = apic_base & ~0xFFFULL;
    if (base != LAPIC_EXPECTED_BASE)
        panic("unsupported LAPIC base 0x%lx", base);

    /* Mask every LVT source before enabling the APIC.  The timer, legacy
     * PIC delivery (LINT0/LINT1) and APIC error are not part of phase 1a. */
    lapic_write(LAPIC_LVT_TIMER, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT0, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT1, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_LVT_ERROR, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_SVR, LAPIC_SVR_ENABLE | TRAP_VECTOR_SPURIOUS);
}

uint32_t lapic_id(void)
{
    return lapic_read(LAPIC_ID) >> 24;
}

bool lapic_timer_masked(void)
{
    return (lapic_read(LAPIC_LVT_TIMER) & LAPIC_LVT_MASKED) != 0U;
}

void lapic_eoi(void)
{
    lapic_write(LAPIC_EOI_REG, 0);
}

static void lapic_wait_icr_idle(void)
{
    while (lapic_read(LAPIC_ICR_LOW) & LAPIC_ICR_BUSY)
        arch_cpu_relax();
}

static void lapic_send_icr(uint32_t apic_id, uint32_t low)
{
    lapic_wait_icr_idle();
    barrier_sync();
    lapic_write(LAPIC_ICR_HIGH, (apic_id & 0xFFU) << 24);
    lapic_write(LAPIC_ICR_LOW, low);
    lapic_wait_icr_idle();
}

void lapic_send_ipi(uint32_t apic_id, uint8_t vector)
{
    lapic_send_icr(apic_id, LAPIC_ICR_LEVEL | (uint32_t)vector);
}

void lapic_send_init(uint32_t apic_id)
{
    /* Delivery mode INIT (101), level assert, physical destination. */
    lapic_send_icr(apic_id, 0x00004500U);
}

void lapic_send_sipi(uint32_t apic_id, uint8_t vector)
{
    /* Delivery mode SIPI (110), physical destination. */
    lapic_send_icr(apic_id, 0x00004600U | (uint32_t)vector);
}
