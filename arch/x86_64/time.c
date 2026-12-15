#include "time.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/io.h"
#include "barrier.h"
#include "delay.h"
#include "types.h"

/*
 * x86_64 time-hardware support: TSC frequency detection and boot busy delays.
 *
 * TSC frequency detection, modeled on avatar-next's x86_64 timebase fix.
 * QEMU 8.x with -cpu host reports CPUID.15H/16H as zero, so the PIT route is
 * the normal QEMU path.  This probe uses only PIT channel-2 ports (0x43/0x42)
 * and latches the counter; it does NOT poll port 0x61, which is a southbridge
 * port and reads 0xff on machines without a PIT gate/OUT implementation.  The
 * busy-delay fallback later in this file is a separate use of PIT channel 2
 * and does poll that port.
 */
#define PIT_CMD_PORT 0x43U
#define PIT_CH2_PORT 0x42U
#define PIT_INPUT_HZ 1193182ULL
#define PIT_CMD_CH2_MODE0 0xB0U
#define PIT_PORT61 0x61U
#define PIT_PORT61_OUT 0x20U
#define PIT_WAIT_TSC_TICKS 2000000ULL
#define PIT_MIN_ELAPSED 200U
#define PIT_CHUNK_US 50000U
#define PIT_MAX_COUNT 0xFFFFU

typedef struct {
    uint32_t eax;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
} cpuid_result_t;

static cpuid_result_t cpuid(uint32_t leaf)
{
    cpuid_result_t out;

    __asm__ volatile("cpuid"
                     : "=a"(out.eax), "=b"(out.ebx), "=c"(out.ecx),
                       "=d"(out.edx)
                     : "a"(leaf));
    return out;
}

static void pit_start_oneshot(void)
{
    outb(PIT_CMD_PORT, PIT_CMD_CH2_MODE0);
    outb(PIT_CH2_PORT, 0xFFU);
    outb(PIT_CH2_PORT, 0xFFU);
}

static uint32_t pit_latch_read(void)
{
    uint32_t low;
    uint32_t high;

    outb(PIT_CMD_PORT, 0x80U);
    low = inb(PIT_CH2_PORT);
    high = inb(PIT_CH2_PORT);
    return (high << 8) | low;
}

static bool tsc_freq_from_cpuid(uint64_t *out_hz)
{
    cpuid_result_t max = cpuid(0U);

    if (max.eax >= 0x15U) {
        cpuid_result_t leaf = cpuid(0x15U);

        if (leaf.eax != 0U && leaf.ebx != 0U && leaf.ecx != 0U) {
            uint64_t hz = (uint64_t)leaf.ecx * (uint64_t)leaf.ebx /
                          (uint64_t)leaf.eax;

            if (hz >= TIME_TSC_MIN_HZ && hz <= TIME_TSC_MAX_HZ) {
                *out_hz = hz;
                return true;
            }
        }
    }

    if (max.eax >= 0x16U) {
        cpuid_result_t leaf = cpuid(0x16U);
        uint64_t mhz = (uint64_t)(leaf.eax & 0xFFFFU);

        if (mhz != 0U) {
            uint64_t hz = mhz * 1000000ULL;

            if (hz >= TIME_TSC_MIN_HZ && hz <= TIME_TSC_MAX_HZ) {
                *out_hz = hz;
                return true;
            }
        }
    }
    return false;
}

static bool tsc_freq_from_pit(uint64_t *out_hz)
{
    uint64_t start;
    uint64_t end;
    uint64_t elapsed;
    uint32_t remaining;

    pit_start_oneshot();
    start = arch_read_tsc();
    end = start + PIT_WAIT_TSC_TICKS;
    while ((int64_t)(arch_read_tsc() - end) < 0)
        arch_cpu_relax();

    remaining = pit_latch_read();
    if (remaining >= 0xFFFEU)
        return false;
    elapsed = (uint64_t)(0xFFFFU - remaining);
    if (elapsed < PIT_MIN_ELAPSED)
        return false;

    {
        uint64_t hz = PIT_WAIT_TSC_TICKS * PIT_INPUT_HZ / elapsed;

        if (hz < TIME_TSC_MIN_HZ || hz > TIME_TSC_MAX_HZ)
            return false;
        *out_hz = hz;
    }
    return true;
}

uint64_t arch_time_detect_tsc_hz(const char **source)
{
    uint64_t hz = 0U;

    if (tsc_freq_from_cpuid(&hz)) {
        *source = "cpuid";
        return hz;
    }
    if (tsc_freq_from_pit(&hz)) {
        *source = "pit";
        return hz;
    }

    *source = "none";
    return 0U;
}

bool arch_time_tsc_deadline_supported(void)
{
    cpuid_result_t leaf = cpuid(1U);

    return (leaf.ecx & (1U << 24)) != 0U;
}

/*
 * Boot-time busy delays.  They are separate from the interrupt-based timer:
 * AP startup and LAPIC calibration need a short wait before the scheduler or
 * a task context exists.  Once the TSC timebase is calibrated, delay by TSC;
 * if it is unavailable, fall back to one-shot PIT channel 2 and poll the
 * channel-2 OUT bit (port 0x61).  The TSC-frequency probe above deliberately
 * does not use this port-0x61 path.
 */
static void pit_wait_count(uint32_t count)
{
    uint8_t port61 = inb(PIT_PORT61);

    outb(PIT_PORT61, (uint8_t)(port61 & ~0x03U)); /* gate low, speaker off */
    outb(PIT_CMD_PORT, PIT_CMD_CH2_MODE0);
    outb(PIT_CH2_PORT, (uint8_t)count);
    outb(PIT_CH2_PORT, (uint8_t)(count >> 8));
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
        uint64_t ticks = ((uint64_t)chunk * PIT_INPUT_HZ + 999999ULL) /
                         1000000ULL;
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
