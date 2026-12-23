#include "kt/kernel_cpu.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/task.h"
#include "kt/types.h"
#include "sched_internal.h"

extern struct kt_cpu kt_cpus[KT_MAX_CPUS];
#define cbmc_cpu (kt_cpus[0])
extern uint32_t cbmc_ipi_count;
extern uint32_t cbmc_sleep_tick_count;
extern struct kt_task cbmc_ready_task;

void kt_sched_kick_cpu(struct kt_cpu *cpu);

static bool cbmc_tick_true(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    (void)task;
    return true;
}

static bool cbmc_tick_false(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    (void)task;
    return false;
}

static const struct kt_sched_class cbmc_class_tick_true = {
    .name = "cbmc-tick-true", .tick = cbmc_tick_true,
};
static const struct kt_sched_class cbmc_class_tick_false = {
    .name = "cbmc-tick-false", .tick = cbmc_tick_false,
};

/*
 * CBMC harness for scheduler initialization and IRQ-facing kick/tick paths.
 *
 * It exercises actual sched.c code without running a context switch. Full
 * enqueue/unblock/schedule paths depend on scheduler classes and context
 * switching; those are represented in SchedulerIRQ.tla and are future CBMC
 * work. Here we verify that initialization produces the documented CPU
 * state, and that current/request_resched/kick/tick paths preserve their
 * simple contracts.
 */
