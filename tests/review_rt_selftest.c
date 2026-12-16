#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "kt/rt_mutex.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/sched_prio.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"
#include "kt/waitqueue.h"

/*
 * 补充审查覆盖：阶段 8 的测试未涉及的 rt_mutex 细节：
 *   - 其他任务持有互斥体时，trylock 失败；
 *   - 互斥体按有效优先级顺序移交给等待者，每个新持有者都会从仍然排队的
 *     等待者那里继承优先级；
 *   - 一个被提升到高于基础优先级的 RR 持有者，在提升期间按 FIFO 方式运行，
 *     保留自己的 RR 时间片，并在提升结束后恢复为 RR。
 */
#define RX_MULTI_HIGH_PRIO 80U
#define RX_MULTI_MID_PRIO  60U
#define RX_MULTI_LOW_PRIO  40U
#define RX_RR_OWNER_PRIO   50U
#define RX_RR_MEDIUM_PRIO  60U
#define RX_RR_HIGH_PRIO    80U
#define RX_RR_BOOST_TICKS  20U
#define RX_RR_MEDIUM_TICKS 30U
#define RX_WAIT_TICKS      1000U

struct rx_ctx;

struct rx_gate {
    kt_wait_queue_t wq;
    uint32_t open;
};

struct rx_arg {
    struct rx_ctx *ctx;
    uint32_t index;
};

struct rx_ctx {
    struct kt_task *controller;

    kt_rt_mutex_t multi_m;
    struct rx_gate owner_gate;
    struct kt_task *owner;
    struct kt_task *waiters[3];
    struct rx_arg waiter_args[3];
    uint32_t owner_owns;
    uint32_t acq_seq;
    uint32_t acq_order[3];
    uint32_t acq_pi[3];
    uint32_t owner_pi_before_unlock;
    uint32_t owner_pi_after_unlock;
    uint32_t owner_class_fair_after;

    kt_rt_mutex_t rr_m;
    struct rx_gate rr_gate;
    struct kt_task *rr_owner;
    struct kt_task *rr_high;
    struct kt_task *rr_medium;
    uint32_t rr_owner_owns;
    uint32_t rr_high_acquired;
    uint32_t rr_owner_pi;
    uint32_t rr_owner_policy;
    uint32_t rr_owner_base;
    uint32_t rr_owner_eff_fifo;
    uint32_t rr_slice_before;
    uint32_t rr_slice_after;
    volatile uint64_t rr_medium_loops;
    uint64_t rr_medium_before;
    uint64_t rr_medium_after;
    uint32_t rr_pi_after_unlock;
    uint32_t rr_policy_after_unlock;
    uint32_t rr_base_after_unlock;

    kt_rt_mutex_t ready_m;
    struct kt_task *ready_owner;
    struct kt_task *ready_waiter;
    uint32_t ready_owner_owns;
    uint32_t ready_go;
    uint32_t ready_waiter_acquired;
};

static struct rx_ctx rx;

static bool rx_gate_ready(void *arg)
{
    struct rx_gate *gate = arg;

    return gate->open != 0U;
}

static void rx_gate_open(void *arg)
{
    struct rx_gate *gate = arg;

    gate->open = 1U;
}

static void rx_gate_init(struct rx_gate *gate)
{
    kt_wait_queue_init(&gate->wq);
    gate->open = 0U;
}

static bool rx_wait_flag(uint32_t *flag, uint32_t timeout_ticks)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint32_t now;

        if (kt_atomic_load_acquire_u32(flag) != 0U)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + timeout_ticks))
            return false;
        kt_task_sleep_ticks(1U);
    }
}

static bool rx_wait_blocked_on(struct kt_task *task, kt_rt_mutex_t *mutex)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool blocked;
        uint32_t now;

        kt_spin_lock(&kt_cpus[0].rq_lock);
        blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
                  task->pi.blocked_on == mutex;
        kt_spin_unlock(&kt_cpus[0].rq_lock);
        arch_irq_restore(flags);

        if (blocked)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + RX_WAIT_TICKS))
            return false;
        kt_task_sleep_ticks(1U);
    }
}

static bool rx_wait_blocked(struct kt_task *task)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool blocked;
        uint32_t now;

        kt_spin_lock(&kt_cpus[0].rq_lock);
        blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu;
        kt_spin_unlock(&kt_cpus[0].rq_lock);
        arch_irq_restore(flags);

        if (blocked)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + RX_WAIT_TICKS))
            return false;
        kt_task_sleep_ticks(1U);
    }
}

