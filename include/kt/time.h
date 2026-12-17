#ifndef KT_TIME_H
#define KT_TIME_H

#include "kt/types.h"

/*
 * 高精度时间基准。
 *
 * BSP 只探测/标定一次硬件高精度计数器，并通过时间端口发布给所有 CPU。
 * 计数器读取频率与 one-shot 能力由 port 提供。模块负责纳秒换算和粗粒度
 * tick 回退；kt_time_now_ns() 单调递增，可在任务上下文和 IRQ 上下文中安全
 * 调用，不获取任何锁。
 *
 * 不同架构可以使用不同的计数器（x86_64 参考 port 使用 TSC，AArch64 port
 * 可以使用 CNTPCT 等），这些硬件细节不属于本模块的公共 API。
 */
#define KT_TIME_NS_PER_SEC 1000000000ULL

/* 仅限 BSP：在启动 AP 和定时器硬件之前初始化高精度时钟。 */
void kt_time_init_bsp(void);

/* 高精度计数器是否可用。 */
bool kt_time_highres_available(void);

/* 原始高精度计数器、已标定频率及换算。 */
uint64_t kt_time_now_counter(void);
uint64_t kt_time_counter_frequency(void);
uint64_t kt_time_counter_to_ns(uint64_t counter);
uint64_t kt_time_ns_to_counter(uint64_t ns);

/* 单调纳秒时间；高精度计数器不可用时回退到 BSP 的粗粒度 tick。 */
uint64_t kt_time_now_ns(void);

/* 硬件时钟源名称（用于诊断；由 port 定义）。 */
const char *kt_time_source(void);

/* 当前硬件是否支持用于 one-shot 定时器的高精度计数器能力。 */
bool kt_time_oneshot_supported(void);

#endif /* KT_TIME_H */
