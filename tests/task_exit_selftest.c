#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "sched_class.h"
#include "sched_prio.h"
#include "task.h"
#include "timer.h"
#include "types.h"

#define LIFE_REUSE_ROUNDS 64U
#define LIFE_DELAY_TICKS  4U

struct life_ctx {
    struct task *controller;
    uint32_t worker_cpu;
    volatile uint32_t return_ran;
    volatile uint32_t status_ran;
    volatile uint32_t delayed_started;
    volatile uint32_t delayed_finished;
    volatile uint32_t instant_ran;
    volatile uint32_t reuse_ran;
    uint32_t created;
    uint32_t reaped;
};

static struct life_ctx life;

static void life_return_entry(void *arg)
{
    volatile uint32_t *ran = arg;

    if (this_cpu()->cpu_index != life.worker_cpu)
        panic("task-exit: return worker ran on cpu %u", this_cpu()->cpu_index);
    if (ran != NULL)
        *ran = 1U;
}

static void life_status_entry(void *arg)
{
    volatile uint32_t *ran = arg;

    if (this_cpu()->cpu_index != life.worker_cpu)
        panic("task-exit: status worker ran on cpu %u", this_cpu()->cpu_index);
    if (ran != NULL)
        *ran = 1U;
    task_exit(42);
}

static void life_delayed_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != life.worker_cpu)
        panic("task-exit: delayed worker ran on cpu %u",
              this_cpu()->cpu_index);
    life.delayed_started = 1U;
    task_sleep_ticks(LIFE_DELAY_TICKS);
    life.delayed_finished = 1U;
    task_exit(7);
}

static void life_reuse_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != life.worker_cpu)
        panic("task-exit: reuse worker ran on cpu %u",
              this_cpu()->cpu_index);
    life.reuse_ran++;
}

static struct task *life_spawn(void (*entry)(void *), void *arg,
                               const char *name)
{
    struct task *task = task_create_on(life.worker_cpu, entry, arg, name);

    if (task == NULL)
        panic("task-exit: task pool exhausted for %s (created=%u reaped=%u)",
              name, life.created, life.reaped);
    sched_enqueue(task);
    life.created++;
    return task;
}

static void life_reap(struct task *task, int expected_status)
{
    int status = -1;
    uint32_t id = task->id;

    if (!task_join(task, &status))
        panic("task-exit: task_join failed for task %u", id);
    if (status != expected_status)
        panic("task-exit: task %u status=%d expected=%d", id, status,
              expected_status);
    if (task->state != TASK_STATE_NEW)
        panic("task-exit: reaped task %u state=%u", id,
              (uint32_t)task->state);
    life.reaped++;
}