static void rx_join_ok(struct kt_task *task, int expected, const char *what)
{
    int status = -1;

    if (!kt_task_join(task, &status) || status != expected)
        panic("review-rt: %s join failed status=%d expected=%d", what,
              status, expected);
}

static void rx_owner_entry(void *arg)
{
    struct rx_ctx *ctx = arg;
    struct kt_task *cur;

    if (this_cpu()->cpu_index != 0U)
        panic("review-rt: multi owner ran on cpu %u",
              this_cpu()->cpu_index);
    kt_rt_mutex_lock(&ctx->multi_m);
    kt_atomic_store_release_u32(&ctx->owner_owns, 1U);
    if (!kt_wait_queue_wait(&ctx->owner_gate.wq, rx_gate_ready,
                         &ctx->owner_gate, 0U))
        panic("review-rt: owner gate returned false");
    cur = kt_sched_current();
    ctx->owner_pi_before_unlock = cur->pi.priority;
    if (!kt_rt_mutex_unlock(&ctx->multi_m))
        panic("review-rt: owner unlock failed");
    ctx->owner_pi_after_unlock = cur->pi.priority;
    ctx->owner_class_fair_after =
        cur->sched.class == &kt_sched_class_fair ? 1U : 0U;
    kt_task_exit(0);
}

static void rx_waiter_entry(void *arg)
{
    struct rx_arg *wa = arg;
    struct rx_ctx *ctx = wa->ctx;
    struct kt_task *cur = kt_sched_current();
    uint32_t seq;

    if (this_cpu()->cpu_index != 0U)
        panic("review-rt: waiter ran on cpu %u", this_cpu()->cpu_index);
    kt_rt_mutex_lock(&ctx->multi_m);
    seq = kt_atomic_fetch_add_u32(&ctx->acq_seq, 1U);
    if (seq >= 3U)
        panic("review-rt: acquisition overflow %u", seq);
    ctx->acq_order[seq] = wa->index;
    ctx->acq_pi[wa->index] = cur->pi.priority;
    if (!kt_rt_mutex_unlock(&ctx->multi_m))
        panic("review-rt: waiter %u unlock failed", wa->index);
    kt_task_exit(0);
}

static void rx_rr_owner_entry(void *arg)
{
    struct rx_ctx *ctx = arg;
    struct kt_task *cur;
    uint32_t start;
    uint32_t tick;

    if (this_cpu()->cpu_index != 0U)
        panic("review-rt: RR owner ran on cpu %u", this_cpu()->cpu_index);
    kt_rt_mutex_lock(&ctx->rr_m);
    kt_atomic_store_release_u32(&ctx->rr_owner_owns, 1U);
    if (!kt_wait_queue_wait(&ctx->rr_gate.wq, rx_gate_ready, &ctx->rr_gate,
                         0U))
        panic("review-rt: RR owner gate returned false");
    cur = kt_sched_current();
    ctx->rr_owner_pi = cur->pi.priority;
    ctx->rr_owner_policy = cur->sched.policy;
    ctx->rr_owner_base = cur->sched.rt_priority;
    ctx->rr_owner_eff_fifo = kt_task_rt_is_rr_effective(cur) ? 0U : 1U;
    ctx->rr_slice_before = cur->sched.rt_slice;
    ctx->rr_medium_before = ctx->rr_medium_loops;
    start = kt_timer_ticks_of(0);
    do {
        tick = kt_timer_ticks_of(0);
        arch_cpu_relax();
    } while (tick - start < RX_RR_BOOST_TICKS);
    ctx->rr_slice_after = cur->sched.rt_slice;
    ctx->rr_medium_after = ctx->rr_medium_loops;
    if (!kt_rt_mutex_unlock(&ctx->rr_m))
        panic("review-rt: RR owner unlock failed");
    ctx->rr_pi_after_unlock = cur->pi.priority;
    ctx->rr_policy_after_unlock = cur->sched.policy;
    ctx->rr_base_after_unlock = cur->sched.rt_priority;
    kt_task_exit(0);
}

static void rx_rr_high_entry(void *arg)
{
    struct rx_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-rt: RR high waiter ran on cpu %u",
              this_cpu()->cpu_index);
    kt_rt_mutex_lock(&ctx->rr_m);
    kt_atomic_store_release_u32(&ctx->rr_high_acquired, 1U);
    if (!kt_rt_mutex_unlock(&ctx->rr_m))
        panic("review-rt: RR high unlock failed");
    kt_task_exit(0);
}

