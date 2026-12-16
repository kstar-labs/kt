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

#define STRESS_WORKERS 8U
#define STRESS_ANCHORS 4U
#define STRESS_ROUNDS  64U
#define STRESS_LAST_CPU 0xFFFFFFFFU

struct stress_ctx;

struct stress_worker_arg {
    struct stress_ctx *ctx;
    uint32_t index;
    uint32_t seen_round;
    uint32_t last_cpu;
};

struct stress_anchor_arg {
    struct stress_ctx *ctx;
    uint32_t expected_cpu;
};

struct stress_ctx {
    kt_wait_queue_t round_wq;
    kt_wait_queue_t done_wq;
    kt_wait_queue_t park_wq;
    kt_wait_queue_t anchor_started_wq;

    volatile uint32_t stage;
    uint32_t spawn_go;
    uint32_t round;
    uint32_t done_count;
    uint32_t stop;
    uint32_t migrations;
    uint32_t anchor_started;
    uint32_t cpu_runs[KT_MAX_CPUS];

    struct kt_task *controller;
    struct kt_task *workers[STRESS_WORKERS];
    struct kt_task *anchors[STRESS_ANCHORS];
    struct stress_worker_arg worker_args[STRESS_WORKERS];
    struct stress_anchor_arg anchor_args[STRESS_ANCHORS];
};

static struct stress_ctx stress_ctx;

static bool round_ready(void *arg)
{
    struct stress_worker_arg *worker = arg;
    struct stress_ctx *ctx = worker->ctx;

    return kt_atomic_load_acquire_u32(&ctx->stop) != 0U ||
           kt_atomic_load_acquire_u32(&ctx->round) >
               kt_atomic_load_acquire_u32(&worker->seen_round);
}

static void advance_round(void *arg)
{
    struct stress_ctx *ctx = arg;

    kt_atomic_fetch_add_u32(&ctx->round, 1U);
}

static void set_stop(void *arg)
{
    struct stress_ctx *ctx = arg;

    kt_atomic_store_release_u32(&ctx->stop, 1U);
}

static bool done_ready(void *arg)
{
    struct stress_ctx *ctx = arg;

    return ctx->done_count == STRESS_WORKERS;
}

static void mark_done(void *arg)
{
    struct stress_ctx *ctx = arg;

    ctx->done_count++;
}

static void reset_done(void *arg)
{
    struct stress_ctx *ctx = arg;

    ctx->done_count = 0U;
}

static bool anchor_started_ready(void *arg)
{
    struct stress_ctx *ctx = arg;

    return ctx->anchor_started == STRESS_ANCHORS;
}

