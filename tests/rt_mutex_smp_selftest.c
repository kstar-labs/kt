#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "rt_mutex.h"
#include "sched.h"
#include "sched_class.h"
#include "sched_prio.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "waitqueue.h"
#include "types.h"

#define RTMS_L_CPU            1U
#define RTMS_H_CPU            2U
#define RTMS_H_PRIO           80U
#define RTMS_MED_PRIO         40U
#define RTMS_TIMEOUT_TICKS    200U

struct rt_mutex_smp_ctx {
    wait_queue_t l_ready_wq;
    wait_queue_t h_done_wq;
    wait_queue_t gate_wq;
    wait_queue_t park_wq;

    rt_mutex_t mutex;

    struct task *controller;
    struct task *l;
    struct task *h;
    struct task *med;

    volatile uint32_t l_ready;
    volatile uint32_t h_done;
    volatile uint32_t gate_open;

    uint32_t h_attempted;
    uint32_t medium_started;

    volatile uint64_t medium_loops;
    volatile uint32_t l_pi;
    volatile uint32_t l_effective;
    volatile uint32_t l_class_rt;
    volatile uint32_t l_policy;
    volatile uint32_t l_cpu;
    volatile uint32_t l_medium_loops;
    volatile uint32_t h_acquired;
    volatile uint32_t h_cpu;
    volatile uint32_t l_base_cpu;
};

static struct rt_mutex_smp_ctx rtms_ctx;

static bool rtms_flag_ready(void *arg)
{
    volatile uint32_t *flag = arg;

    return *flag != 0U;
}

static void rtms_set_flag(void *arg)
{
    volatile uint32_t *flag = arg;

    *flag = 1U;
}

static bool rtms_gate_ready(void *arg)
{
    volatile uint32_t *flag = arg;

    return *flag != 0U;
}

static void rtms_open_gate(void *arg)
{
    volatile uint32_t *flag = arg;

    *flag = 1U;
}

static bool rtms_never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void rtms_park(void)
{
    if (wait_queue_wait(&rtms_ctx.park_wq, rtms_never_ready, NULL, 0U))
        panic("rt-mutex-smp: parked condition became true");
    panic("rt-mutex-smp: parked task returned");
}

static void rtms_wait(wait_queue_t *wq, volatile uint32_t *flag,
                      const char *what)
{
    if (!wait_queue_wait(wq, rtms_flag_ready, (void *)flag,
                         RTMS_TIMEOUT_TICKS))
        panic("rt-mutex-smp: timeout waiting for %s", what);
}

static uint32_t rtms_get_pi(struct task *task)
{
    struct cpu *cpu = &cpus[task->cpu.affinity];
    uint64_t flags = arch_irq_save();
    uint32_t pi;

    spin_lock(&cpu->rq_lock);
    pi = task->pi.priority;
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
    return pi;
}