static void rx_rr_medium_entry(void *arg)
{
    struct rx_ctx *ctx = arg;
    uint32_t start;
    uint32_t tick;

    if (this_cpu()->cpu_index != 0U)
        panic("review-rt: RR medium ran on cpu %u",
              this_cpu()->cpu_index);
    start = kt_timer_ticks_of(0);
    do {
        ctx->rr_medium_loops++;
        tick = kt_timer_ticks_of(0);
        arch_cpu_relax();
    } while (tick - start < RX_RR_MEDIUM_TICKS);
    kt_task_exit(0);
}

static bool rx_wait_ready_boosted(struct kt_task *task)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool ready;
        uint32_t now;

        kt_spin_lock(&kt_cpus[0].rq_lock);
        ready = task->pi.priority == RX_RR_HIGH_PRIO &&
                task->state == KT_TASK_STATE_READY && task->sched.on_rq;
        kt_spin_unlock(&kt_cpus[0].rq_lock);
        arch_irq_restore(flags);

        if (ready)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + RX_WAIT_TICKS))
            return false;
        kt_task_sleep_ticks(1U);
    }
}

static void rx_ready_owner_entry(void *arg)
{
    struct rx_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-rt: ready owner ran on cpu %u",
              this_cpu()->cpu_index);
    kt_rt_mutex_lock(&ctx->ready_m);
    kt_atomic_store_release_u32(&ctx->ready_owner_owns, 1U);
    while (kt_atomic_load_acquire_u32(&ctx->ready_go) == 0U)
        kt_sched_yield();
    if (!kt_rt_mutex_unlock(&ctx->ready_m))
        panic("review-rt: ready owner unlock failed");
    kt_task_exit(0);
}

static void rx_ready_waiter_entry(void *arg)
{
    struct rx_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-rt: ready waiter ran on cpu %u",
              this_cpu()->cpu_index);
    kt_rt_mutex_lock(&ctx->ready_m);
    kt_atomic_store_release_u32(&ctx->ready_waiter_acquired, 1U);
    if (!kt_rt_mutex_unlock(&ctx->ready_m))
        panic("review-rt: ready waiter unlock failed");
    kt_task_exit(0);
}

static void rx_ready_requeue_test(struct rx_ctx *ctx)
{
    uint64_t flags;

    kt_rt_mutex_init(&ctx->ready_m);
    ctx->ready_owner_owns = 0U;
    ctx->ready_go = 0U;
    ctx->ready_waiter_acquired = 0U;

    ctx->ready_owner = kt_task_create_on(0U, rx_ready_owner_entry, ctx,
                                      "rx-ready-owner");
    if (ctx->ready_owner == NULL)
        panic("review-rt: ready owner allocation failed");
    kt_sched_enqueue(ctx->ready_owner);
    if (!rx_wait_flag(&ctx->ready_owner_owns, RX_WAIT_TICKS))
        panic("review-rt: ready owner never acquired the mutex");

    ctx->ready_waiter = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO,
                                          RX_RR_HIGH_PRIO,
                                          rx_ready_waiter_entry, ctx,
                                          "rx-ready-waiter");
    if (ctx->ready_waiter == NULL)
        panic("review-rt: ready waiter allocation failed");
    kt_sched_enqueue(ctx->ready_waiter);
    if (!rx_wait_ready_boosted(ctx->ready_owner))
        panic("review-rt: READY owner was not requeued as boosted RT");

    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[0].rq_lock);
    if (ctx->ready_owner->sched.class != &kt_sched_class_rt ||
        ctx->ready_owner->pi.priority != RX_RR_HIGH_PRIO ||
        !ctx->ready_owner->sched.on_rq ||
        ctx->ready_owner->state != KT_TASK_STATE_READY)
        panic("review-rt: READY boost requeue state is wrong");
    kt_spin_unlock(&kt_cpus[0].rq_lock);
    arch_irq_restore(flags);

    kt_atomic_store_release_u32(&ctx->ready_go, 1U);
    rx_join_ok(ctx->ready_owner, 0, "ready owner");
    rx_join_ok(ctx->ready_waiter, 0, "ready waiter");
    if (ctx->ready_waiter_acquired != 1U)
        panic("review-rt: ready waiter never acquired the mutex");
    console_write("TEST PASS: review-rtmutex-ready-requeue\n");
}