static void life_controller_entry(void *arg)
{
    struct task *task;
    uint32_t start_tick;
    uint32_t end_tick;
    int status;

    (void)arg;
    if (this_cpu()->cpu_index != 0U)
        panic("task-exit: controller ran on cpu %u", this_cpu()->cpu_index);
    if (sched_current() != life.controller)
        panic("task-exit: controller pointer mismatch");

    if (task_join(sched_current(), &status))
        panic("task-exit: self join succeeded");
    if (task_join(&task_boot, &status))
        panic("task-exit: idle join succeeded");
    console_write("TEST PASS: task-join-invalid\n");

    /* A task entry that returns exits with status 0. */
    life.return_ran = 0U;
    task = life_spawn(life_return_entry, (void *)&life.return_ran,
                      "life-return");
    life_reap(task, 0);
    if (life.return_ran != 1U)
        panic("task-exit: returning worker did not run");
    if (task_join(task, &status))
        panic("task-exit: double join succeeded");
    console_write("TEST PASS: task-exit-entry-return\n");

    /* An explicit task_exit(status) carries the status to the joiner. */
    life.status_ran = 0U;
    task = life_spawn(life_status_entry, (void *)&life.status_ran,
                      "life-status");
    life_reap(task, 42);
    if (life.status_ran != 1U)
        panic("task-exit: status worker did not run");
    console_write("TEST PASS: task-exit-status\n");

    /*
     * Block in task_join while the target sleeps and then exits.  The join
     * must not return before the target's switch-out sign-off, and the exit
     * status must be the one passed to task_exit().
     */
    life.delayed_started = 0U;
    life.delayed_finished = 0U;
    task = life_spawn(life_delayed_entry, NULL, "life-delayed");
    start_tick = atomic_load_acquire_u32(&this_cpu()->timer_ticks);
    life_reap(task, 7);
    end_tick = atomic_load_acquire_u32(&this_cpu()->timer_ticks);
    if (life.delayed_started != 1U || life.delayed_finished != 1U)
        panic("task-exit: delayed worker did not finish");
    if (end_tick - start_tick < LIFE_DELAY_TICKS / 2U)
        panic("task-exit: join returned before target exit (%u ticks)",
              end_tick - start_tick);
    console_write("TEST PASS: task-join-blocking\n");

    /*
     * Let a target die before joining.  DEAD alone is not enough: wait for
     * the scheduler's switch-out sign-off, then reap the zombie.
     */
    life.instant_ran = 0U;
    task = life_spawn(life_return_entry, (void *)&life.instant_ran,
                      "life-zombie");
    task_sleep_ticks(4U);
    if (life.instant_ran != 1U || task->state != TASK_STATE_DEAD ||
        task->cpu.on_cpu || task->cpu.switching_out || !task->exit.done)
        panic("task-exit: zombie not fully dead state=%u done=%u on_cpu=%u sw=%u",
              (uint32_t)task->state, task->exit.done ? 1U : 0U,
              task->cpu.on_cpu ? 1U : 0U, task->cpu.switching_out ? 1U : 0U);
    life_reap(task, 0);
    console_write("TEST PASS: task-exit-zombie\n");

    /*
     * More rounds than the static pool has slots.  Every round must reclaim
     * the previous slot before the next create; a missed reap fails here.
     * This is also the SMP stress path (worker on CPU1, controller on CPU0).
     */
    for (uint32_t i = 0U; i < LIFE_REUSE_ROUNDS; i++) {
        task = life_spawn(life_reuse_entry, NULL, "life-reuse");
        life_reap(task, 0);
    }
    if (life.reuse_ran != LIFE_REUSE_ROUNDS)
        panic("task-exit: reuse workers ran %u/%u", life.reuse_ran,
              LIFE_REUSE_ROUNDS);
    console_write("TEST PASS: task-exit-pool-reuse\n");

    if (life.created != life.reaped)
        panic("task-exit: created=%u reaped=%u", life.created, life.reaped);
    console_printf("task-exit: worker_cpu=%u created=%u reaped=%u reuse=%u\n",
                   life.worker_cpu, life.created, life.reaped, life.reuse_ran);
    console_write("TEST PASS: task-exit\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_task_exit(void)
{
    struct task *controller;

    if (arch_irq_enabled())
        panic("task-exit selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("task-exit selftest: timer/IF setup is wrong");

    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        if (!atomic_load_acquire_u32(&cpus[i].online) ||
            cpus[i].idle_task == NULL)
            panic("task-exit selftest: cpu %u scheduler is not ready", i);
    }

    life.controller = NULL;
    life.return_ran = 0U;
    life.status_ran = 0U;
    life.delayed_started = 0U;
    life.delayed_finished = 0U;
    life.instant_ran = 0U;
    life.reuse_ran = 0U;
    life.created = 0U;
    life.reaped = 0U;
    life.worker_cpu = CONFIG_SMP_CPUS > 1U ? 1U : 0U;

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, SCHED_RT_PRIO_MAX,
                                   life_controller_entry, NULL,
                                   "task-exit-main");
    if (controller == NULL)
        panic("task-exit selftest: task pool exhausted");
    life.controller = controller;
    sched_enqueue(controller);
    sched_schedule();
    cpu_idle_loop();
}
