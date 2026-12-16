#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

#define BALANCE_CPUS               4U
#define BALANCE_SPREAD_WORKERS     4U
#define BALANCE_HOGS               3U
#define BALANCE_HOG_CPU            3U
#define BALANCE_GUARD_CPU          2U
#define BALANCE_BLOCKER_CPU        1U
#define BALANCE_PULL_WORKERS       2U
#define BALANCE_WAKE_CPU           1U
#define BALANCE_WEIGHT_TARGET_CPU  2U
#define BALANCE_WEIGHT_PROBES      32U
#define BALANCE_WEIGHT_LIGHT       1024U
#define BALANCE_WEIGHT_HEAVY       4096U

struct balance_ctx;

struct balance_pinned_arg {
    struct balance_ctx *ctx;
    uint32_t expected_cpu;
};

struct balance_pull_arg {
    struct balance_ctx *ctx;
    uint32_t index;
    volatile uint32_t signaled;
};

struct balance_ctx {
    kt_wait_queue_t spread_done_wq;
    kt_wait_queue_t wake_wq;
    kt_wait_queue_t wake_done_wq;
    kt_wait_queue_t pinned_started_wq;
    kt_wait_queue_t blocker_started_wq;
    kt_wait_queue_t pull_done_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t spread_go;
    volatile uint32_t spread_done;
    volatile uint32_t wake_flag;
    volatile uint32_t wake_done;
    volatile uint32_t pinned_started;
    volatile uint32_t blocker_started;
    volatile uint32_t blocker_go;
    volatile uint32_t pull_done;
    volatile uint32_t wake_cpu;
    volatile uint32_t pull_cpu;

    struct kt_task *controller;
    struct kt_task *spread[BALANCE_SPREAD_WORKERS];
    struct kt_task *hogs[BALANCE_HOGS];
    struct kt_task *guard;
    struct kt_task *waiter;
    struct kt_task *blocker;
    struct kt_task *pull[BALANCE_PULL_WORKERS];

    struct balance_pinned_arg hog_args[BALANCE_HOGS];
    struct balance_pinned_arg guard_arg;
    struct balance_pull_arg pull_args[BALANCE_PULL_WORKERS];
};

static struct balance_ctx balance_ctx;

struct balance_weight_ctx {
    struct kt_task *hogs[BALANCE_CPUS];
    uint32_t stop;
};

static struct balance_weight_ctx balance_weight;

static bool spread_done_ready(void *arg)
{
    struct balance_ctx *ctx = arg;

    return ctx->spread_done == BALANCE_SPREAD_WORKERS;
}

static void mark_spread_done(void *arg)
{
    struct balance_ctx *ctx = arg;

    ctx->spread_done++;
}

static bool wake_flag_ready(void *arg)
{
    struct balance_ctx *ctx = arg;

    return ctx->wake_flag != 0U;
}

static void set_wake_flag(void *arg)
{
    struct balance_ctx *ctx = arg;

    ctx->wake_flag = 1U;
}

static bool wake_done_ready(void *arg)
{
    struct balance_ctx *ctx = arg;

    return ctx->wake_done != 0U;
}

static void mark_wake_done(void *arg)
{
    struct balance_ctx *ctx = arg;

    ctx->wake_done = 1U;
}

static bool pinned_started_ready(void *arg)
{
    struct balance_ctx *ctx = arg;

    return ctx->pinned_started == (BALANCE_HOGS + 1U);
}

static void mark_pinned_started(void *arg)
{
    struct balance_ctx *ctx = arg;

    ctx->pinned_started++;
}

static bool blocker_started_ready(void *arg)
{
    struct balance_ctx *ctx = arg;

    return ctx->blocker_started != 0U;
}

static void mark_blocker_started(void *arg)
{
    struct balance_ctx *ctx = arg;

    ctx->blocker_started = 1U;
}

static bool pull_done_ready(void *arg)
{
    struct balance_ctx *ctx = arg;

    return ctx->pull_done != 0U;
}

