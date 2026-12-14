#include "time.h"

#include "arch/x86_64/cpu.h"
#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "panic.h"
#include "types.h"

/* Filled once on the BSP; read by every CPU afterwards. */
static uint64_t time_tsc_hz;
static const char *time_tsc_source = "none";

/* Architecture hooks in arch/x86_64/time.c. */
uint64_t arch_time_detect_tsc_hz(const char **source);
bool arch_time_tsc_deadline_supported(void);

void time_init_bsp(void)
{
    const char *source = "none";
    uint64_t hz;

    if (this_cpu() != &cpus[0])
        panic("time_init_bsp: must run on the BSP");
    if (time_tsc_hz != 0U)
        panic("time_init_bsp: already initialized");

    hz = arch_time_detect_tsc_hz(&source);
    if (hz < TIME_TSC_MIN_HZ || hz > TIME_TSC_MAX_HZ) {
        hz = 0U;
        source = "none";
    }

    time_tsc_hz = hz;
    time_tsc_source = source;

    if (hz != 0U) {
        console_printf("time: tsc=%llu MHz source=%s\n",
                       (unsigned long long)(hz / 1000000ULL), source);
    } else {
        console_write("time: TSC unavailable; using coarse tick clock\n");
    }
}

bool time_highres_available(void)
{
    return time_tsc_hz != 0U;
}

uint64_t time_now_tsc(void)
{
    return arch_read_tsc();
}

uint64_t time_tsc_frequency(void)
{
    return time_tsc_hz;
}

uint64_t time_tsc_to_ns(uint64_t tsc)
{
    uint64_t hz = time_tsc_hz;

    if (hz == 0U)
        return 0U;
    return (tsc / hz) * TIME_NS_PER_SEC +
           ((tsc % hz) * TIME_NS_PER_SEC) / hz;
}

uint64_t time_ns_to_tsc(uint64_t ns)
{
    uint64_t hz = time_tsc_hz;

    if (hz == 0U)
        return 0U;
    return (ns / TIME_NS_PER_SEC) * hz +
           ((ns % TIME_NS_PER_SEC) * hz) / TIME_NS_PER_SEC;
}

uint64_t time_now_ns(void)
{
    if (time_tsc_hz != 0U)
        return time_tsc_to_ns(arch_read_tsc());

    /*
     * Coarse fallback: CPU0's 1 kHz tick is a single, monotonic clock origin.
     * It is only for boot/fallback diagnostics, never for high-res latency
     * claims.  Per-CPU timer origins are otherwise deliberately independent.
     */
    return (uint64_t)atomic_load_acquire_u32(&cpus[0].timer_ticks) *
           1000000ULL;
}

const char *time_source(void)
{
    return time_tsc_source;
}

bool time_tsc_deadline_supported(void)
{
    return arch_time_tsc_deadline_supported();
}