static void rx_multi_test(struct rx_ctx *ctx)
{
    static const uint32_t priorities[3] = {
        RX_MULTI_HIGH_PRIO, RX_MULTI_MID_PRIO, RX_MULTI_LOW_PRIO
    };

    kt_rt_mutex_init(&ctx->multi_m);
    rx_gate_init(&ctx->owner_gate);
    ctx->acq_seq = 0U;
    ctx->owner_owns = 0U;

    ctx->owner = kt_task_create_on(0U, rx_owner_entry, ctx, "rx-owner");
    if (ctx->owner == NULL)
        panic("review-rt: owner allocation failed");
    kt_sched_enqueue(ctx->owner);
    if (!rx_wait_flag(&ctx->owner_owns, RX_WAIT_TICKS) ||
        !rx_wait_blocked(ctx->owner))
        panic("review-rt: owner did not block on gate");
    if (ctx->multi_m.owner != ctx->owner)
        panic("review-rt: owner does not own the mutex");
    if (kt_rt_mutex_trylock(&ctx->multi_m))
        panic("review-rt: trylock succeeded on an owned mutex");
    console_write("TEST PASS: review-rtmutex-trylock-held\n");

    for (uint32_t i = 0U; i < 3U; i++) {
        ctx->waiter_args[i].ctx = ctx;
        ctx->waiter_args[i].index = i;
        ctx->waiters[i] = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO,
                                            priorities[i], rx_waiter_entry,
                                            &ctx->waiter_args[i],
                                            "rx-waiter");
        if (ctx->waiters[i] == NULL)
            panic("review-rt: waiter allocation failed");
        kt_sched_enqueue(ctx->waiters[i]);
        if (!rx_wait_blocked_on(ctx->waiters[i], &ctx->multi_m))
            panic("review-rt: waiter %u did not block", i);
    }

    {
        uint64_t flags = arch_irq_save();

        kt_spin_lock(&kt_cpus[0].rq_lock);
        if (ctx->owner->pi.priority != RX_MULTI_HIGH_PRIO)
            panic("review-rt: owner boost=%u expected=%u",
                  ctx->owner->pi.priority, RX_MULTI_HIGH_PRIO);
        kt_spin_unlock(&kt_cpus[0].rq_lock);
        arch_irq_restore(flags);
    }

    kt_wait_queue_signal_all(&ctx->owner_gate.wq, rx_gate_open,
                          &ctx->owner_gate);
    rx_join_ok(ctx->owner, 0, "multi owner");
    for (uint32_t i = 0U; i < 3U; i++) {
        rx_join_ok(ctx->waiters[i], 0, "multi waiter");
        ctx->waiters[i] = NULL;
    }

    if (ctx->owner_pi_before_unlock != RX_MULTI_HIGH_PRIO ||
        ctx->owner_pi_after_unlock != 0U ||
        ctx->owner_class_fair_after != 1U)
        panic("review-rt: owner boost did not clear (pi=%u/%u fair=%u)",
              ctx->owner_pi_before_unlock, ctx->owner_pi_after_unlock,
              ctx->owner_class_fair_after);
    if (ctx->acq_seq != 3U)
        panic("review-rt: acquisition count=%u", ctx->acq_seq);
    if (ctx->acq_order[0] != 0U || ctx->acq_order[1] != 1U ||
        ctx->acq_order[2] != 2U)
        panic("review-rt: acquisition order=%u,%u,%u",
              ctx->acq_order[0], ctx->acq_order[1], ctx->acq_order[2]);
    if (ctx->acq_pi[0] != RX_MULTI_MID_PRIO ||
        ctx->acq_pi[1] != RX_MULTI_LOW_PRIO ||
        ctx->acq_pi[2] != 0U)
        panic("review-rt: inherited chain at acquisition=%u,%u,%u",
              ctx->acq_pi[0], ctx->acq_pi[1], ctx->acq_pi[2]);
    console_write("TEST PASS: review-rtmutex-waiter-order\n");
    console_write("TEST PASS: review-rtmutex-transfer-boost\n");
}

