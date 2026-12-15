#include "time.h"

#include "arch/x86_64/cpu.h"
#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "panic.h"
#include "types.h"

/* 在 BSP 上填充一次；此后每个 CPU 都读取它。 */
static uint64_t time_tsc_hz;
static const char *time_tsc_source = "none";

/* 位于 arch/x86_64/time.c 的架构钩子。 */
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
     * 粗粒度回退：CPU0 的 1 kHz tick 是单一且单调的时钟原点。它仅用于
     * 启动/回退诊断，绝不能作为高精度延迟结论的依据。除此之外，每 CPU 的
     * timer 原点有意保持独立。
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
