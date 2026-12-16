#include "preempt.h"

#include "atomic.h"
#include "kernel_cpu.h"
#include "kernel_port.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "types.h"

void preempt_disable(void)
{
    uint64_t flags = port_irq_save();
    struct task *cur = port_this_cpu()->current;

    /*
     * 中断开启时的普通 spin_lock 会调用这里。读 current 和递增 preempt_count 之间
     * 若被抢占并迁移，count 会记到错误的任务上；关中断把这两个动作变成原子。
     */
    if (cur != NULL)
        cur->preempt_count++;
    port_irq_restore(flags);
}

void preempt_enable(void)
{
    uint64_t flags = port_irq_save();
    struct cpu *cpu = port_this_cpu();
    struct task *cur = cpu->current;

    if (cur == NULL) {
        port_irq_restore(flags);
        return;
    }
    if (cur->preempt_count == 0U)
        panic("preempt_enable: underflow on task %u", cur->id);

    cur->preempt_count--;
    if (cur->preempt_count == 0U && port_irq_flags_enabled(flags) && !port_in_irq_context() &&
        atomic_load_acquire_u32(&cpu->need_resched) != 0U) {
        /*
         * 递减到 0 后任务已经可抢占；在恢复调用方的本地中断之前保持关中断并
         * 消费 need_resched，避免任务在读取旧 CPU 的 need_resched 之前被
         * 抢占甚至迁移。sched_schedule() 自己保存/恢复关中断状态。
         */
        sched_schedule();
    }
    port_irq_restore(flags);
}

bool preemptible(void)
{
    uint64_t flags = port_irq_save();
    struct cpu *cpu = port_this_cpu();
    bool result = !port_in_irq_context() &&
                  (cpu->current == NULL || cpu->current->preempt_count == 0U);

    port_irq_restore(flags);
    return result;
}
