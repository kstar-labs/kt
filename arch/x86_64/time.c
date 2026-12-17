#include "kt/time.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/io.h"
#include "delay.h"
#include "kt/types.h"

/*
 * x86_64 启动期忙等延迟。它独立于基于中断的定时器：AP 启动与 LAPIC
 * 标定需要在调度器或任务上下文存在之前做短暂等待。TSC 时基完成标定后
 * 按 TSC 延迟；若不可用，则回退到 PIT 通道 2 的 one-shot 忙等。
 *
 * 时间模块的硬件时钟探测、读取和定时器编程在
 * port/x86_64/time_port.c；这里只保留宿主内核自身的忙等原语。
 */
#define PIT_CMD_PORT 0x43U
#define PIT_CH2_PORT 0x42U
#define PIT_INPUT_HZ 1193182ULL
#define PIT_CMD_CH2_MODE0 0xB0U
#define PIT_PORT61 0x61U
#define PIT_PORT61_OUT 0x20U
#define PIT_CHUNK_US 50000U
#define PIT_MAX_COUNT 0xFFFFU

static void pit_wait_count(uint32_t count)
{
    uint8_t port61 = inb(PIT_PORT61);

    outb(PIT_PORT61, (uint8_t)(port61 & ~0x03U)); /* 门控拉低，关闭扬声器 */
    outb(PIT_CMD_PORT, PIT_CMD_CH2_MODE0);
    outb(PIT_CH2_PORT, (uint8_t)count);
    outb(PIT_CH2_PORT, (uint8_t)(count >> 8));
    outb(PIT_PORT61, (uint8_t)((port61 & ~0x02U) | 0x01U)); /* 门控拉高 */

    while ((inb(PIT_PORT61) & PIT_PORT61_OUT) == 0U)
        arch_cpu_relax();

    outb(PIT_PORT61, (uint8_t)(port61 & ~0x03U));
}

void arch_delay_us(uint32_t us)
{
    if (kt_time_highres_available()) {
        uint64_t hz = kt_time_counter_frequency();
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
