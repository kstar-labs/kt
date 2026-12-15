#ifndef TASK_LAB_TIME_H
#define TASK_LAB_TIME_H

#include "types.h"

/*
 * 高精度时间基准，阶段 8 的前期准备。
 *
 * BSP 只检测一次不变 TSC 频率（优先使用 CPUID.15H/16H，QEMU 回退方案为
 * 测量 PIT 通道 2），并将其发布给所有 CPU。time_now_ns() 按 TSC 单调递增，
 * 可在任务上下文和 IRQ 上下文中安全调用；不会获取任何锁。若无法标定 TSC，
 * 则高精度路径不可用，改用基于 tick 的粗粒度回退。
 */
#define TIME_NS_PER_SEC 1000000000ULL
#define TIME_TSC_MIN_HZ 50000000ULL
#define TIME_TSC_MAX_HZ 10000000000ULL

/* 仅限 BSP：在启动 AP 和定时器标定之前标定一次 TSC。 */
void time_init_bsp(void);

/* 当 TSC 频率已标定且时间戳为高精度时返回 true。 */
bool time_highres_available(void);

/* 原始 TSC / 已标定频率及换算。 */
uint64_t time_now_tsc(void);
uint64_t time_tsc_frequency(void);
uint64_t time_tsc_to_ns(uint64_t tsc);
uint64_t time_ns_to_tsc(uint64_t ns);

/* 单调纳秒时间；TSC 不存在时回退到 BSP 的粗粒度 tick。 */
uint64_t time_now_ns(void);

/* "cpuid"、"pit" 或 "none"（仅用于诊断）。 */
const char *time_source(void);

/* CPUID.01H:ECX.TSC_Deadline（LAPIC TSC-deadline one-shot 能力）。 */
bool time_tsc_deadline_supported(void);

#endif /* TASK_LAB_TIME_H */
