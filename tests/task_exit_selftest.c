#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/sched_prio.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"

#define LIFE_REUSE_ROUNDS 64U
#define LIFE_DELAY_TICKS  4U

struct life_ctx {
    struct kt_task *controller;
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
    kt_task_exit(42);
}

static void life_delayed_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != life.worker_cpu)
        panic("task-exit: delayed worker ran on cpu %u",
              this_cpu()->cpu_index);
    life.delayed_started = 1U;
    kt_task_sleep_ticks(LIFE_DELAY_TICKS);
    life.delayed_finished = 1U;
    kt_task_exit(7);
}

static void life_reuse_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != life.worker_cpu)
        panic("task-exit: reuse worker ran on cpu %u",
              this_cpu()->cpu_index);
    life.reuse_ran++;
}

static struct kt_task *life_spawn(void (*entry)(void *), void *arg,
                               const char *name)
{
    struct kt_task *task = kt_task_create_on(life.worker_cpu, entry, arg, name);

    if (task == NULL)
        panic("task-exit: task pool exhausted for %s (created=%u reaped=%u)",
              name, life.created, life.reaped);
    kt_sched_enqueue(task);
    life.created++;
    return task;
}

static void life_reap(struct kt_task *task, int expected_status)
{
    int status = -1;
    uint32_t id = task->id;

    if (!kt_task_join(task, &status))
        panic("task-exit: task_join failed for task %u", id);
    if (status != expected_status)
        panic("task-exit: task %u status=%d expected=%d", id, status,
              expected_status);
    if (task->state != KT_TASK_STATE_NEW)
        panic("task-exit: reaped task %u state=%u", id,
              (uint32_t)task->state);
    life.reaped++;
}

static void life_controller_entry(void *arg)
{
    struct kt_task *task;
    uint32_t start_tick;
    uint32_t end_tick;
    int status;

    (void)arg;
    if (this_cpu()->cpu_index != 0U)
        panic("task-exit: controller ran on cpu %u", this_cpu()->cpu_index);
    if (kt_sched_current() != life.controller)
        panic("task-exit: controller pointer mismatch");

    if (kt_task_join(kt_sched_current(), &status))
        panic("task-exit: self join succeeded");
    if (kt_task_join(&kt_task_boot, &status))
        panic("task-exit: idle join succeeded");
    console_write("TEST PASS: task-join-invalid\n");

    /* 任务入口函数返回时，以状态 0 退出。 */
    life.return_ran = 0U;
    task = life_spawn(life_return_entry, (void *)&life.return_ran,
                      "life-return");
    life_reap(task, 0);
    if (life.return_ran != 1U)
        panic("task-exit: returning worker did not run");
    if (kt_task_join(task, &status))
        panic("task-exit: double join succeeded");
    console_write("TEST PASS: task-exit-entry-return\n");

    /* 显式调用 kt_task_exit(status) 会把状态带给 joiner。 */
    life.status_ran = 0U;
    task = life_spawn(life_status_entry, (void *)&life.status_ran,
                      "life-status");
    life_reap(task, 42);
    if (life.status_ran != 1U)
        panic("task-exit: status worker did not run");
    console_write("TEST PASS: task-exit-status\n");

    /*
     * 让 kt_task_join 阻塞，直到目标先睡眠后退出。join 不得在目标完成切出
     * 签收之前返回，且退出状态必须是传给 kt_task_exit() 的那个值。
     */
    life.delayed_started = 0U;
    life.delayed_finished = 0U;
    task = life_spawn(life_delayed_entry, NULL, "life-delayed");
    start_tick = kt_timer_ticks_current();
    life_reap(task, 7);
    end_tick = kt_timer_ticks_current();
    if (life.delayed_started != 1U || life.delayed_finished != 1U)
        panic("task-exit: delayed worker did not finish");
    if (end_tick - start_tick < LIFE_DELAY_TICKS / 2U)
        panic("task-exit: join returned before target exit (%u ticks)",
              end_tick - start_tick);
    console_write("TEST PASS: task-join-blocking\n");

    /*
     * 让目标在 join 之前先退出。仅有 DEAD 还不够：必须等待调度器完成
     * 切出签收，然后才能回收 zombie。
     */
    life.instant_ran = 0U;
    task = life_spawn(life_return_entry, (void *)&life.instant_ran,
                      "life-zombie");
    kt_task_sleep_ticks(4U);
    if (life.instant_ran != 1U || task->state != KT_TASK_STATE_DEAD ||
        task->cpu.on_cpu || task->cpu.switching_out || !task->exit.done)
        panic("task-exit: zombie not fully dead state=%u done=%u on_cpu=%u sw=%u",
              (uint32_t)task->state, task->exit.done ? 1U : 0U,
              task->cpu.on_cpu ? 1U : 0U, task->cpu.switching_out ? 1U : 0U);
    life_reap(task, 0);
    console_write("TEST PASS: task-exit-zombie\n");

    /*
     * 轮数多于静态池的槽位数。每一轮都必须在下一次创建之前回收到上一个
     * 槽位；只要漏掉一次回收，这里就会失败。
     * 这同时也是 SMP 压力路径（worker 在 CPU1，controller 在 CPU0）。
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

KT_NORETURN void selftest_task_exit(void)
{
    struct kt_task *controller;

    if (arch_irq_enabled())
        panic("task-exit selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("task-exit selftest: timer/IF setup is wrong");

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_atomic_load_acquire_u32(&kt_cpus[i].online) ||
            kt_cpus[i].idle_task == NULL)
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
    life.worker_cpu = KT_CONFIG_SMP_CPUS > 1U ? 1U : 0U;

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   life_controller_entry, NULL,
                                   "task-exit-main");
    if (controller == NULL)
        panic("task-exit selftest: task pool exhausted");
    life.controller = controller;
    kt_sched_enqueue(controller);
    kt_sched_schedule();
    cpu_idle_loop();
}
