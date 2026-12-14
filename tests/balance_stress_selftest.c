#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "sched_class.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "waitqueue.h"
#include "types.h"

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
    wait_queue_t round_wq;
    wait_queue_t done_wq;
    wait_queue_t park_wq;
    wait_queue_t anchor_started_wq;

    volatile uint32_t stage;
    uint32_t spawn_go;
    uint32_t round;
    uint32_t done_count;
    uint32_t stop;
    uint32_t migrations;
    uint32_t anchor_started;
    uint32_t cpu_runs[MAX_CPUS];

    struct task *controller;
    struct task *workers[STRESS_WORKERS];
    struct task *anchors[STRESS_ANCHORS];
    struct stress_worker_arg worker_args[STRESS_WORKERS];
    struct stress_anchor_arg anchor_args[STRESS_ANCHORS];
};

static struct stress_ctx stress_ctx;

static bool round_ready(void *arg)
{
    struct stress_worker_arg *worker = arg;
    struct stress_ctx *ctx = worker->ctx;

    return atomic_load_acquire_u32(&ctx->stop) != 0U ||
           atomic_load_acquire_u32(&ctx->round) >
               atomic_load_acquire_u32(&worker->seen_round);
}

static void advance_round(void *arg)
{
    struct stress_ctx *ctx = arg;

    atomic_fetch_add_u32(&ctx->round, 1U);
}

static void set_stop(void *arg)
{
    struct stress_ctx *ctx = arg;

    atomic_store_release_u32(&ctx->stop, 1U);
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
    struct task *cur;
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
     * A preempted unpinned task may be migrated while it is READY and resume
     * on another CPU.  Disabling interrupts makes the affinity/CPU snapshot
     * an atomic check; otherwise a migration between two loads would be a
     * false positive in the selftest.
     */
    flags = arch_irq_save();
    cur = sched_current();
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
        round = atomic_load_acquire_u32(&ctx->round);
        panic("balance-stress: task %u affinity %u on cpu %u state %u "
              "on_cpu=%u on_rq=%u sw=%u pc=%u stage=%u round=%u",
              cur->id, affinity, cpu, state, on_cpu, on_rq, switching,
              preempt, stage, round);
    }
    if (cur->sched.class != &sched_class_fair) {
        arch_irq_restore(flags);
        panic("balance-stress: task %u is not fair", cur->id);
    }
    arch_irq_restore(flags);
}

static void park_forever(struct stress_ctx *ctx)
{
    if (wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("balance-stress: park condition became true");
    panic("balance-stress: parked task returned");
}

static bool task_is_blocked_offcpu(struct task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= CONFIG_SMP_CPUS)
        panic("balance-stress: task %u invalid cpu %u", task->id, cpu);
    flags = arch_irq_save();
    spin_lock(&cpus[cpu].rq_lock);
    blocked = task->state == TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
              !task->cpu.switching_out && task->cpu.affinity == cpu;
    spin_unlock(&cpus[cpu].rq_lock);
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
    struct task *cur = sched_current();

    if (cur == NULL || !cur->cpu.pinned ||
        cur->cpu.affinity != anchor->expected_cpu ||
        this_cpu()->cpu_index != anchor->expected_cpu)
        panic("balance-stress: anchor not pinned on cpu %u",
              anchor->expected_cpu);

    wait_queue_signal_all(&ctx->anchor_started_wq, mark_anchor_started, ctx);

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
     * Keep workers runnable until the controller finishes the spawn batch,
     * so the initial placement sees a stable load on every CPU.
     */
    while (atomic_load_acquire_u32(&ctx->spawn_go) == 0U) {
        stress_check_current(ctx);
        if (sched_current()->cpu.pinned)
            panic("balance-stress: spawn barrier worker pinned");
        arch_cpu_relax();
    }

    for (;;) {
        uint32_t round;
        uint32_t cpu;
        struct task *cur;

        wait_queue_wait(&ctx->round_wq, round_ready, worker, 0U);
        if (atomic_load_acquire_u32(&ctx->stop) != 0U)
            break;

        round = atomic_load_acquire_u32(&ctx->round);
        atomic_store_release_u32(&worker->seen_round, round);

        stress_check_current(ctx);
        cur = sched_current();
        if (cur->cpu.pinned)
            panic("balance-stress: worker %u became pinned", cur->id);

        cpu = this_cpu()->cpu_index;
        if (worker->last_cpu != STRESS_LAST_CPU &&
            worker->last_cpu != cpu)
            atomic_fetch_add_u32(&ctx->migrations, 1U);
        worker->last_cpu = cpu;
        atomic_fetch_add_u32(&ctx->cpu_runs[cpu], 1U);

        wait_queue_signal_all(&ctx->done_wq, mark_done, ctx);
    }

    park_forever(ctx);
}

