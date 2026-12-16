#include "kernel_cpu.h"

/*
 * 调度运行时拥有每 CPU 状态数组；宿主/port 负责在 CPU 启动时设置
 * self/cpu_index 等身份字段，并通过 port_this_cpu() 返回对应槽位。
 * 宿主硬件字段和调度器字段目前共用一个 struct cpu，后续再拆分。
 */
struct cpu cpus[MAX_CPUS];
