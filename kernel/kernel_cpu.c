#include "kernel_cpu.h"

#include "atomic.h"
#include "panic.h"
#include "sched.h"

/*
 * 调度运行时拥有每 CPU 调度状态数组。宿主在 CPU bring-up 时通过
 * sched_cpu_bind() 绑定身份并设置自己的每 CPU 寻址基址；宿主硬件、异常、
 * 定时器硬件、诊断和 latency 状态在宿主的 struct host_cpu 中。
 */
struct cpu cpus[MAX_CPUS];

struct cpu *sched_cpu_bind(uint32_t cpu_index)
{
    struct cpu *cpu;

    if (cpu_index >= CONFIG_SMP_CPUS || cpu_index >= MAX_CPUS)
        panic("sched_cpu_bind: invalid cpu %u", cpu_index);

    cpu = &cpus[cpu_index];
    if (cpu->self != NULL && (cpu->self != cpu || cpu->cpu_index != cpu_index))
        panic("sched_cpu_bind: cpu %u already bound", cpu_index);

    cpu->self = cpu;
    cpu->cpu_index = cpu_index;
    return cpu;
}

void sched_cpu_set_online(uint32_t cpu_index, bool online)
{
    struct cpu *cpu;
    uint32_t value = online ? 1U : 0U;

    if (cpu_index >= CONFIG_SMP_CPUS || cpu_index >= MAX_CPUS)
        panic("sched_cpu_set_online: invalid cpu %u", cpu_index);

    cpu = &cpus[cpu_index];
    if (cpu->self != cpu)
        panic("sched_cpu_set_online: cpu %u is not bound", cpu_index);

    atomic_store_release_u32(&cpu->online, value);
}

bool sched_cpu_is_online(uint32_t cpu_index)
{
    if (cpu_index >= CONFIG_SMP_CPUS || cpu_index >= MAX_CPUS)
        return false;
    return atomic_load_acquire_u32(&cpus[cpu_index].online) != 0U;
}
