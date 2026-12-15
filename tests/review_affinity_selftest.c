#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "hrtimer.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "rt_mutex.h"
#include "sched.h"
#include "sched_prio.h"
#include "spinlock.h"
#include "task.h"
#include "time.h"
#include "timer.h"
#include "types.h"
#include "waitqueue.h"

/*
 * 补充审查覆盖：亲和性/PI 保护约定。
 *
 * task_set_affinity() 必须拒绝基础 RT 任务、因 PI 提升而成为有效 RT 的锁
 * 持有者、因 rt_mutex 阻塞的任务、已启动高精度睡眠的任务、idle 任务，
 * 以及 NEW/DEAD 任务。这些静态用例覆盖锁序与状态镜像校验，用于防范
 * 并发的 PI 变更。
 */
#define RA_WORKER_CPU 1U
#define RA_TIMEOUT_TICKS 500U
#define RA_HRTIMER_NS 50000000ULL

struct review_affinity_ctx {
    struct task *controller;
    rt_mutex_t held_mutex;
    rt_mutex_t owner_mutex;
    wait_queue_t gate;
    uint32_t gate_ready;
    uint32_t owner_owns;
};

static struct review_affinity_ctx ra;

static bool ra_gate_condition(void *arg)
{
    struct review_affinity_ctx *ctx = arg;

    return atomic_load_acquire_u32(&ctx->gate_ready) != 0U;
}

static bool ra_wait_flag(uint32_t *flag, uint32_t timeout_ticks)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);

    for (;;) {
        uint32_t now;

        if (atomic_load_acquire_u32(flag) != 0U)
            return true;
        now = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);
        if (timer_tick_reached(now, start + timeout_ticks))
            return false;
        task_sleep_ticks(1U);
    }
}

static bool ra_wait_off_cpu(struct task *task, enum task_state state,
                            bool wait_for_switch_done)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool match;
        uint32_t now;

        spin_lock(&cpus[RA_WORKER_CPU].rq_lock);
        match = task->state == state && !task->cpu.on_cpu;
        if (wait_for_switch_done)
            match = match && !task->cpu.switching_out;
        spin_unlock(&cpus[RA_WORKER_CPU].rq_lock);
        arch_irq_restore(flags);

        if (match)
            return true;
        now = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);
        if (timer_tick_reached(now, start + RA_TIMEOUT_TICKS))
            return false;
        task_sleep_ticks(1U);
    }
}

static bool ra_wait_pi_priority(struct task *task, uint8_t priority)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool match;
        uint32_t now;

        spin_lock(&cpus[RA_WORKER_CPU].rq_lock);
        match = task->pi.priority >= priority;
        spin_unlock(&cpus[RA_WORKER_CPU].rq_lock);
        arch_irq_restore(flags);

        if (match)
            return true;
        now = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);
        if (timer_tick_reached(now, start + RA_TIMEOUT_TICKS))
            return false;
        task_sleep_ticks(1U);
    }
}

static bool ra_wait_rtmutex_waiter(struct task *task)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool match;
        uint32_t now;

        spin_lock(&cpus[RA_WORKER_CPU].rq_lock);
        match = task->state == TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
                task->pi.blocked_on != NULL;
        spin_unlock(&cpus[RA_WORKER_CPU].rq_lock);
        arch_irq_restore(flags);

        if (match)
            return true;
        now = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);
        if (timer_tick_reached(now, start + RA_TIMEOUT_TICKS))
            return false;
        task_sleep_ticks(1U);
    }
}

static bool ra_wait_hrtimer_sleeper(struct task *task)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool match;
        uint32_t now;

        spin_lock(&cpus[RA_WORKER_CPU].rq_lock);
        match = task->state == TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
                task->timing.hrtimer_deadline_ns != 0U;
        spin_unlock(&cpus[RA_WORKER_CPU].rq_lock);
        arch_irq_restore(flags);

        if (match)
            return true;
        now = atomic_load_acquire_u32(&cpus[RA_WORKER_CPU].timer_ticks);
        if (timer_tick_reached(now, start + RA_TIMEOUT_TICKS))
            return false;
        task_sleep_ticks(1U);
    }
}