int main(void)
{
    static struct kt_task idle;
    struct kt_cpu other;
    struct kt_cpu peer_a;
    struct kt_cpu peer_b;
    struct sched_cpu_pair_lock pair;
    uint32_t ipi_before;

    idle.id = 1U;
    idle.state = KT_TASK_STATE_RUNNING;
    idle.cpu.affinity = 0U;
    idle.sched.class = &kt_sched_class_idle;

    cbmc_cpu.cpu_index = 0U;
    cbmc_cpu.current = NULL;
    cbmc_cpu.idle_task = NULL;
    cbmc_cpu.finish_task = NULL;
    cbmc_cpu.next_task = NULL;
    cbmc_cpu.online = 1U;
    cbmc_cpu.need_resched = 0U;

    kt_sched_init(&idle);

    __CPROVER_assert(cbmc_cpu.current == &idle, "sched init installs idle");
    __CPROVER_assert(cbmc_cpu.idle_task == &idle, "sched init records idle");
    __CPROVER_assert(cbmc_cpu.finish_task == NULL, "no finish task after init");
    __CPROVER_assert(cbmc_cpu.next_task == NULL, "no next task after init");
    __CPROVER_assert(cbmc_cpu.runq.count == 0, "fair runq empty after init");
    __CPROVER_assert(cbmc_cpu.sleepq.count == 0, "sleepq empty after init");
    __CPROVER_assert(cbmc_cpu.rq_lock.lock == 0U, "rq_lock initially released");
    __CPROVER_assert(idle.cpu.on_cpu, "idle is on_cpu");
    __CPROVER_assert(!idle.sched.on_rq, "idle is not on a runqueue");
    __CPROVER_assert(!idle.cpu.wake_pending, "idle has no wake_pending");
    __CPROVER_assert(kt_sched_current() == &idle, "current returns idle");

    kt_sched_request_resched();
    __CPROVER_assert(kt_sched_need_resched(), "request_resched sets need_resched");
    __CPROVER_assert(cbmc_cpu.need_resched != 0U, "need_resched is visible");

    idle.sched.class = &cbmc_class_tick_true;
    __CPROVER_assert(kt_sched_tick(), "tick class result true propagated");
    idle.sched.class = &cbmc_class_tick_false;
    __CPROVER_assert(!kt_sched_tick(), "tick class result false propagated");
    __CPROVER_assert(cbmc_cpu.rq_lock.lock == 0U, "rq_lock released after tick");

    cbmc_sleep_tick_count = 0U;
    cbmc_cpu.need_resched = 0U;
    idle.sched.class = &cbmc_class_tick_true;
    kt_sched_tick_event();
    __CPROVER_assert(cbmc_sleep_tick_count == 1U, "tick event notifies sleepers");
    __CPROVER_assert(cbmc_cpu.need_resched != 0U, "tick event requests resched");

    peer_a.cpu_index = 1U;
    peer_b.cpu_index = 0U;
    kt_sched_lock_cpu_pair(&peer_a, &peer_b, &pair);
    __CPROVER_assert(pair.first == &peer_b && pair.second == &peer_a,
                     "cpu-pair lock orders lower index first");
    __CPROVER_assert(peer_a.rq_lock.lock == 1U && peer_b.rq_lock.lock == 1U,
                     "cpu-pair lock acquires both rq_locks");
    kt_sched_unlock_cpu_pair(&pair);
    __CPROVER_assert(peer_a.rq_lock.lock == 0U && peer_b.rq_lock.lock == 0U,
                     "cpu-pair unlock releases both rq_locks");
    kt_sched_lock_cpu_pair(&peer_a, &peer_a, &pair);
    __CPROVER_assert(pair.first == &peer_a && pair.second == NULL,
                     "same-CPU pair locks once");
    __CPROVER_assert(peer_a.rq_lock.lock == 1U,
                     "same-CPU pair acquired rq_lock");
    kt_sched_unlock_cpu_pair(&pair);
    __CPROVER_assert(peer_a.rq_lock.lock == 0U,
                     "same-CPU pair unlock released rq_lock");

    cbmc_ipi_count = 0U;
    kt_sched_kick_cpu(&cbmc_cpu);
    __CPROVER_assert(cbmc_ipi_count == 0U, "kick self does not send IPI");

    other = cbmc_cpu;
    other.cpu_index = 1U;
    other.online = 1U;
    ipi_before = cbmc_ipi_count;
    kt_sched_kick_cpu(&other);
    __CPROVER_assert(cbmc_ipi_count == ipi_before + 1U, "kick online peer sends IPI");

    other.online = 0U;
    ipi_before = cbmc_ipi_count;
    kt_sched_kick_cpu(&other);
    __CPROVER_assert(cbmc_ipi_count == ipi_before, "kick offline peer sends no IPI");

    /* Enqueue/unblock paths: use the real sched.c paths with a fair class
       enqueue stub that only maintains task->sched.on_rq. */
    {
        static struct kt_task enqueue_task;
        static struct kt_task unblock_task;
        uint32_t ipi_before;

        idle.sched.class = &kt_sched_class_idle;
        idle.sched.on_rq = false;
        idle.sched.yield_requested = false;
        idle.state = KT_TASK_STATE_RUNNING;
        idle.preempt_count = 0U;
        idle.cpu.on_cpu = true;
        idle.cpu.affinity = 0U;
        idle.cpu.wake_pending = false;
        idle.cpu.switching_out = false;
        cbmc_cpu.current = &idle;
        cbmc_cpu.idle_task = &idle;
        cbmc_cpu.finish_task = NULL;
        cbmc_cpu.next_task = NULL;
        cbmc_cpu.need_resched = 0U;
        cbmc_cpu.online = 1U;
        cbmc_cpu.rq_lock.lock = 0U;

        enqueue_task.id = 3U;
        enqueue_task.state = KT_TASK_STATE_READY;
        enqueue_task.sched.class = &kt_sched_class_fair;
        enqueue_task.sched.on_rq = false;
        enqueue_task.sched.policy = KT_TASK_SCHED_NORMAL;
        enqueue_task.sched.rt_priority = 0U;
        enqueue_task.sched.yield_requested = false;
        enqueue_task.sched.rt_requeue_head = false;
        enqueue_task.cpu.affinity = 0U;
        enqueue_task.cpu.pinned = true;
        enqueue_task.cpu.on_cpu = false;
        enqueue_task.cpu.wake_pending = false;
        enqueue_task.cpu.switching_out = false;
        ipi_before = cbmc_ipi_count;
        kt_sched_enqueue(&enqueue_task);
        __CPROVER_assert(enqueue_task.sched.on_rq,
                         "enqueue marks fair task on_rq");
        __CPROVER_assert(cbmc_cpu.need_resched != 0U,
                         "enqueue requests resched on local CPU");
        __CPROVER_assert(cbmc_ipi_count == ipi_before + 1U,
                         "enqueue local preemption kicks local CPU");

        unblock_task.id = 4U;
        unblock_task.state = KT_TASK_STATE_BLOCKED;
        unblock_task.sched.class = &kt_sched_class_fair;
        unblock_task.sched.on_rq = false;
        unblock_task.sched.policy = KT_TASK_SCHED_NORMAL;
        unblock_task.sched.rt_priority = 0U;
        unblock_task.sched.yield_requested = false;
        unblock_task.sched.rt_requeue_head = false;
        unblock_task.cpu.affinity = 0U;
        unblock_task.cpu.pinned = true;
        unblock_task.cpu.on_cpu = false;
        unblock_task.cpu.wake_pending = false;
        unblock_task.cpu.switching_out = false;
        unblock_task.wait.timed = false;
        unblock_task.timing.hrtimer_deadline_ns = 0U;
        cbmc_cpu.need_resched = 0U;
        ipi_before = cbmc_ipi_count;
        __CPROVER_assert(kt_sched_unblock(&unblock_task),
                         "unblock wakes blocked task");
        __CPROVER_assert(unblock_task.state == KT_TASK_STATE_READY,
                         "unblocked task becomes READY");
        __CPROVER_assert(unblock_task.sched.on_rq,
                         "unblocked task is queued");
        __CPROVER_assert(cbmc_cpu.need_resched != 0U,
                         "unblock requests resched on local CPU");
        __CPROVER_assert(cbmc_ipi_count == ipi_before + 1U,
                         "unblock local preemption kicks local CPU");
    }

    /* Schedule path: idle current and one fair-class ready task. The class
       pick_next is a harness stub, but the real sched.c state transition,
       rq_lock handling and finish_switch path are exercised. */
    idle.sched.class = &kt_sched_class_idle;
    idle.sched.on_rq = false;
    idle.sched.yield_requested = false;
    idle.state = KT_TASK_STATE_RUNNING;
    idle.preempt_count = 0U;
    idle.cpu.on_cpu = true;
    idle.cpu.affinity = 0U;
    idle.cpu.wake_pending = false;
    idle.cpu.switching_out = false;

    cbmc_ready_task.id = 2U;
    cbmc_ready_task.state = KT_TASK_STATE_READY;
    cbmc_ready_task.sched.class = &kt_sched_class_fair;
    cbmc_ready_task.sched.on_rq = false;
    cbmc_ready_task.sched.yield_requested = false;
    cbmc_ready_task.sched.rt_requeue_head = false;
    cbmc_ready_task.cpu.affinity = 0U;
    cbmc_ready_task.cpu.on_cpu = false;
    cbmc_ready_task.cpu.wake_pending = false;
    cbmc_ready_task.cpu.switching_out = false;
    cbmc_ready_task.sp = 1U;
    cbmc_ready_task.preempt_count = 0U;

    cbmc_cpu.current = &idle;
    cbmc_cpu.idle_task = &idle;
    cbmc_cpu.finish_task = NULL;
    cbmc_cpu.next_task = NULL;
    cbmc_cpu.need_resched = 0U;
    cbmc_cpu.rq_lock.lock = 0U;

    kt_sched_schedule();
    __CPROVER_assert(cbmc_cpu.current == &cbmc_ready_task,
                     "schedule publishes ready task as current");
    __CPROVER_assert(cbmc_ready_task.state == KT_TASK_STATE_RUNNING,
                     "scheduled task becomes RUNNING");
    __CPROVER_assert(cbmc_ready_task.cpu.on_cpu,
                     "scheduled task is on_cpu");
    __CPROVER_assert(idle.state == KT_TASK_STATE_READY,
                     "idle task returns to READY after switch");
    __CPROVER_assert(!idle.cpu.on_cpu, "idle task is no longer on_cpu");
    __CPROVER_assert(cbmc_cpu.finish_task == NULL,
                     "finish_switch signs off completed switch");
    __CPROVER_assert(cbmc_cpu.next_task == NULL,
                     "finish_switch clears next_task");
    __CPROVER_assert(cbmc_cpu.rq_lock.lock == 0U,
                     "rq_lock released after schedule");

    return 0;
}
