#ifndef KT_TIME_PORT_H
#define KT_TIME_PORT_H

#include "kt/types.h"

/*
 * 时间模块的硬件端口。
 *
 * 时间模块（kernel/time/）负责时钟换算、tick/hrtimer 逻辑和定时器策略。
 * 读取硬件时钟、探测/标定计数器、one-shot/periodic 定时器编程以及定时器
 * 中断入口由 port 提供；时间模块不包含架构头，也不直接访问硬件寄存器。
 */

/* 仅 BSP 初始化一次：探测并标定硬件时钟，设置时钟源。 */
void kt_port_time_init_bsp(void);

/* 高精度时钟是否可用，以及其原始计数器和频率。 */
bool kt_port_time_highres_available(void);
uint64_t kt_port_time_now_counter(void);
uint64_t kt_port_time_counter_frequency(void);
const char *kt_port_time_source(void);
bool kt_port_time_oneshot_supported(void);

/*
 * 仅 BSP、时钟探测之后调用一次：按需标定周期定时器硬件。周期模式需要
 * ticks/interrupt 标定；one-shot 模式若硬件不要求则可不标定。
 */
void kt_port_timer_init_bsp(uint32_t tick_hz);

/* 启动当前 CPU 的定时器硬件。 */
void kt_port_timer_start_oneshot(void);
void kt_port_timer_start_periodic(uint32_t tick_hz);

/* 把当前 CPU 的 one-shot 定时器编程到绝对纳秒 deadline。 */
void kt_port_timer_arm_ns(uint64_t deadline_ns);

/*
 * 定时器中断入口：处理硬件 EOI 并调用时间模块的 tick/hrtimer 逻辑。
 * 由架构 trap 分派器在定时器向量上调用，IF=0，绝不调度。
 */
void kt_port_timer_handle_interrupt(void);

#endif /* KT_TIME_PORT_H */
