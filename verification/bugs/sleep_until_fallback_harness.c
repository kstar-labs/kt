/*
 * CBMC reproducer: kt_task_sleep_until_ns() tick-fallback loses long sleeps.
 *
 * This harness is EXPECTED TO FAIL until the bug is fixed. It compiles the real
 * kernel/task.c and stops at kt_task_sleep_ticks()'s scheduling point with a
 * hook that checks the deadline that was actually programmed.
 */
#include "kt/hrtimer.h"
#include "kt/kernel_cpu.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"

extern struct kt_cpu cbmc_cpu;
extern struct kt_task cbmc_current_task;
extern struct kt_task cbmc_idle_task;
extern void (*cbmc_schedule_hook)(void);

static uint64_t cbmc_time_now_ns_value = 0U;
static bool cbmc_time_highres_value;
static bool cbmc_timer_oneshot_value;
static uint32_t cbmc_timer_ticks_value;

uint64_t kt_time_now_ns(void)
{
    return cbmc_time_now_ns_value;
}

bool kt_time_highres_available(void)
{
    return cbmc_time_highres_value;
}

bool kt_timer_oneshot_enabled(void)
{
    return cbmc_timer_oneshot_value;
}

uint32_t kt_timer_ticks_current(void)
{
    return cbmc_timer_ticks_value;
}

uint32_t kt_timer_ticks_of(uint32_t cpu_index)
{
    (void)cpu_index;
    return cbmc_timer_ticks_value;
}

void kt_hrtimer_start_locked(struct kt_cpu *cpu, struct kt_task *task,
                             uint64_t deadline_ns)
{
    (void)cpu;
    (void)task;
    (void)deadline_ns;
}

void kt_hrtimer_cancel_locked(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    (void)task;
}

void kt_timer_rearm_locked(void)
{
}

static void check_programmed_deadline(void)
{
    __CPROVER_assert(cbmc_current_task.wait.timed,
                     "fallback sleep uses timed tick wait");
    __CPROVER_assert(cbmc_current_task.wait.deadline_ticks == 0x80000002U,
                     "fallback converts the absolute deadline to tick count");
    /*
     * kt_task_sleep_ticks() requires ticks < 2^31 (include/kt/task.h:503).
     * With deadline_ticks = 0x80000002, kt_timer_tick_reached(1, deadline)
     * is true on the first tick, so the 24.8-day sleep returns immediately.
     */
    __CPROVER_assert(cbmc_current_task.wait.deadline_ticks < 0x80000000U,
                     "fallback respects the half-range tick contract");
    __CPROVER_assert(!kt_timer_tick_reached(1U, cbmc_current_task.wait.deadline_ticks),
                     "long absolute sleep is not reached after one tick");
}

int main(void)
{
    /*
     * 0x80000002 ticks at the 1 kHz tick period is ~24.86 days. The absolute
     * sleep API has no max deadline; this is a valid uint64_t deadline.
     */
    uint64_t deadline = (uint64_t)0x80000002ULL * KT_TIMER_TICK_PERIOD_NS;

    cbmc_cpu.cpu_index = 0U;
    cbmc_cpu.current = &cbmc_current_task;
    cbmc_cpu.idle_task = &cbmc_idle_task;
    cbmc_cpu.rq_lock.lock = 0U;
    kt_list_init(&cbmc_cpu.sleepq);
    kt_list_node_init(&cbmc_current_task.links.sleep);
    cbmc_current_task.id = 1U;
    cbmc_current_task.state = KT_TASK_STATE_RUNNING;
    cbmc_current_task.preempt_count = 0U;
    cbmc_current_task.cpu.affinity = 0U;
    cbmc_idle_task.id = 0U;

    cbmc_time_now_ns_value = 0U;
    cbmc_time_highres_value = false;
    cbmc_timer_oneshot_value = false;
    cbmc_timer_ticks_value = 0U;
    cbmc_schedule_hook = check_programmed_deadline;
    kt_task_sleep_until_ns(deadline);

    return 0;
}
