#include "kt/kernel_cpu.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/task.h"
#include "kt/types.h"
#include "sched_internal.h"

extern struct kt_cpu cbmc_cpu;
extern uint32_t cbmc_ipi_count;
extern uint32_t cbmc_sleep_tick_count;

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

    return 0;
}
