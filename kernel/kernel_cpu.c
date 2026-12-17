#include "kt/kernel_cpu.h"
#include "kt/host.h"

#include "kt/atomic.h"
#include "kt/sched.h"

/*
 * 调度运行时拥有每 CPU 调度状态数组。宿主在 CPU bring-up 时通过
 * kt_sched_cpu_bind() 绑定身份并设置自己的每 CPU 寻址基址；宿主硬件、异常、
 * 定时器硬件、诊断和 latency 状态在宿主的 struct host_cpu 中。
 */
struct kt_cpu kt_cpus[KT_MAX_CPUS];

struct kt_cpu *kt_sched_cpu_bind(uint32_t cpu_index)
{
    struct kt_cpu *cpu;

    if (cpu_index >= KT_CONFIG_SMP_CPUS || cpu_index >= KT_MAX_CPUS)
        kt_host_panic("sched_cpu_bind: invalid cpu %u", cpu_index);

    cpu = &kt_cpus[cpu_index];
    if (cpu->self != NULL && (cpu->self != cpu || cpu->cpu_index != cpu_index))
        kt_host_panic("sched_cpu_bind: cpu %u already bound", cpu_index);

    cpu->self = cpu;
    cpu->cpu_index = cpu_index;
    return cpu;
}

void kt_sched_cpu_set_online(uint32_t cpu_index, bool online)
{
    struct kt_cpu *cpu;
    uint32_t value = online ? 1U : 0U;

    if (cpu_index >= KT_CONFIG_SMP_CPUS || cpu_index >= KT_MAX_CPUS)
        kt_host_panic("sched_cpu_set_online: invalid cpu %u", cpu_index);

    cpu = &kt_cpus[cpu_index];
    if (cpu->self != cpu)
        kt_host_panic("sched_cpu_set_online: cpu %u is not bound", cpu_index);

    kt_atomic_store_release_u32(&cpu->online, value);
}

bool kt_sched_cpu_is_online(uint32_t cpu_index)
{
    if (cpu_index >= KT_CONFIG_SMP_CPUS || cpu_index >= KT_MAX_CPUS)
        return false;
    return kt_atomic_load_acquire_u32(&kt_cpus[cpu_index].online) != 0U;
}
