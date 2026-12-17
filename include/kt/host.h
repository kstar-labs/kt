#ifndef KT_HOST_H
#define KT_HOST_H

#include "kt/config.h"
#include "kt/types.h"

struct kt_task;

/*
 * 宿主必须提供的服务。
 *
 * 可移植核心不直接包含宿主的 panic/console/latency 头，也不调用宿主的
 * 全局函数；它只依赖这个接口。port 接口（kernel_port.h/time_port.h）
 * 另行定义。
 *
 * kt_host_panic() 始终必需。按默认配置，宿主还必须实现 kt_host_log() 和
 * 五个 kt_host_latency_*()；把 KT_CONFIG_ENABLE_LOG / KT_CONFIG_ENABLE_LATENCY
 * 设为 0 可以把它们从核心的链接依赖中去掉。
 */

/* 致命错误：不得返回。宿主可以选择打印 fmt 和参数后停机或终止测试。 */
KT_NORETURN void kt_host_panic(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

#if KT_CONFIG_ENABLE_LOG
/* 可选的诊断日志：支持 printf 风格的格式化。 */
void kt_host_log(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));
#else
#define kt_host_log(...) ((void)0)
#endif

#if KT_CONFIG_ENABLE_LATENCY
/* 可选的调度/定时器延迟观测钩子。 */
void kt_host_latency_mark_wake(struct kt_task *task);
void kt_host_latency_mark_run(struct kt_task *task, uint64_t now_ns);
void kt_host_latency_switch(void);
void kt_host_latency_tick(uint64_t now_ns);
void kt_host_latency_timer_irq(uint64_t latency_ns);
#else
#define kt_host_latency_mark_wake(task) ((void)0)
#define kt_host_latency_mark_run(task, now_ns) ((void)0)
#define kt_host_latency_switch() ((void)0)
#define kt_host_latency_tick(now_ns) ((void)0)
#define kt_host_latency_timer_irq(latency_ns) ((void)0)
#endif

#endif /* KT_HOST_H */
