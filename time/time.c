#include "time.h"

#include "atomic.h"
#include "console.h"
#include "kernel_port.h"
#include "panic.h"
#include "time_internal.h"
#include "time_port.h"
#include "timer.h"
#include "types.h"

/*
 * 时间模块的每 CPU 状态。时钟硬件和定时器硬件本身由时间端口实现；这里
 * 保存 tick、hrtimer 队列和软件定时器的当前状态。
 */
struct time_cpu time_cpus[MAX_CPUS];

static bool time_initialized;

void time_init_bsp(void)
{
    if (port_this_cpu()->cpu_index != 0U)
        panic("time_init_bsp: must run on the BSP");
    if (time_initialized)
        panic("time_init_bsp: already initialized");

    port_time_init_bsp();

    if (port_time_highres_available()) {
        console_printf("time: tsc=%llu MHz source=%s\n",
                       (unsigned long long)(port_time_tsc_frequency() / 1000000ULL),
                       port_time_source());
    } else {
        console_write("time: TSC unavailable; using coarse tick clock\n");
    }

    port_timer_init_bsp(TIMER_TICK_HZ);
    time_initialized = true;
}

bool time_highres_available(void)
{
    return port_time_highres_available();
}

uint64_t time_now_tsc(void)
{
    return port_time_now_tsc();
}

uint64_t time_tsc_frequency(void)
{
    return port_time_tsc_frequency();
}

uint64_t time_tsc_to_ns(uint64_t tsc)
{
    uint64_t hz = port_time_tsc_frequency();

    if (hz == 0U)
        return 0U;
    return (tsc / hz) * TIME_NS_PER_SEC +
           ((tsc % hz) * TIME_NS_PER_SEC) / hz;
}

uint64_t time_ns_to_tsc(uint64_t ns)
{
    uint64_t hz = port_time_tsc_frequency();

    if (hz == 0U)
        return 0U;
    return (ns / TIME_NS_PER_SEC) * hz +
           ((ns % TIME_NS_PER_SEC) * hz) / TIME_NS_PER_SEC;
}

uint64_t time_now_ns(void)
{
    uint64_t hz = port_time_tsc_frequency();

    if (hz != 0U)
        return time_tsc_to_ns(port_time_now_tsc());

    /*
     * 粗粒度回退：CPU0 的 1 kHz tick 是单一且单调的时钟原点。它仅用于
     * 启动/回退诊断，绝不能作为高精度延迟结论的依据。除此之外，每 CPU 的
     * timer 原点有意保持独立。
     */
    return (uint64_t)atomic_load_acquire_u32(&time_cpu_of(0U)->timer_ticks) *
           1000000ULL;
}

const char *time_source(void)
{
    return port_time_source();
}

bool time_tsc_deadline_supported(void)
{
    return port_time_tsc_deadline_supported();
}