static void mark_pull_done(void *arg)
{
    struct balance_ctx *ctx = arg;

    ctx->pull_done = 1U;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void balance_check_current(void)
{
    uint64_t flags = arch_irq_save();
    struct kt_task *cur = kt_sched_current();
    uint32_t affinity;
    uint32_t cpu;

    if (cur == NULL) {
        arch_irq_restore(flags);
        panic("balance: no current task");
    }
    affinity = cur->cpu.affinity;
    cpu = this_cpu()->cpu_index;
    if (affinity != cpu) {
        arch_irq_restore(flags);
        panic("balance: task %u affinity %u is running on cpu %u", cur->id,
              affinity, cpu);
    }
    if (cur->sched.class != &kt_sched_class_fair) {
        arch_irq_restore(flags);
        panic("balance: task %u is not fair", cur->id);
    }
    arch_irq_restore(flags);
}

static void park_forever(struct balance_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("balance: park condition became true");
    panic("balance: parked task returned");
}

static bool task_is_blocked_offcpu(struct kt_task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= KT_CONFIG_SMP_CPUS)
        panic("balance: task %u has invalid affinity %u", task->id, cpu);
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[cpu].rq_lock);
    blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
              !task->cpu.switching_out && task->cpu.affinity == cpu;
    kt_spin_unlock(&kt_cpus[cpu].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void wait_task_blocked(struct kt_task *task)
{
    while (!task_is_blocked_offcpu(task))
        arch_cpu_relax();
}

static void wait_all_spread_blocked(struct balance_ctx *ctx)
{
    for (;;) {
        bool all = true;

        for (uint32_t i = 0U; i < BALANCE_SPREAD_WORKERS; i++) {
            if (!task_is_blocked_offcpu(ctx->spread[i])) {
                all = false;
                break;
            }
        }
        if (all)
            return;
        arch_cpu_relax();
    }
}

static void spread_worker_entry(void *arg)
{
    struct balance_ctx *ctx = arg;
    struct kt_task *cur = kt_sched_current();

    /*
     * 在控制任务完成初始放置批次前保持可运行；这样后续放置仍能看到各
     * 目标 CPU 的负载。
     */
    while (ctx->spread_go == 0U) {
        balance_check_current();
        if (cur->cpu.pinned)
            panic("balance: spread worker %u was pinned", cur->id);
        arch_cpu_relax();
    }

    balance_check_current();
    if (cur->cpu.pinned)
        panic("balance: spread worker %u was pinned", cur->id);
    kt_wait_queue_signal_all(&ctx->spread_done_wq, mark_spread_done, ctx);
    park_forever(ctx);
}

static void pinned_worker_entry(void *arg)
{
    struct balance_pinned_arg *worker = arg;
    struct balance_ctx *ctx = worker->ctx;
    struct kt_task *cur = kt_sched_current();

    if (cur == NULL || !cur->cpu.pinned ||
        cur->cpu.affinity != worker->expected_cpu ||
        this_cpu()->cpu_index != worker->expected_cpu)
        panic("balance: pinned worker %u is not on cpu %u",
              cur != NULL ? cur->id : 0U, worker->expected_cpu);
    if (cur->sched.class != &kt_sched_class_fair)
        panic("balance: pinned worker %u is not fair", cur->id);

    kt_wait_queue_signal_all(&ctx->pinned_started_wq, mark_pinned_started, ctx);

    for (;;) {
        if (!cur->cpu.pinned || cur->cpu.affinity != worker->expected_cpu ||
            this_cpu()->cpu_index != worker->expected_cpu)
            panic("balance: pinned worker %u migrated", cur->id);
        arch_cpu_relax();
    }
}

static void waiter_entry(void *arg)
{
    struct balance_ctx *ctx = arg;
    struct kt_task *cur = kt_sched_current();

    balance_check_current();
    if (!cur->cpu.pinned || cur->cpu.affinity != BALANCE_HOG_CPU)
        panic("balance: waiter initial state is wrong");

    if (!kt_wait_queue_wait(&ctx->wake_wq, wake_flag_ready, ctx, 0U))
        panic("balance: waiter wait failed");

    balance_check_current();
    cur = kt_sched_current();
    if (cur->cpu.pinned || cur->cpu.affinity != BALANCE_WAKE_CPU ||
        this_cpu()->cpu_index != BALANCE_WAKE_CPU)
        panic("balance: waiter wake placement cpu=%u pinned=%u",
              cur->cpu.affinity, cur->cpu.pinned ? 1U : 0U);
    ctx->wake_cpu = cur->cpu.affinity;
    kt_wait_queue_signal_all(&ctx->wake_done_wq, mark_wake_done, ctx);
    park_forever(ctx);
}

static void blocker_entry(void *arg)
{
    struct balance_ctx *ctx = arg;
    struct kt_task *cur = kt_sched_current();

    if (cur == NULL || !cur->cpu.pinned ||
        cur->cpu.affinity != BALANCE_BLOCKER_CPU ||
        this_cpu()->cpu_index != BALANCE_BLOCKER_CPU)
        panic("balance: blocker is not pinned on cpu %u",
              BALANCE_BLOCKER_CPU);

    kt_wait_queue_signal_all(&ctx->blocker_started_wq, mark_blocker_started, ctx);

    while (ctx->blocker_go == 0U) {
        if (!cur->cpu.pinned || cur->cpu.affinity != BALANCE_BLOCKER_CPU ||
            this_cpu()->cpu_index != BALANCE_BLOCKER_CPU)
            panic("balance: blocker migrated while spinning");
        arch_cpu_relax();
    }

    park_forever(ctx);
}

static void pull_worker_entry(void *arg)
{
    struct balance_pull_arg *worker = arg;
    struct balance_ctx *ctx = worker->ctx;

    for (;;) {
        balance_check_current();
        if (!kt_sched_current()->cpu.pinned &&
            this_cpu()->cpu_index == BALANCE_BLOCKER_CPU &&
            worker->signaled == 0U) {
            worker->signaled = 1U;
            ctx->pull_cpu = BALANCE_BLOCKER_CPU;
            kt_wait_queue_signal_all(&ctx->pull_done_wq, mark_pull_done, ctx);
        }
        arch_cpu_relax();
    }
}

static void balance_weight_hog_entry(void *arg)
{
    struct balance_weight_ctx *ctx = arg;

    while (kt_atomic_load_acquire_u32(&ctx->stop) == 0U)
        arch_cpu_relax();
    kt_task_exit(0);
}

static void balance_weight_probe_entry(void *arg)
{
    (void)arg;
    kt_task_exit(0);
}

static void balance_weight_join_ok(struct kt_task *task, const char *what)
{
    int status = -1;

    if (!kt_task_join(task, &status) || status != 0)
        panic("balance: %s join failed status=%d", what, status);
}

static void balance_check_weight_placement(void)
{
    struct balance_weight_ctx *w = &balance_weight;
    uint32_t target;
    uint64_t flags;

    w->stop = 0U;
    for (uint32_t i = 0U; i < BALANCE_CPUS; i++) {
        uint32_t weight = i == BALANCE_WEIGHT_TARGET_CPU ?
                          BALANCE_WEIGHT_LIGHT : BALANCE_WEIGHT_HEAVY;

        w->hogs[i] = kt_task_create_on(i, balance_weight_hog_entry, w,
                                    "bal-weight-hog");
        if (w->hogs[i] == NULL)
            panic("balance: weight hog %u allocation failed", i);
        if (!kt_task_set_weight(w->hogs[i], weight))
            panic("balance: could not set hog %u weight", i);
    }
    for (uint32_t i = 0U; i < BALANCE_CPUS; i++)
        kt_sched_enqueue(w->hogs[i]);

    for (uint32_t probe_index = 0U;
         probe_index < BALANCE_WEIGHT_PROBES; probe_index++) {
        struct kt_task *probe;

        probe = kt_task_create_unpinned(balance_weight_probe_entry, NULL,
                                     "bal-weight-probe");
        if (probe == NULL)
            panic("balance: weight probe %u allocation failed", probe_index);
        kt_sched_enqueue(probe);

        flags = arch_irq_save();
        target = probe->cpu.affinity;
        arch_irq_restore(flags);
        if (target != BALANCE_WEIGHT_TARGET_CPU)
            panic("balance: weight probe %u placed on cpu %u expected %u",
                  probe_index, target, BALANCE_WEIGHT_TARGET_CPU);
        balance_weight_join_ok(probe, "weight probe");
    }

    kt_atomic_store_release_u32(&w->stop, 1U);
    for (uint32_t i = 0U; i < BALANCE_CPUS; i++) {
        balance_weight_join_ok(w->hogs[i], "weight hog");
        w->hogs[i] = NULL;
    }
    console_write("TEST PASS: balance-weight-placement\n");
}

static void balance_controller_entry(void *arg)
{
    struct balance_ctx *ctx = arg;
    struct kt_cpu *cpu = this_cpu();
    struct kt_task *cur = kt_sched_current();
    uint32_t spread_mask = 0U;
    uint64_t flags;

    balance_check_current();
    if (cpu->cpu_index != 0U || cur != ctx->controller || !cur->cpu.pinned)
        panic("balance: controller is on the wrong cpu/state");

    /* 对 RUNNING 任务的 pin 策略变更不得迁移该任务。 */
    if (!kt_task_set_affinity(cur, KT_CPU_AFFINITY_ANY) || cur->cpu.pinned ||
        cur->cpu.affinity != 0U)
        panic("balance: running unpin policy change failed");
    if (!kt_task_set_affinity(cur, 0U) || !cur->cpu.pinned ||
        cur->cpu.affinity != 0U)
        panic("balance: running re-pin policy change failed");

    /*
     * 所有 CPU 都有 pinned fair hog 时，unpinned probe 必须按 weight_sum
     * 落到权重更低的 CPU2；重复放置也覆盖切换窗口的负载扫描。
     */
    balance_check_weight_placement();

    /* 阶段 1：unpinned 任务的创建放置，四颗 CPU 均被使用。 */
    flags = arch_irq_save();
    for (uint32_t i = 0U; i < BALANCE_SPREAD_WORKERS; i++) {
        struct kt_task *task;

        task = kt_task_create_unpinned(spread_worker_entry, ctx, "bal-spread");
        if (task == NULL)
            panic("balance: task pool exhausted (spread)");
        if (task->cpu.pinned)
            panic("balance: unpinned creator marked task pinned");
        ctx->spread[i] = task;
        kt_sched_enqueue(task);
        if (task->cpu.affinity >= BALANCE_CPUS)
            panic("balance: spread target cpu=%u", task->cpu.affinity);
        spread_mask |= 1U << task->cpu.affinity;
    }
    if (spread_mask != ((1U << BALANCE_CPUS) - 1U))
        panic("balance: initial placement did not spread (mask=0x%x)",
              spread_mask);
    ctx->spread_go = 1U;
    arch_irq_restore(flags);
    if (!kt_wait_queue_wait(&ctx->spread_done_wq, spread_done_ready, ctx, 0U))
        panic("balance: spread wait failed");
    wait_all_spread_blocked(ctx);
    for (uint32_t i = 0U; i < BALANCE_SPREAD_WORKERS; i++) {
        if (ctx->spread[i]->cpu.pinned ||
            ctx->spread[i]->sched.class != &kt_sched_class_fair)
            panic("balance: spread worker %u state is wrong", i);
    }
    console_write("TEST PASS: balance-spread\n");

    /* 阶段 2：在 CPU2/CPU3 上施加 pinned 负载，然后验证唤醒放置避开 CPU3。 */
    for (uint32_t i = 0U; i < BALANCE_HOGS; i++) {
        ctx->hog_args[i].ctx = ctx;
        ctx->hog_args[i].expected_cpu = BALANCE_HOG_CPU;
        ctx->hogs[i] = kt_task_create_on(BALANCE_HOG_CPU, pinned_worker_entry,
                                      &ctx->hog_args[i], "bal-hog");
        if (ctx->hogs[i] == NULL)
            panic("balance: task pool exhausted (hog)");
        kt_sched_enqueue(ctx->hogs[i]);
    }
    ctx->guard_arg.ctx = ctx;
    ctx->guard_arg.expected_cpu = BALANCE_GUARD_CPU;
    ctx->guard = kt_task_create_on(BALANCE_GUARD_CPU, pinned_worker_entry,
                                &ctx->guard_arg, "bal-guard");
    if (ctx->guard == NULL)
        panic("balance: task pool exhausted (guard)");
    kt_sched_enqueue(ctx->guard);

    if (!kt_wait_queue_wait(&ctx->pinned_started_wq, pinned_started_ready,
                         ctx, 0U))
        panic("balance: pinned worker start wait failed");
    console_write("TEST PASS: balance-pinned\n");

    ctx->waiter = kt_task_create_on(BALANCE_HOG_CPU, waiter_entry, ctx,
                                 "bal-waiter");
    if (ctx->waiter == NULL)
        panic("balance: task pool exhausted (waiter)");
    kt_sched_enqueue(ctx->waiter);
    wait_task_blocked(ctx->waiter);

    if (!kt_task_set_affinity(ctx->waiter, KT_CPU_AFFINITY_ANY))
        panic("balance: waiter unpin failed");
    if (ctx->waiter->cpu.pinned || ctx->waiter->cpu.affinity != BALANCE_HOG_CPU)
        panic("balance: waiter unpin changed its cpu");

    kt_wait_queue_signal_all(&ctx->wake_wq, set_wake_flag, ctx);
    if (!kt_wait_queue_wait(&ctx->wake_done_wq, wake_done_ready, ctx, 0U))
        panic("balance: waiter wake wait failed");
    wait_task_blocked(ctx->waiter);
    if (ctx->waiter->cpu.affinity != BALANCE_WAKE_CPU ||
        ctx->wake_cpu != BALANCE_WAKE_CPU)
        panic("balance: wake placement did not choose cpu %u",
              BALANCE_WAKE_CPU);
    console_write("TEST PASS: balance-wake-placement\n");

    /* 阶段 3：CPU1 进入空闲，而 CPU0 上有两个 unpinned 的 READY 任务。 */
    ctx->blocker = kt_task_create_on(BALANCE_BLOCKER_CPU, blocker_entry, ctx,
                                  "bal-blocker");
    if (ctx->blocker == NULL)
        panic("balance: task pool exhausted (blocker)");
    kt_sched_enqueue(ctx->blocker);
    if (!kt_wait_queue_wait(&ctx->blocker_started_wq, blocker_started_ready,
                         ctx, 0U))
        panic("balance: blocker start wait failed");

    flags = arch_irq_save();
    for (uint32_t i = 0U; i < BALANCE_PULL_WORKERS; i++) {
        ctx->pull_args[i].ctx = ctx;
        ctx->pull_args[i].index = i;
        ctx->pull_args[i].signaled = 0U;
        ctx->pull[i] = kt_task_create_on(0U, pull_worker_entry,
                                      &ctx->pull_args[i], "bal-pull");
        if (ctx->pull[i] == NULL)
            panic("balance: task pool exhausted (pull)");
        kt_sched_enqueue(ctx->pull[i]);
        if (!kt_task_set_affinity(ctx->pull[i], KT_CPU_AFFINITY_ANY))
            panic("balance: pull task unpin failed");
        if (ctx->pull[i]->cpu.pinned || ctx->pull[i]->cpu.affinity != 0U)
            panic("balance: pull task unpin state is wrong");
    }
    arch_irq_restore(flags);

    ctx->blocker_go = 1U;
    if (!kt_wait_queue_wait(&ctx->pull_done_wq, pull_done_ready, ctx, 0U))
        panic("balance: idle-pull wait failed");

    if (!((ctx->pull_args[0].signaled && ctx->pull[0]->cpu.affinity == 1U) ||
          (ctx->pull_args[1].signaled && ctx->pull[1]->cpu.affinity == 1U)))
        panic("balance: idle CPU did not pull an unpinned task");
    console_write("TEST PASS: balance-idle-pull\n");

    if (kt_task_boot.sched.class != &kt_sched_class_idle ||
        !kt_task_check_canary(&kt_task_boot) ||
        !kt_task_check_canary(ctx->controller))
        panic("balance: idle/controller state is wrong");
    for (uint32_t i = 0U; i < BALANCE_SPREAD_WORKERS; i++) {
        if (!kt_task_check_canary(ctx->spread[i]))
            panic("balance: spread worker %u canary corrupted", i);
    }
    for (uint32_t i = 0U; i < BALANCE_HOGS; i++) {
        if (!ctx->hogs[i]->cpu.pinned ||
            ctx->hogs[i]->cpu.affinity != BALANCE_HOG_CPU ||
            !kt_task_check_canary(ctx->hogs[i]))
            panic("balance: hog %u state/canary is wrong", i);
    }
    if (!ctx->guard->cpu.pinned ||
        ctx->guard->cpu.affinity != BALANCE_GUARD_CPU ||
        !kt_task_check_canary(ctx->guard))
        panic("balance: guard state/canary is wrong");
    if (!kt_task_check_canary(ctx->waiter) ||
        !kt_task_check_canary(ctx->blocker) ||
        !kt_task_check_canary(ctx->pull[0]) ||
        !kt_task_check_canary(ctx->pull[1]))
        panic("balance: task canary corrupted");
    if (ctx->waiter->cpu.pinned || ctx->pull[0]->cpu.pinned || ctx->pull[1]->cpu.pinned)
        panic("balance: unpinned task is still pinned");

    console_printf("balance: spread=%u wake_cpu=%u pull_cpu=%u\n",
                   BALANCE_CPUS, ctx->wake_cpu, ctx->pull_cpu);
    console_write("TEST PASS: balance\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_balance(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != BALANCE_CPUS)
        panic("balance selftest requires SMP=4");
    if (arch_irq_enabled())
        panic("balance selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("balance selftest: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&balance_ctx.spread_done_wq);
    kt_wait_queue_init(&balance_ctx.wake_wq);
    kt_wait_queue_init(&balance_ctx.wake_done_wq);
    kt_wait_queue_init(&balance_ctx.pinned_started_wq);
    kt_wait_queue_init(&balance_ctx.blocker_started_wq);
    kt_wait_queue_init(&balance_ctx.pull_done_wq);
    kt_wait_queue_init(&balance_ctx.park_wq);
    balance_ctx.spread_go = 0U;
    balance_ctx.spread_done = 0U;
    balance_ctx.wake_flag = 0U;
    balance_ctx.wake_done = 0U;
    balance_ctx.pinned_started = 0U;
    balance_ctx.blocker_started = 0U;
    balance_ctx.blocker_go = 0U;
    balance_ctx.pull_done = 0U;
    balance_ctx.wake_cpu = 0U;
    balance_ctx.pull_cpu = 0U;
    balance_ctx.controller = NULL;
    balance_ctx.guard = NULL;
    balance_ctx.waiter = NULL;
    balance_ctx.blocker = NULL;

    controller = kt_task_create_on(0U, balance_controller_entry, &balance_ctx,
                                "bal-main");
    if (controller == NULL)
        panic("balance selftest: task pool exhausted");
    balance_ctx.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