static void rx_rr_test(struct rx_ctx *ctx)
{
    kt_rt_mutex_init(&ctx->rr_m);
    rx_gate_init(&ctx->rr_gate);
    ctx->rr_owner_owns = 0U;
    ctx->rr_high_acquired = 0U;
    ctx->rr_medium_loops = 0U;

    ctx->rr_owner = kt_task_create_rt_on(0U, KT_TASK_SCHED_RR, RX_RR_OWNER_PRIO,
                                      rx_rr_owner_entry, ctx, "rx-rr-owner");
    if (ctx->rr_owner == NULL)
        panic("review-rt: RR owner allocation failed");
    kt_sched_enqueue(ctx->rr_owner);
    if (!rx_wait_flag(&ctx->rr_owner_owns, RX_WAIT_TICKS) ||
        !rx_wait_blocked(ctx->rr_owner))
        panic("review-rt: RR owner did not block on gate");

    ctx->rr_high = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO,
                                     RX_RR_HIGH_PRIO, rx_rr_high_entry,
                                     ctx, "rx-rr-high");
    if (ctx->rr_high == NULL)
        panic("review-rt: RR high allocation failed");
    kt_sched_enqueue(ctx->rr_high);
    if (!rx_wait_blocked_on(ctx->rr_high, &ctx->rr_m))
        panic("review-rt: RR high waiter did not block");
    {
        uint64_t flags = arch_irq_save();

        kt_spin_lock(&kt_cpus[0].rq_lock);
        if (ctx->rr_owner->pi.priority != RX_RR_HIGH_PRIO)
            panic("review-rt: RR owner boost=%u",
                  ctx->rr_owner->pi.priority);
        kt_spin_unlock(&kt_cpus[0].rq_lock);
        arch_irq_restore(flags);
    }

    ctx->rr_medium = kt_task_create_rt_on(0U, KT_TASK_SCHED_RR,
                                       RX_RR_MEDIUM_PRIO,
                                       rx_rr_medium_entry, ctx,
                                       "rx-rr-medium");
    if (ctx->rr_medium == NULL)
        panic("review-rt: RR medium allocation failed");
    kt_sched_enqueue(ctx->rr_medium);

    kt_wait_queue_signal_all(&ctx->rr_gate.wq, rx_gate_open, &ctx->rr_gate);
    rx_join_ok(ctx->rr_owner, 0, "RR owner");
    rx_join_ok(ctx->rr_high, 0, "RR high");
    rx_join_ok(ctx->rr_medium, 0, "RR medium");

    if (ctx->rr_owner_pi != RX_RR_HIGH_PRIO ||
        ctx->rr_owner_policy != KT_TASK_SCHED_RR ||
        ctx->rr_owner_base != RX_RR_OWNER_PRIO ||
        ctx->rr_owner_eff_fifo != 1U)
        panic("review-rt: RR owner boost state pi=%u policy=%u base=%u "
              "fifo=%u", ctx->rr_owner_pi, ctx->rr_owner_policy,
              ctx->rr_owner_base, ctx->rr_owner_eff_fifo);
    if (ctx->rr_medium_before != 0U || ctx->rr_medium_after != 0U ||
        ctx->rr_medium_loops == 0U)
        panic("review-rt: RR medium ran during boost before=%llu after=%llu "
              "total=%llu", (unsigned long long)ctx->rr_medium_before,
              (unsigned long long)ctx->rr_medium_after,
              (unsigned long long)ctx->rr_medium_loops);
    if (ctx->rr_slice_before == 0U ||
        ctx->rr_slice_before != ctx->rr_slice_after)
        panic("review-rt: RR slice changed while boosted before=%u after=%u",
              ctx->rr_slice_before, ctx->rr_slice_after);
    if (ctx->rr_pi_after_unlock != 0U ||
        ctx->rr_policy_after_unlock != KT_TASK_SCHED_RR ||
        ctx->rr_base_after_unlock != RX_RR_OWNER_PRIO ||
        ctx->rr_high_acquired != 1U)
        panic("review-rt: RR boost restore failed pi=%u policy=%u base=%u "
              "high=%u", ctx->rr_pi_after_unlock,
              ctx->rr_policy_after_unlock, ctx->rr_base_after_unlock,
              ctx->rr_high_acquired);
    console_write("TEST PASS: review-rt-rr-pi-fifo\n");
    console_write("TEST PASS: review-rt-rr-pi-slice\n");
    console_write("TEST PASS: review-rt-rr-pi-restore\n");
}

static void rx_controller_entry(void *arg)
{
    struct rx_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-rt: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (kt_sched_current() != ctx->controller)
        panic("review-rt: controller pointer mismatch");

    rx_multi_test(ctx);
    rx_ready_requeue_test(ctx);
    rx_rr_test(ctx);
    console_write("TEST PASS: review-rt\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_review_rt(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("review-rt selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("review-rt selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-rt: timer/IF setup is wrong");

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   rx_controller_entry, &rx,
                                   "rx-controller");
    if (controller == NULL)
        panic("review-rt: task pool exhausted");
    rx.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
