#include "lapic.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/msr.h"
#include "barrier.h"
#include "delay.h"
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
#define LAPIC_TIMER_ICR      0x380U
#define LAPIC_TIMER_CCR      0x390U
#define LAPIC_TIMER_DCR      0x3E0U

#define LAPIC_SVR_ENABLE    (1U << 8)
#define LAPIC_LVT_MASKED    (1U << 16)
#define LAPIC_ICR_BUSY      (1U << 12)
#define LAPIC_ICR_LEVEL     (1U << 14)
#define LAPIC_TIMER_PERIODIC (1U << 17)
#define LAPIC_TIMER_TSC_DEADLINE (1U << 18)
#define LAPIC_TIMER_DIV_16   0x03U

#define LAPIC_EXPECTED_BASE 0xFEE00000ULL

static uint32_t calibrated_hz;
static uint32_t calibrated_ticks;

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

void lapic_timer_calibrate(uint32_t hz)
{
    uint32_t elapsed;
    uint64_t ticks_per_interrupt;

    if (hz == 0U)
        panic("lapic_timer_calibrate: hz is zero");
    if (arch_irq_enabled())
        panic("lapic_timer_calibrate: interrupts must be disabled");
    if (!lapic_timer_masked())
        panic("lapic_timer_calibrate: timer must be masked");

    lapic_write(LAPIC_TIMER_DCR, LAPIC_TIMER_DIV_16);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_LVT_MASKED);

    /* Calibrate against the PIT: measure the 32-bit counter over 10 ms. */
    lapic_write(LAPIC_TIMER_ICR, 0xFFFFFFFFU);
    arch_delay_ms(10U);
    elapsed = 0xFFFFFFFFU - lapic_read(LAPIC_TIMER_CCR);
    lapic_write(LAPIC_TIMER_ICR, 0U);

    if (elapsed == 0U)
        panic("lapic_timer_calibrate: calibration produced zero ticks");

    ticks_per_interrupt = ((uint64_t)elapsed * 100ULL) / (uint64_t)hz;
    if (ticks_per_interrupt == 0U)
        ticks_per_interrupt = 1U;
    if (ticks_per_interrupt > 0xFFFFFFFFULL)
        ticks_per_interrupt = 0xFFFFFFFFULL;

    calibrated_hz = hz;
    calibrated_ticks = (uint32_t)ticks_per_interrupt;
}

void lapic_timer_start(uint8_t vector, uint32_t hz)
{
    if (hz == 0U)
        panic("lapic_timer_start: hz is zero");
    if (arch_irq_enabled())
        panic("lapic_timer_start: interrupts must be disabled");
    if (calibrated_ticks == 0U || calibrated_hz != hz)
        panic("lapic_timer_start: timer is not calibrated for %u Hz", hz);

    lapic_write(LAPIC_TIMER_DCR, LAPIC_TIMER_DIV_16);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_LVT_MASKED | (uint32_t)vector);
    lapic_write(LAPIC_TIMER_ICR, 0U);
    lapic_write(LAPIC_TIMER_ICR, calibrated_ticks);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_TIMER_PERIODIC | (uint32_t)vector);
}

void lapic_timer_start_oneshot(uint8_t vector)
{
    if (arch_irq_enabled())
        panic("lapic_timer_start_oneshot: interrupts must be disabled");

    lapic_write(LAPIC_TIMER_DCR, LAPIC_TIMER_DIV_16);
    lapic_write(LAPIC_TIMER_ICR, 0U);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_LVT_MASKED | (uint32_t)vector);
    msr_write(MSR_IA32_TSC_DEADLINE, 0U);
    lapic_write(LAPIC_LVT_TIMER,
                LAPIC_TIMER_TSC_DEADLINE | (uint32_t)vector);
}

void lapic_timer_arm_tsc(uint64_t deadline_tsc)
{
    msr_write(MSR_IA32_TSC_DEADLINE, deadline_tsc);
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