static void stress_controller_entry(void *arg)
{
    struct stress_ctx *ctx = arg;
    struct cpu *cpu = this_cpu();
    struct task *cur = sched_current();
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
     * Spawn all tasks with IF disabled so the initial unpinned placement is
     * based on a stable load snapshot and not on earlier workers running.
     */
    flags = arch_irq_save();
    for (uint32_t i = 0U; i < STRESS_ANCHORS; i++) {
        ctx->anchors[i] = task_create_on(i, anchor_entry,
                                         &ctx->anchor_args[i],
                                         "stress-anchor");
        if (ctx->anchors[i] == NULL)
            panic("balance-stress: task pool exhausted (anchor)");
        sched_enqueue(ctx->anchors[i]);
    }
    for (uint32_t i = 0U; i < STRESS_WORKERS; i++) {
        ctx->workers[i] = task_create_unpinned(worker_entry,
                                               &ctx->worker_args[i],
                                               "stress-worker");
        if (ctx->workers[i] == NULL)
            panic("balance-stress: task pool exhausted (worker)");
        if (ctx->workers[i]->cpu.pinned)
            panic("balance-stress: unpinned creator pinned a worker");
        sched_enqueue(ctx->workers[i]);
    }
    atomic_store_release_u32(&ctx->spawn_go, 1U);
    arch_irq_restore(flags);
    ctx->stage = 2U;

    if (!wait_queue_wait(&ctx->anchor_started_wq, anchor_started_ready,
                         ctx, 0U))
        panic("balance-stress: anchor start wait failed");

    ctx->stage = 3U;
    wait_all_workers_blocked(ctx);
    ctx->stage = 4U;

    for (uint32_t round = 0U; round < STRESS_ROUNDS; round++) {
        wait_queue_signal_all(&ctx->round_wq, advance_round, ctx);
        if (!wait_queue_wait(&ctx->done_wq, done_ready, ctx, 0U))
            panic("balance-stress: done wait failed (round %u)", round);
        wait_queue_update(&ctx->done_wq, reset_done, ctx);

        if (round + 1U < STRESS_ROUNDS) {
            wait_all_workers_blocked(ctx);
        }
    }

    wait_queue_signal_all(&ctx->round_wq, set_stop, ctx);
    ctx->stage = 5U;
    wait_all_workers_blocked(ctx);
    ctx->stage = 6U;

    migrations = atomic_load_acquire_u32(&ctx->migrations);
    if (migrations == 0U)
        panic("balance-stress: no dynamic migrations observed");
    if (atomic_load_acquire_u32(&ctx->round) != STRESS_ROUNDS)
        panic("balance-stress: round counter=%u",
              atomic_load_acquire_u32(&ctx->round));
    if (ctx->done_count != 0U)
        panic("balance-stress: done counter leaked");

    {
        uint32_t used_cpus = 0U;

        for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
            if (atomic_load_acquire_u32(&ctx->cpu_runs[i]) != 0U)
                used_cpus++;
        }
        if (used_cpus < 4U)
            panic("balance-stress: only %u CPUs ran workers", used_cpus);
    }

    if (task_boot.sched.class != &sched_class_idle ||
        !task_check_canary(&task_boot) ||
        !task_check_canary(ctx->controller))
        panic("balance-stress: idle/controller state is wrong");

    for (uint32_t i = 0U; i < STRESS_ANCHORS; i++) {
        if (!ctx->anchors[i]->cpu.pinned ||
            ctx->anchors[i]->cpu.affinity != i ||
            !task_check_canary(ctx->anchors[i]))
            panic("balance-stress: anchor %u state/canary is wrong", i);
    }
    for (uint32_t i = 0U; i < STRESS_WORKERS; i++) {
        if (ctx->workers[i]->cpu.pinned ||
            atomic_load_acquire_u32(&ctx->worker_args[i].seen_round) !=
                STRESS_ROUNDS ||
            !task_check_canary(ctx->workers[i]))
            panic("balance-stress: worker %u final state is wrong", i);
    }

    console_printf("balance-stress: cpus=%u rounds=%u workers=%u "
                   "migrations=%u\n",
                   CONFIG_SMP_CPUS, STRESS_ROUNDS, STRESS_WORKERS,
                   migrations);
    console_write("TEST PASS: balance-stress-pinned\n");
    console_write("TEST PASS: balance-stress-migrate\n");
    console_write("TEST PASS: balance-stress\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_balance_stress(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS < 4U)
        panic("balance-stress selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("balance-stress selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();

    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        if (!cpus[i].online || cpus[i].idle_task == NULL)
            panic("balance-stress selftest: cpu %u scheduler not ready", i);
    }

    wait_queue_init(&stress_ctx.round_wq);
    wait_queue_init(&stress_ctx.done_wq);
    wait_queue_init(&stress_ctx.park_wq);
    wait_queue_init(&stress_ctx.anchor_started_wq);
    stress_ctx.stage = 0U;
    stress_ctx.spawn_go = 0U;
    stress_ctx.round = 0U;
    stress_ctx.done_count = 0U;
    stress_ctx.stop = 0U;
    stress_ctx.migrations = 0U;
    stress_ctx.anchor_started = 0U;
    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++)
        stress_ctx.cpu_runs[i] = 0U;
    stress_ctx.controller = NULL;

    controller = task_create_on(0U, stress_controller_entry, &stress_ctx,
                                "stress-main");
    if (controller == NULL)
        panic("balance-stress selftest: task pool exhausted");
    stress_ctx.controller = controller;
    sched_enqueue(controller);

    sched_schedule();
    cpu_idle_loop();
}
