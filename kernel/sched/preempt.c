#include "preempt.h"

#include "arch/x86_64/cpu.h"
#include "atomic.h"
#include "cpu.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "trap.h"
#include "types.h"

void preempt_disable(void)
{
    uint64_t flags = arch_irq_save();
    struct task *cur = this_cpu()->current;

    /*
     * IF=1 的普通 spin_lock 会调用这里。读 current 和递增 preempt_count 之间
     * 若被抢占并迁移，count 会记到错误的任务上；关中断把这两个动作变成原子。
     */
    if (cur != NULL)
        cur->preempt_count++;
    arch_irq_restore(flags);
}

void preempt_enable(void)
{
    uint64_t flags = arch_irq_save();
    struct cpu *cpu = this_cpu();
    struct task *cur = cpu->current;

    if (cur == NULL) {
        arch_irq_restore(flags);
        return;
    }
    if (cur->preempt_count == 0U)
        panic("preempt_enable: underflow on task %u", cur->id);

    cur->preempt_count--;
    if (cur->preempt_count == 0U && arch_irq_flags_enabled(flags) && !in_irq_context() &&
        atomic_load_acquire_u32(&cpu->need_resched) != 0U) {
        /*
         * 递减到 0 后任务已经可抢占；在恢复调用方的 IF 之前保持关中断并
         * 消费 need_resched，避免任务在读取旧 CPU 的 need_resched 之前被
         * 抢占甚至迁移。sched_schedule() 自己保存/恢复关中断状态。
         */
        sched_schedule();
    }
    arch_irq_restore(flags);
}

bool preemptible(void)
{
    uint64_t flags = arch_irq_save();
    struct cpu *cpu = this_cpu();
    bool result = cpu->irq_depth == 0U && (cpu->current == NULL || cpu->current->preempt_count == 0U);

    arch_irq_restore(flags);
    return result;
}