static void ra_require_rejected(struct task *task, const char *what)
{
    if (task_set_affinity(task, 0U))
        panic("%s: migration to cpu0 was accepted", what);
    if (task_set_affinity(task, CPU_AFFINITY_ANY))
        panic("%s: unpin was accepted", what);
}

static void ra_join_ok(struct task *task, const char *what)
{
    int status = -1;

    if (!task_join(task, &status))
        panic("%s: join failed", what);
    if (status != 0)
        panic("%s: join status=%d", what, status);
}

static void ra_simple_exit_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != RA_WORKER_CPU)
        panic("review-affinity: simple worker ran on cpu %u",
              this_cpu()->cpu_index);
    task_exit(0);
}

static void ra_any_cpu_exit_entry(void *arg)
{
    (void)arg;
    task_exit(0);
}

static void ra_pre_enqueue_group(struct review_affinity_ctx *ctx)
{
    struct task *task;

    (void)ctx;
    task = task_create_on(RA_WORKER_CPU, ra_any_cpu_exit_entry, NULL,
                          "ra-pre-pin");
    if (task == NULL)
        panic("review-affinity: pre-enqueue pin allocation failed");
    if (task->state != TASK_STATE_READY || task->sched.on_rq ||
        !task->cpu.pinned || task->cpu.affinity != RA_WORKER_CPU)
        panic("review-affinity: pre-enqueue pin state wrong");
    if (!task_set_affinity(task, 0U))
        panic("review-affinity: pre-enqueue pin migration failed");
    if (task->cpu.affinity != 0U || !task->cpu.pinned ||
        task->sched.on_rq)
        panic("review-affinity: pre-enqueue pin update wrong");
    sched_enqueue(task);
    ra_join_ok(task, "pre-enqueue pin");

    task = task_create_on(RA_WORKER_CPU, ra_any_cpu_exit_entry, NULL,
                          "ra-pre-unpin");
    if (task == NULL)
        panic("review-affinity: pre-enqueue unpin allocation failed");
    if (!task_set_affinity(task, CPU_AFFINITY_ANY))
        panic("review-affinity: pre-enqueue unpin failed");
    if (task->cpu.pinned || task->cpu.affinity != RA_WORKER_CPU ||
        task->sched.on_rq)
        panic("review-affinity: pre-enqueue unpin state wrong");
    sched_enqueue(task);
    ra_join_ok(task, "pre-enqueue unpin");
    console_write("TEST PASS: review-affinity-pre-enqueue\n");
}

static void ra_rtmutex_waiter_entry(void *arg)
{
    struct review_affinity_ctx *ctx = arg;

    if (this_cpu()->cpu_index != RA_WORKER_CPU)
        panic("review-affinity: rt_mutex waiter ran on cpu %u",
              this_cpu()->cpu_index);
    rt_mutex_lock(&ctx->held_mutex);
    if (!rt_mutex_unlock(&ctx->held_mutex))
        panic("review-affinity: rt_mutex waiter failed to unlock");
    task_exit(0);
}

static void ra_owner_entry(void *arg)
{
    struct review_affinity_ctx *ctx = arg;

    if (this_cpu()->cpu_index != RA_WORKER_CPU)
        panic("review-affinity: PI owner ran on cpu %u",
              this_cpu()->cpu_index);
    rt_mutex_lock(&ctx->owner_mutex);
    atomic_store_release_u32(&ctx->owner_owns, 1U);
    if (!wait_queue_wait(&ctx->gate, ra_gate_condition, ctx, 0U))
        panic("review-affinity: PI owner gate returned false");
    if (!rt_mutex_unlock(&ctx->owner_mutex))
        panic("review-affinity: PI owner failed to unlock");
    task_exit(0);
}

