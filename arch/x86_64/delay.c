#include "delay.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/io.h"
#include "arch/x86_64/cpu.h"
#include "time.h"
#include "types.h"

/*
 * PIT channel 2, mode 0, polled through port 0x61 bit 5 (channel-2 OUT).
 * This is only a boot-time busy delay for INIT-SIPI spacing and timeout
 * polling on the BSP; it is not the interrupt-based timer subsystem.
 */
#define PIT_HZ             1193182U
#define PIT_PORT61         0x61U
#define PIT_PORT61_OUT     0x20U
#define PIT_CMD_PORT       0x43U
#define PIT_CH2_DATA       0x42U
#define PIT_CMD_CH2_MODE0  0xB0U
#define PIT_CHUNK_US       50000U
#define PIT_MAX_COUNT      0xFFFFU

static void pit_wait_count(uint32_t count)
{
    uint8_t port61 = inb(PIT_PORT61);

    outb(PIT_PORT61, (uint8_t)(port61 & ~0x03U)); /* gate low, speaker off */
    outb(PIT_CMD_PORT, PIT_CMD_CH2_MODE0);
    outb(PIT_CH2_DATA, (uint8_t)count);
    outb(PIT_CH2_DATA, (uint8_t)(count >> 8));
    outb(PIT_PORT61, (uint8_t)((port61 & ~0x02U) | 0x01U)); /* gate high */

    while ((inb(PIT_PORT61) & PIT_PORT61_OUT) == 0U)
        arch_cpu_relax();

    outb(PIT_PORT61, (uint8_t)(port61 & ~0x03U));
}

void arch_delay_us(uint32_t us)
{
    if (time_highres_available()) {
        uint64_t hz = time_tsc_frequency();
        uint64_t start = arch_read_tsc();
        uint64_t delta = (hz / 1000000ULL) * (uint64_t)us +
                         ((hz % 1000000ULL) * (uint64_t)us) / 1000000ULL;

        while ((int64_t)(arch_read_tsc() - (start + delta)) < 0)
            arch_cpu_relax();
        return;
    }

    while (us != 0U) {
        uint32_t chunk = us > PIT_CHUNK_US ? PIT_CHUNK_US : us;
        uint64_t ticks = ((uint64_t)chunk * PIT_HZ + 999999ULL) / 1000000ULL;
        uint32_t count = (uint32_t)ticks;

        if (count == 0U)
            count = 1U;
        if (count > PIT_MAX_COUNT)
            count = PIT_MAX_COUNT;

        pit_wait_count(count);
        us -= chunk;
    }
}

void arch_delay_ms(uint32_t ms)
{
    while (ms-- > 0U)
        arch_delay_us(1000U);
}
