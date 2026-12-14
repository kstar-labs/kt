#include "time.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/io.h"
#include "barrier.h"
#include "types.h"

/*
 * TSC frequency detection, modeled on avatar-next's x86_64 timebase fix.
 *
 * QEMU 8.x with -cpu host reports CPUID.15H/16H as zero, so the PIT route is
 * the normal QEMU path.  It uses only PIT channel-2 ports (0x43/0x42) and
 * latches the counter; it does NOT poll port 0x61, which is a southbridge
 * port and reads 0xff on machines without a PIT gate/OUT implementation.
 */
#define PIT_CMD_PORT 0x43U
#define PIT_CH2_PORT 0x42U
#define PIT_INPUT_HZ 1193182ULL
#define PIT_WAIT_TSC_TICKS 2000000ULL
#define PIT_MIN_ELAPSED 200U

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
    outb(PIT_CMD_PORT, 0xB0U);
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
