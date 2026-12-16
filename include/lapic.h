#ifndef TASK_LAB_LAPIC_H
#define TASK_LAB_LAPIC_H

#include "kt/types.h"

/*
 * xAPIC（MMIO）模式下的 Local APIC。
 *
 * 每个 CPU 都必须在加载 IDT 之后、开中断之前调用 lapic_init()。
 * 它启用 APIC、屏蔽 LVT 各源，并设置 spurious 向量。阶段 4 启用
 * 定时器时，由 lapic_timer_start() 显式解除屏蔽并启动定时器。
 */
void lapic_init(void);
uint32_t lapic_id(void);
bool lapic_timer_masked(void);

/*
 * 只在 BSP 上、AP 启动之前标定一次 LAPIC timer。测得的
 * ticks/interrupt 值由所有 CPU 共用（LAPIC timer 频率相同）；
 * AP 不得在 BSP 启动期间同时使用 PIT。
 */
void lapic_timer_calibrate(uint32_t hz);

/*
 * 使用标定出的 ticks/interrupt 值，让本 CPU 的 LAPIC timer 以 `hz`
 * 周期模式启动。要求 IF=0 且此前已完成 BSP 标定；结束后定时器
 * 保持未屏蔽状态。
 */
void lapic_timer_start(uint8_t vector, uint32_t hz);

/*
 * TSC-deadline one-shot 模式。lapic_timer_start_oneshot() 清除当前
 * deadline，并把 LVT timer 置为 TSC-deadline 模式；
 * lapic_timer_arm_tsc() 写入绝对的 TSC deadline。
 * 要求 IF=0，并支持 CPUID.01H:ECX.TSC_Deadline。
 */
void lapic_timer_start_oneshot(uint8_t vector);
void lapic_timer_arm_tsc(uint64_t deadline_tsc);
void lapic_eoi(void);
void lapic_send_ipi(uint32_t apic_id, uint8_t vector);
void lapic_send_init(uint32_t apic_id);
void lapic_send_sipi(uint32_t apic_id, uint8_t vector);

#endif /* TASK_LAB_LAPIC_H */
