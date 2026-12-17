#include "kt/preempt.h"
#include "kt/host.h"

#include "kt/atomic.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

void kt_preempt_disable(void)
{
    uint64_t flags = kt_port_irq_save();
    struct kt_task *cur = kt_port_this_cpu()->current;

    /*
     * 中断开启时的普通 kt_spin_lock 会调用这里。读 current 和递增 preempt_count 之间
     * 若被抢占并迁移，count 会记到错误的任务上；关中断把这两个动作变成原子。
     */
    if (cur != NULL)
        cur->preempt_count++;
    kt_port_irq_restore(flags);
}

void kt_preempt_enable(void)
{
    uint64_t flags = kt_port_irq_save();
    struct kt_cpu *cpu = kt_port_this_cpu();
    struct kt_task *cur = cpu->current;

    if (cur == NULL) {
        kt_port_irq_restore(flags);
        return;
    }
    if (cur->preempt_count == 0U)
        kt_host_panic("preempt_enable: underflow on task %u", cur->id);

    cur->preempt_count--;
    if (cur->preempt_count == 0U && kt_port_irq_flags_enabled(flags) && !kt_port_in_irq_context() &&
        kt_atomic_load_acquire_u32(&cpu->need_resched) != 0U) {
        /*
         * 递减到 0 后任务已经可抢占；在恢复调用方的本地中断之前保持关中断并
         * 消费 need_resched，避免任务在读取旧 CPU 的 need_resched 之前被
         * 抢占甚至迁移。kt_sched_schedule() 自己保存/恢复关中断状态。
         */
        kt_sched_schedule();
    }
    kt_port_irq_restore(flags);
}

bool kt_preemptible(void)
{
    uint64_t flags = kt_port_irq_save();
    struct kt_cpu *cpu = kt_port_this_cpu();
    bool result = !kt_port_in_irq_context() &&
                  (cpu->current == NULL || cpu->current->preempt_count == 0U);

    kt_port_irq_restore(flags);
    return result;
}
