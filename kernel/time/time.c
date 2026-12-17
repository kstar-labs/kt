#include "kt/time.h"
#include "kt/host.h"

#include "kt/atomic.h"
#include "kt/kernel_port.h"
#include "time_internal.h"
#include "kt/time_port.h"
#include "kt/timer.h"
#include "kt/types.h"

/*
 * 时间模块的每 CPU 状态。时钟硬件和定时器硬件本身由时间端口实现；这里
 * 保存 tick、hrtimer 队列和软件定时器的当前状态。
 */
struct time_cpu kt_time_cpus[KT_MAX_CPUS];

static bool time_initialized;

void kt_time_init_bsp(void)
{
    if (kt_port_this_cpu()->cpu_index != 0U)
        kt_host_panic("time_init_bsp: must run on the BSP");
    if (time_initialized)
        kt_host_panic("time_init_bsp: already initialized");

    kt_port_time_init_bsp();

    if (kt_port_time_highres_available()) {
        kt_host_log("time: counter=%llu MHz source=%s\n",
                       (unsigned long long)(kt_port_time_counter_frequency() / 1000000ULL),
                       kt_port_time_source());
    } else {
        kt_host_log("time: high-res counter unavailable; using coarse tick clock\n");
    }

    kt_port_timer_init_bsp(KT_TIMER_TICK_HZ);
    time_initialized = true;
}

bool kt_time_highres_available(void)
{
    return kt_port_time_highres_available();
}

uint64_t kt_time_now_counter(void)
{
    return kt_port_time_now_counter();
}

uint64_t kt_time_counter_frequency(void)
{
    return kt_port_time_counter_frequency();
}

uint64_t kt_time_counter_to_ns(uint64_t counter)
{
    uint64_t hz = kt_port_time_counter_frequency();

    if (hz == 0U)
        return 0U;
    return (counter / hz) * KT_TIME_NS_PER_SEC +
           ((counter % hz) * KT_TIME_NS_PER_SEC) / hz;
}

uint64_t kt_time_ns_to_counter(uint64_t ns)
{
    uint64_t hz = kt_port_time_counter_frequency();

    if (hz == 0U)
        return 0U;
    return (ns / KT_TIME_NS_PER_SEC) * hz +
           ((ns % KT_TIME_NS_PER_SEC) * hz) / KT_TIME_NS_PER_SEC;
}

uint64_t kt_time_now_ns(void)
{
    uint64_t hz = kt_port_time_counter_frequency();

    if (hz != 0U)
        return kt_time_counter_to_ns(kt_port_time_now_counter());

    /*
     * 粗粒度回退：CPU0 的 1 kHz tick 是单一且单调的时钟原点。它仅用于
     * 启动/回退诊断，绝不能作为高精度延迟结论的依据。除此之外，每 CPU 的
     * timer 原点有意保持独立。
     */
    return (uint64_t)kt_atomic_load_acquire_u32(&time_cpu_of(0U)->timer_ticks) *
           1000000ULL;
}

const char *kt_time_source(void)
{
    return kt_port_time_source();
}

bool kt_time_oneshot_supported(void)
{
    return kt_port_time_oneshot_supported();
}