static bool rtms_task_is_blocked(struct task *task)
{
    struct cpu *cpu = &cpus[task->cpu.affinity];
    uint64_t flags = arch_irq_save();
    bool blocked;

    spin_lock(&cpu->rq_lock);
    blocked = task->state == TASK_STATE_BLOCKED;
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void rtms_wait_pi(struct task *task, uint32_t prio)
{
    uint32_t start = atomic_load_acquire_u32(&this_cpu()->timer_ticks);

    while (rtms_get_pi(task) != prio) {
        if (atomic_load_acquire_u32(&this_cpu()->timer_ticks) - start >
            RTMS_TIMEOUT_TICKS)
            panic("rt-mutex-smp: owner never inherited prio %u", prio);
        arch_cpu_relax();
    }
}

static void rtms_wait_blocked(struct task *task)
{
    uint32_t start = atomic_load_acquire_u32(&this_cpu()->timer_ticks);

    while (!rtms_task_is_blocked(task)) {
        if (atomic_load_acquire_u32(&this_cpu()->timer_ticks) - start >
            RTMS_TIMEOUT_TICKS)
            panic("rt-mutex-smp: task %u never blocked", task->id);
        arch_cpu_relax();
    }
}

static void rtms_wait_medium_started(void)
{
    uint32_t start = atomic_load_acquire_u32(&this_cpu()->timer_ticks);

    while (atomic_load_acquire_u32(&rtms_ctx.medium_started) == 0U) {
        if (atomic_load_acquire_u32(&this_cpu()->timer_ticks) - start >
            RTMS_TIMEOUT_TICKS)
            panic("rt-mutex-smp: medium never started");
        arch_cpu_relax();
    }
}

static void rtms_l_entry(void *arg)
{
    struct task *cur = sched_current();
    (void)arg;

    if (this_cpu()->cpu_index != RTMS_L_CPU)
        panic("rt-mutex-smp: L on wrong cpu");
    rt_mutex_lock(&rtms_ctx.mutex);
    wait_queue_signal_one(&rtms_ctx.l_ready_wq, rtms_set_flag,
                          (void *)&rtms_ctx.l_ready);

    if (!wait_queue_wait(&rtms_ctx.gate_wq, rtms_gate_ready,
                         (void *)&rtms_ctx.gate_open, 0U))
        panic("rt-mutex-smp: L gate wait returned false");

    rtms_ctx.l_pi = cur->pi.priority;
    rtms_ctx.l_effective = task_effective_rt_prio(cur);
    rtms_ctx.l_class_rt = cur->sched.class == &sched_class_rt;
    rtms_ctx.l_policy = cur->sched.policy;
    rtms_ctx.l_cpu = this_cpu()->cpu_index;
    rtms_ctx.l_medium_loops = rtms_ctx.medium_loops;
    rt_mutex_unlock(&rtms_ctx.mutex);
    rtms_park();
}

static void rtms_h_entry(void *arg)
{
    (void)arg;

    if (this_cpu()->cpu_index != RTMS_H_CPU)
        panic("rt-mutex-smp: H on wrong cpu");
    atomic_store_release_u32(&rtms_ctx.h_attempted, 1U);
    rt_mutex_lock(&rtms_ctx.mutex);
    rtms_ctx.h_acquired = 1U;
    rtms_ctx.h_cpu = this_cpu()->cpu_index;
    wait_queue_signal_one(&rtms_ctx.h_done_wq, rtms_set_flag,
                          (void *)&rtms_ctx.h_done);
    rtms_park();
}

static void rtms_med_entry(void *arg)
{
    (void)arg;

    if (this_cpu()->cpu_index != RTMS_L_CPU)
        panic("rt-mutex-smp: medium on wrong cpu");
    atomic_store_release_u32(&rtms_ctx.medium_started, 1U);
    for (;;)
        rtms_ctx.medium_loops++;
}

static void rtms_controller_entry(void *arg)
{
    struct rt_mutex_smp_ctx *ctx = &rtms_ctx;
    struct task *controller = sched_current();

    (void)arg;
    if (this_cpu()->cpu_index != 0U || controller != ctx->controller)
        panic("rt-mutex-smp: controller on wrong cpu/task");

    wait_queue_init(&ctx->l_ready_wq);
    wait_queue_init(&ctx->h_done_wq);
    wait_queue_init(&ctx->gate_wq);
    wait_queue_init(&ctx->park_wq);
    rt_mutex_init(&ctx->mutex);

    ctx->l = task_create_on(RTMS_L_CPU, rtms_l_entry, NULL, "rtms-l");
    ctx->h = task_create_rt_on(RTMS_H_CPU, TASK_SCHED_FIFO, RTMS_H_PRIO,
                               rtms_h_entry, NULL, "rtms-h");
    ctx->med = task_create_rt_on(RTMS_L_CPU, TASK_SCHED_FIFO,
                                 RTMS_MED_PRIO, rtms_med_entry, NULL,
                                 "rtms-med");
    if (ctx->l == NULL || ctx->h == NULL || ctx->med == NULL)
        panic("rt-mutex-smp: task pool exhausted");

    /* L locks the mutex on CPU1 and then sleeps on the gate while holding it. */
    sched_enqueue(ctx->l);
    rtms_wait(&ctx->l_ready_wq, &ctx->l_ready, "L lock");
    if (ctx->mutex.owner != ctx->l)
        panic("rt-mutex-smp: L does not own mutex");

    /* H on CPU2 blocks on the mutex and must raise L, which is blocked. */
    sched_enqueue(ctx->h);
    {
        uint32_t start = atomic_load_acquire_u32(&this_cpu()->timer_ticks);

        while (atomic_load_acquire_u32(&ctx->h_attempted) == 0U) {
            if (atomic_load_acquire_u32(&this_cpu()->timer_ticks) - start >
                RTMS_TIMEOUT_TICKS)
                panic("rt-mutex-smp: H never attempted the mutex");
            arch_cpu_relax();
        }
    }
    rtms_wait_pi(ctx->l, RTMS_H_PRIO);
    rtms_wait_blocked(ctx->l);

    /* A lower RT hog on CPU1 must not prevent the inherited owner from running. */
    sched_enqueue(ctx->med);
    rtms_wait_medium_started();

    wait_queue_signal_one(&ctx->gate_wq, rtms_open_gate,
                          (void *)&ctx->gate_open);
    rtms_wait(&ctx->h_done_wq, &ctx->h_done, "H acquire");

    if (ctx->h_acquired == 0U || ctx->h_cpu != RTMS_H_CPU)
        panic("rt-mutex-smp: H did not acquire on cpu2");
    if (ctx->l_cpu != RTMS_L_CPU ||
        ctx->l_pi != RTMS_H_PRIO ||
        ctx->l_effective != RTMS_H_PRIO ||
        ctx->l_class_rt == 0U ||
        ctx->l_policy != TASK_SCHED_NORMAL)
        panic("rt-mutex-smp: L inheritance wrong cpu=%u pi=%u eff=%u "
              "rt=%u policy=%u", ctx->l_cpu, ctx->l_pi, ctx->l_effective,
              ctx->l_class_rt, ctx->l_policy);
    if (ctx->l_medium_loops == 0U)
        panic("rt-mutex-smp: medium did not run while L was blocked");
    if (ctx->l->pi.priority != 0U ||
        ctx->l->sched.class != &sched_class_fair)
        panic("rt-mutex-smp: L did not return to fair after unlock");
    if (ctx->mutex.owner != ctx->h)
        panic("rt-mutex-smp: H is not the final owner");

    console_printf("rt-mutex-smp: l_cpu=%u h_cpu=%u l_pi=%u "
                   "medium_loops=%llu\n",
                   ctx->l_cpu, ctx->h_cpu, ctx->l_pi,
                   (unsigned long long)ctx->medium_loops);
    console_write("TEST PASS: rt-mutex-smp-pi\n");
    console_write("TEST PASS: rt-mutex-smp\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_rt_mutex_smp(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS < 3U)
        panic("rt-mutex-smp selftest requires SMP>=3");
    if (arch_irq_enabled())
        panic("rt-mutex-smp selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();

    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        if (!atomic_load_acquire_u32(&cpus[i].online) ||
            cpus[i].idle_task == NULL)
            panic("rt-mutex-smp: cpu %u scheduler not ready", i);
    }

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, SCHED_RT_PRIO_MAX,
                                   rtms_controller_entry, NULL,
                                   "rt-mutex-smp-main");
    if (controller == NULL)
        panic("rt-mutex-smp: task pool exhausted");
    rtms_ctx.controller = controller;
    sched_enqueue(controller);
    sched_schedule();
    cpu_idle_loop();
}