static void mark_anchor_started(void *arg)
{
    struct stress_ctx *ctx = arg;

    ctx->anchor_started++;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void stress_check_current(struct stress_ctx *ctx)
{
    uint64_t flags;
    struct kt_task *cur;
    uint32_t affinity;
    uint32_t cpu;
    uint32_t state;
    uint32_t on_cpu;
    uint32_t on_rq;
    uint32_t switching;
    uint32_t preempt;
    uint32_t stage;
    uint32_t round;

    /*
     * 被抢占的 unpinned 任务在 READY 期间可能被迁移，并在另一颗 CPU 上
     * 恢复运行。关闭中断可使亲和性/CPU 快照成为原子检查；否则两次读取
     * 之间发生迁移，自测就会误报。
     */
    flags = arch_irq_save();
    cur = kt_sched_current();
    if (cur == NULL) {
        arch_irq_restore(flags);
        panic("balance-stress: no current task");
    }
    affinity = cur->cpu.affinity;
    cpu = this_cpu()->cpu_index;
    if (affinity != cpu) {
        state = (uint32_t)cur->state;
        on_cpu = cur->cpu.on_cpu ? 1U : 0U;
        on_rq = cur->sched.on_rq ? 1U : 0U;
        switching = cur->cpu.switching_out ? 1U : 0U;
        preempt = cur->preempt_count;
        stage = ctx->stage;
        round = kt_atomic_load_acquire_u32(&ctx->round);
        panic("balance-stress: task %u affinity %u on cpu %u state %u "
              "on_cpu=%u on_rq=%u sw=%u pc=%u stage=%u round=%u",
              cur->id, affinity, cpu, state, on_cpu, on_rq, switching,
              preempt, stage, round);
    }
    if (cur->sched.class != &kt_sched_class_fair) {
        arch_irq_restore(flags);
        panic("balance-stress: task %u is not fair", cur->id);
    }
    arch_irq_restore(flags);
}

static void park_forever(struct stress_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("balance-stress: park condition became true");
    panic("balance-stress: parked task returned");
}

static bool task_is_blocked_offcpu(struct kt_task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= KT_CONFIG_SMP_CPUS)
        panic("balance-stress: task %u invalid cpu %u", task->id, cpu);
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[cpu].rq_lock);
    blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
              !task->cpu.switching_out && task->cpu.affinity == cpu;
    kt_spin_unlock(&kt_cpus[cpu].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void wait_all_workers_blocked(struct stress_ctx *ctx)
{
    for (;;) {
        bool all = true;

        for (uint32_t i = 0U; i < STRESS_WORKERS; i++) {
            if (!task_is_blocked_offcpu(ctx->workers[i])) {
                all = false;
                break;
            }
        }
        if (all)
            return;
        arch_cpu_relax();
    }
}

static void anchor_entry(void *arg)
{
    struct stress_anchor_arg *anchor = arg;
    struct stress_ctx *ctx = anchor->ctx;
    struct kt_task *cur = kt_sched_current();

    if (cur == NULL || !cur->cpu.pinned ||
        cur->cpu.affinity != anchor->expected_cpu ||
        this_cpu()->cpu_index != anchor->expected_cpu)
        panic("balance-stress: anchor not pinned on cpu %u",
              anchor->expected_cpu);

    kt_wait_queue_signal_all(&ctx->anchor_started_wq, mark_anchor_started, ctx);

    for (;;) {
        if (!cur->cpu.pinned || cur->cpu.affinity != anchor->expected_cpu ||
            this_cpu()->cpu_index != anchor->expected_cpu)
            panic("balance-stress: anchor %u migrated", cur->id);
        arch_cpu_relax();
    }
}

static void worker_entry(void *arg)
{
    struct stress_worker_arg *worker = arg;
    struct stress_ctx *ctx = worker->ctx;

    /*
     * 在控制任务完成整批创建前让 worker 保持可运行，使初始放置能看到
     * 每颗 CPU 上稳定的负载。
     */
    while (kt_atomic_load_acquire_u32(&ctx->spawn_go) == 0U) {
        stress_check_current(ctx);
        if (kt_sched_current()->cpu.pinned)
            panic("balance-stress: spawn barrier worker pinned");
        arch_cpu_relax();
    }

    for (;;) {
        uint32_t round;
        uint32_t cpu;
        struct kt_task *cur;

        kt_wait_queue_wait(&ctx->round_wq, round_ready, worker, 0U);
        if (kt_atomic_load_acquire_u32(&ctx->stop) != 0U)
            break;

        round = kt_atomic_load_acquire_u32(&ctx->round);
        kt_atomic_store_release_u32(&worker->seen_round, round);

        stress_check_current(ctx);
        cur = kt_sched_current();
        if (cur->cpu.pinned)
            panic("balance-stress: worker %u became pinned", cur->id);

        cpu = this_cpu()->cpu_index;
        if (worker->last_cpu != STRESS_LAST_CPU &&
            worker->last_cpu != cpu)
            kt_atomic_fetch_add_u32(&ctx->migrations, 1U);
        worker->last_cpu = cpu;
        kt_atomic_fetch_add_u32(&ctx->cpu_runs[cpu], 1U);

        kt_wait_queue_signal_all(&ctx->done_wq, mark_done, ctx);
    }

    park_forever(ctx);
}

static void stress_controller_entry(void *arg)
{
    struct stress_ctx *ctx = arg;
    struct kt_cpu *cpu = this_cpu();
    struct kt_task *cur = kt_sched_current();
    uint64_t flags;
    uint32_t migrations;

    stress_check_current(ctx);
    if (cpu->cpu_index != 0U || cur != ctx->controller || !cur->cpu.pinned)
        panic("balance-stress: controller is on the wrong cpu/state");

    ctx->stage = 1U;
    for (uint32_t i = 0U; i < STRESS_ANCHORS; i++) {
        ctx->anchor_args[i].ctx = ctx;
        ctx->anchor_args[i].expected_cpu = i;
    }
    for (uint32_t i = 0U; i < STRESS_WORKERS; i++) {
        ctx->worker_args[i].ctx = ctx;
        ctx->worker_args[i].index = i;
        ctx->worker_args[i].seen_round = 0U;
        ctx->worker_args[i].last_cpu = STRESS_LAST_CPU;
    }

    /*
     * 在关闭 IF 的状态下创建全部任务，使初始 unpinned 放置基于稳定的
     * 负载快照，而不受先前 worker 已开始运行的影响。
     */
    flags = arch_irq_save();
    for (uint32_t i = 0U; i < STRESS_ANCHORS; i++) {
        ctx->anchors[i] = kt_task_create_on(i, anchor_entry,
                                         &ctx->anchor_args[i],
                                         "stress-anchor");
        if (ctx->anchors[i] == NULL)
            panic("balance-stress: task pool exhausted (anchor)");
        kt_sched_enqueue(ctx->anchors[i]);
    }
    for (uint32_t i = 0U; i < STRESS_WORKERS; i++) {
        ctx->workers[i] = kt_task_create_unpinned(worker_entry,
                                               &ctx->worker_args[i],
                                               "stress-worker");
        if (ctx->workers[i] == NULL)
            panic("balance-stress: task pool exhausted (worker)");
        if (ctx->workers[i]->cpu.pinned)
            panic("balance-stress: unpinned creator pinned a worker");
        kt_sched_enqueue(ctx->workers[i]);
    }
    kt_atomic_store_release_u32(&ctx->spawn_go, 1U);
    arch_irq_restore(flags);
    ctx->stage = 2U;

    if (!kt_wait_queue_wait(&ctx->anchor_started_wq, anchor_started_ready,
                         ctx, 0U))
        panic("balance-stress: anchor start wait failed");

    ctx->stage = 3U;
    wait_all_workers_blocked(ctx);
    ctx->stage = 4U;

    for (uint32_t round = 0U; round < STRESS_ROUNDS; round++) {
        kt_wait_queue_signal_all(&ctx->round_wq, advance_round, ctx);
        if (!kt_wait_queue_wait(&ctx->done_wq, done_ready, ctx, 0U))
            panic("balance-stress: done wait failed (round %u)", round);
        kt_wait_queue_update(&ctx->done_wq, reset_done, ctx);

        if (round + 1U < STRESS_ROUNDS) {
            wait_all_workers_blocked(ctx);
        }
    }

    kt_wait_queue_signal_all(&ctx->round_wq, set_stop, ctx);
    ctx->stage = 5U;
    wait_all_workers_blocked(ctx);
    ctx->stage = 6U;

    migrations = kt_atomic_load_acquire_u32(&ctx->migrations);
    if (migrations == 0U)
        panic("balance-stress: no dynamic migrations observed");
    if (kt_atomic_load_acquire_u32(&ctx->round) != STRESS_ROUNDS)
        panic("balance-stress: round counter=%u",
              kt_atomic_load_acquire_u32(&ctx->round));
    if (ctx->done_count != 0U)
        panic("balance-stress: done counter leaked");

    {
        uint32_t used_cpus = 0U;

        for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
            if (kt_atomic_load_acquire_u32(&ctx->cpu_runs[i]) != 0U)
                used_cpus++;
        }
        if (used_cpus < 4U)
            panic("balance-stress: only %u CPUs ran workers", used_cpus);
    }

    if (kt_task_boot.sched.class != &kt_sched_class_idle ||
        !kt_task_check_canary(&kt_task_boot) ||
        !kt_task_check_canary(ctx->controller))
        panic("balance-stress: idle/controller state is wrong");

    for (uint32_t i = 0U; i < STRESS_ANCHORS; i++) {
        if (!ctx->anchors[i]->cpu.pinned ||
            ctx->anchors[i]->cpu.affinity != i ||
            !kt_task_check_canary(ctx->anchors[i]))
            panic("balance-stress: anchor %u state/canary is wrong", i);
    }
    for (uint32_t i = 0U; i < STRESS_WORKERS; i++) {
        if (ctx->workers[i]->cpu.pinned ||
            kt_atomic_load_acquire_u32(&ctx->worker_args[i].seen_round) !=
                STRESS_ROUNDS ||
            !kt_task_check_canary(ctx->workers[i]))
            panic("balance-stress: worker %u final state is wrong", i);
    }

    console_printf("balance-stress: cpus=%u rounds=%u workers=%u "
                   "migrations=%u\n",
                   KT_CONFIG_SMP_CPUS, STRESS_ROUNDS, STRESS_WORKERS,
                   migrations);
    console_write("TEST PASS: balance-stress-pinned\n");
    console_write("TEST PASS: balance-stress-migrate\n");
    console_write("TEST PASS: balance-stress\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_balance_stress(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("balance-stress selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("balance-stress selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("balance-stress selftest: cpu %u scheduler not ready", i);
    }

    kt_wait_queue_init(&stress_ctx.round_wq);
    kt_wait_queue_init(&stress_ctx.done_wq);
    kt_wait_queue_init(&stress_ctx.park_wq);
    kt_wait_queue_init(&stress_ctx.anchor_started_wq);
    stress_ctx.stage = 0U;
    stress_ctx.spawn_go = 0U;
    stress_ctx.round = 0U;
    stress_ctx.done_count = 0U;
    stress_ctx.stop = 0U;
    stress_ctx.migrations = 0U;
    stress_ctx.anchor_started = 0U;
    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++)
        stress_ctx.cpu_runs[i] = 0U;
    stress_ctx.controller = NULL;

    controller = kt_task_create_on(0U, stress_controller_entry, &stress_ctx,
                                "stress-main");
    if (controller == NULL)
        panic("balance-stress selftest: task pool exhausted");
    stress_ctx.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
