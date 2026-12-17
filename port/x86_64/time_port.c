#include "kt/time_port.h"

#define X86_TSC_MIN_HZ 50000000ULL
#define X86_TSC_MAX_HZ 10000000000ULL

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/io.h"
#include "lapic.h"
#include "panic.h"
#include "kt/time.h"
#include "kt/timer.h"
#include "trap.h"
#include "kt/types.h"

/*
 * x86_64 时间硬件端口：TSC 频率探测、时钟读取、LAPIC timer 编程和
 * 定时器中断入口。时间模块只通过 time_port.h 使用这些能力。
 */
#define PIT_CMD_PORT 0x43U
#define PIT_CH2_PORT 0x42U
#define PIT_INPUT_HZ 1193182ULL
#define PIT_CMD_CH2_MODE0 0xB0U
#define PIT_WAIT_TSC_TICKS 2000000ULL
#define PIT_MIN_ELAPSED 200U

typedef struct {
    uint32_t eax;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
} cpuid_result_t;

static uint64_t time_tsc_hz;
static const char *time_tsc_source = "none";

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

            if (hz >= X86_TSC_MIN_HZ && hz <= X86_TSC_MAX_HZ) {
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

            if (hz >= X86_TSC_MIN_HZ && hz <= X86_TSC_MAX_HZ) {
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

        if (hz < X86_TSC_MIN_HZ || hz > X86_TSC_MAX_HZ)
            return false;
        *out_hz = hz;
    }
    return true;
}

void kt_port_time_init_bsp(void)
{
    const char *source = "none";
    uint64_t hz = 0U;

    if (time_tsc_hz != 0U)
        panic("port_time_init_bsp: already initialized");

    if (tsc_freq_from_cpuid(&hz)) {
        source = "cpuid";
    } else if (tsc_freq_from_pit(&hz)) {
        source = "pit";
    } else {
        hz = 0U;
        source = "none";
    }

    if (hz < X86_TSC_MIN_HZ || hz > X86_TSC_MAX_HZ) {
        hz = 0U;
        source = "none";
    }

    time_tsc_hz = hz;
    time_tsc_source = source;
}

bool kt_port_time_highres_available(void)
{
    return time_tsc_hz != 0U;
}

uint64_t kt_port_time_now_counter(void)
{
    return arch_read_tsc();
}

uint64_t kt_port_time_counter_frequency(void)
{
    return time_tsc_hz;
}

const char *kt_port_time_source(void)
{
    return time_tsc_source;
}

bool kt_port_time_oneshot_supported(void)
{
    cpuid_result_t leaf = cpuid(1U);

    return (leaf.ecx & (1U << 24)) != 0U;
}

void kt_port_timer_init_bsp(uint32_t tick_hz)
{
    if (!kt_port_time_highres_available() || !kt_port_time_oneshot_supported())
        lapic_timer_calibrate(tick_hz);
}

void kt_port_timer_start_oneshot(void)
{
    lapic_timer_start_oneshot((uint8_t)TRAP_VECTOR_TIMER);
}

void kt_port_timer_start_periodic(uint32_t tick_hz)
{
    lapic_timer_start((uint8_t)TRAP_VECTOR_TIMER, tick_hz);
}

void kt_port_timer_arm_ns(uint64_t deadline_ns)
{
    uint64_t hz = time_tsc_hz;
    uint64_t deadline_tsc;

    if (hz == 0U)
        panic("port_timer_arm_ns: highres timer is not initialized");

    deadline_tsc = (deadline_ns / KT_TIME_NS_PER_SEC) * hz +
                   ((deadline_ns % KT_TIME_NS_PER_SEC) * hz) / KT_TIME_NS_PER_SEC;
    lapic_timer_arm_tsc(deadline_tsc);
}

void kt_port_timer_handle_interrupt(void)
{
    kt_timer_interrupt();
    lapic_eoi();
}