static void ra_pi_waiter_entry(void *arg)
{
    struct review_affinity_ctx *ctx = arg;

    if (this_cpu()->cpu_index != RA_WORKER_CPU)
        panic("review-affinity: PI waiter ran on cpu %u",
              this_cpu()->cpu_index);
    rt_mutex_lock(&ctx->owner_mutex);
    if (!rt_mutex_unlock(&ctx->owner_mutex))
        panic("review-affinity: PI waiter failed to unlock");
    task_exit(0);
}

static void ra_hrtimer_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != RA_WORKER_CPU)
        panic("review-affinity: hrtimer worker ran on cpu %u",
              this_cpu()->cpu_index);
    task_sleep_until_ns(time_now_ns() + RA_HRTIMER_NS);
    task_exit(0);
}

static void ra_controller_entry(void *arg)
{
    struct review_affinity_ctx *ctx = arg;
    struct task *task;
    struct task *waiter;

    if (this_cpu()->cpu_index != 0U)
        panic("review-affinity: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (sched_current() != ctx->controller)
        panic("review-affinity: controller pointer mismatch");

    wait_queue_init(&ctx->gate);
    rt_mutex_init(&ctx->held_mutex);
    rt_mutex_init(&ctx->owner_mutex);
    atomic_store_release_u32(&ctx->gate_ready, 0U);
    atomic_store_release_u32(&ctx->owner_owns, 0U);

    /* idle 任务永远不能作为亲和性调整的目标。 */
    ra_require_rejected(&task_boot, "idle");
    if (task_set_weight(&task_boot, 2048U))
        panic("idle: weight was accepted");
    console_write("TEST PASS: review-affinity-idle-reject\n");

    /* 基础 RT 任务无论当前处于何种状态都保持 pinned。 */
    task = task_create_rt_on(RA_WORKER_CPU, TASK_SCHED_FIFO, 50U,
                             ra_simple_exit_entry, ctx, "ra-rt");
    if (task == NULL)
        panic("review-affinity: task pool exhausted");
    ra_require_rejected(task, "base RT");
    if (task_set_weight(task, 2048U))
        panic("base RT: weight was accepted");
    sched_enqueue(task);
    ra_join_ok(task, "base RT");
    console_write("TEST PASS: review-affinity-rt-reject\n");

    /* 因 rt_mutex 而阻塞的 fair 任务同样不可迁移。 */
    rt_mutex_lock(&ctx->held_mutex);
    task = task_create_on(RA_WORKER_CPU, ra_rtmutex_waiter_entry, ctx,
                          "ra-rtmutex-waiter");
    if (task == NULL)
        panic("review-affinity: task pool exhausted");
    sched_enqueue(task);
    if (!ra_wait_rtmutex_waiter(task))
        panic("review-affinity: rt_mutex waiter never blocked");
    if (!rt_mutex_task_is_waiting(task))
        panic("review-affinity: waiter predicate returned false");
    ra_require_rejected(task, "rt_mutex waiter");
    if (!rt_mutex_unlock(&ctx->held_mutex))
        panic("review-affinity: controller unlock failed");
    if (rt_mutex_task_is_waiting(task))
        panic("review-affinity: waiter state survived ownership transfer");
    ra_join_ok(task, "rt_mutex waiter");
    console_write("TEST PASS: review-affinity-rtmutex-waiter-reject\n");

    /*
     * 当 RT 等待者阻塞在某个 fair 持有者的 rt_mutex 上时，如果该持有者
     * 正阻塞在普通等待队列上，它就会被提升为有效 RT。即使持有者自身并不是
     * rt_mutex 的等待者，也必须拒绝亲和性变更。
     */
    task = task_create_on(RA_WORKER_CPU, ra_owner_entry, ctx, "ra-pi-owner");
    if (task == NULL)
        panic("review-affinity: task pool exhausted");
    sched_enqueue(task);
    if (!ra_wait_flag(&ctx->owner_owns, RA_TIMEOUT_TICKS))
        panic("review-affinity: PI owner never acquired its mutex");
    if (!ra_wait_off_cpu(task, TASK_STATE_BLOCKED, false))
        panic("review-affinity: PI owner never blocked on gate");
    waiter = task_create_rt_on(RA_WORKER_CPU, TASK_SCHED_FIFO, 80U,
                               ra_pi_waiter_entry, ctx, "ra-pi-waiter");
    if (waiter == NULL)
        panic("review-affinity: task pool exhausted");
    sched_enqueue(waiter);
    if (!ra_wait_pi_priority(task, 80U))
        panic("review-affinity: PI owner was not boosted to 80");
    if (rt_mutex_task_is_waiting(task))
        panic("review-affinity: PI owner is unexpectedly an rt_mutex waiter");
    ra_require_rejected(task, "PI owner");
    atomic_store_release_u32(&ctx->gate_ready, 1U);
    wait_queue_signal_all(&ctx->gate, NULL, NULL);
    ra_join_ok(task, "PI owner");
    ra_join_ok(waiter, "PI waiter");
    console_write("TEST PASS: review-affinity-pi-owner-reject\n");

    /* 已启动高精度睡眠的任务在其 deadline 生效期间不可迁移。 */
    task = task_create_on(RA_WORKER_CPU, ra_hrtimer_entry, ctx,
                          "ra-hrtimer");
    if (task == NULL)
        panic("review-affinity: task pool exhausted");
    sched_enqueue(task);
    if (!ra_wait_hrtimer_sleeper(task))
        panic("review-affinity: hrtimer worker never blocked");
    if (task_set_affinity(task, 0U))
        panic("review-affinity: hrtimer sleeper migration was accepted");
    ra_join_ok(task, "hrtimer");
    console_write("TEST PASS: review-affinity-hrtimer-reject\n");

    /* DEAD 任务以及已回收后处于 NEW 的槽位，都会拒绝亲和性和权重变更。 */
    task = task_create_on(RA_WORKER_CPU, ra_simple_exit_entry, ctx,
                          "ra-dead");
    if (task == NULL)
        panic("review-affinity: task pool exhausted");
    sched_enqueue(task);
    if (!ra_wait_off_cpu(task, TASK_STATE_DEAD, true))
        panic("review-affinity: worker did not become an off-CPU zombie");
    ra_require_rejected(task, "DEAD");
    if (task_set_weight(task, 2048U))
        panic("DEAD: weight was accepted");
    console_write("TEST PASS: review-affinity-dead-reject\n");

    ra_join_ok(task, "dead");
    ra_require_rejected(task, "NEW");
    if (task_set_weight(task, 2048U))
        panic("NEW: weight was accepted");
    console_write("TEST PASS: review-affinity-new-reject\n");

    ra_pre_enqueue_group(ctx);
    console_write("TEST PASS: review-affinity\n");

    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_review_affinity(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS < 2U)
        panic("review-affinity selftest requires SMP>=2");
    if (arch_irq_enabled())
        panic("review-affinity selftest requires a quiescent setup");
    if (cpus[RA_WORKER_CPU].idle_task == NULL ||
        !cpus[RA_WORKER_CPU].online)
        panic("review-affinity: cpu 1 scheduler is not ready");
    task_init_boot();
    sched_init(&task_boot);
    timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-affinity: timer/IF setup is wrong");
    if (!hrtimer_available() || !timer_oneshot_enabled())
        panic("review-affinity selftest requires the TSC-deadline timer");

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, 99U,
                                   ra_controller_entry, &ra,
                                   "ra-controller");
    if (controller == NULL)
        panic("review-affinity: task pool exhausted");
    ra.controller = controller;
    sched_enqueue(controller);

    sched_schedule();
    cpu_idle_loop();
}
