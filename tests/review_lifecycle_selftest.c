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
#include "spinlock.h"
#include "string.h"
#include "task.h"
#include "task_ext.h"
#include "timer.h"
#include "types.h"
#include "waitqueue.h"

/*
 * 补充审查覆盖：任务生命周期的并发与收尾：
 *   - 多颗 CPU 通过全局任务池同时创建并 join 子任务；
 *   - 两个 joiner 竞争认领同一个已完全进入 DEAD 状态的目标；
 *   - 负退出状态经过 task_exit()/task_join() 后仍然保留；
 *   - 静态任务池会报告耗尽，并在被 join 的槽位归还后重新可用。
 */
#define RL_ROUNDS 16U
#define RL_WAIT_TICKS 1000U
#define RL_ZOMBIE_TICKS 500U
#define RL_POOL_SLOTS 16U
#define RL_PEER_PRIO 80U
#define RL_TARGET_STATUS 7
#define RL_NEGATIVE_STATUS (-77)
#define RL_MIN_STATUS (-2147483647 - 1)

struct rl_ctx;

struct rl_peer_arg {
    struct rl_ctx *ctx;
    uint32_t cpu;
};

struct rl_join_arg {
    struct rl_ctx *ctx;
    struct task *target;
    uint32_t index;
};

struct rl_ctx {
    wait_queue_t go_wq;
    wait_queue_t peer_done_wq;
    wait_queue_t joiner_done_wq;
    struct task *controller;
    struct task *peers[MAX_CPUS - 1U];
    struct rl_peer_arg peer_args[MAX_CPUS - 1U];
    struct rl_join_arg join_args[2];
    uint32_t peer_count;
    uint32_t peer_started;
    uint32_t peer_done;
    uint32_t go;
    uint32_t join_done;
    uint32_t join_success[2];
    uint32_t join_status[2];
};

static struct rl_ctx rl;

struct rl_mock_ext {
    struct task_ext base;
    uint32_t detach_count;
    uint32_t release_count;
    uint32_t release_irq_enabled;
};

static struct rl_mock_ext rl_mock_ext;

static void rl_mock_detach(struct task *task)
{
    if (task == NULL || task->ext != &rl_mock_ext.base)
        panic("review-lifecycle: mock ext detach on wrong task");
    atomic_fetch_add_u32(&rl_mock_ext.detach_count, 1U);
}

static void rl_mock_release(struct task_ext *ext)
{
    if (ext != &rl_mock_ext.base)
        panic("review-lifecycle: mock ext release on wrong extension");
    atomic_store_release_u32(&rl_mock_ext.release_irq_enabled,
                             arch_irq_enabled() ? 1U : 0U);
    atomic_fetch_add_u32(&rl_mock_ext.release_count, 1U);
}

static const struct task_ext_ops rl_mock_ext_ops = {
    .name = "review-mock",
    .detach = rl_mock_detach,
    .release = rl_mock_release,
};

static void rl_check_kthread_ext(const struct task *task, const char *what)
{
    if (task == NULL || task->ext == NULL || task->ext->ops == NULL ||
        task->ext->ops->name == NULL ||
        task->ext->domain != TASK_DOMAIN_KTHREAD ||
        strcmp(task->ext->ops->name, "kthread") != 0)
        panic("review-lifecycle: %s has no kthread extension", what);
}

static void rl_child_entry(void *arg)
{
    (void)arg;
    task_exit(0);
}

static void rl_status_entry(void *arg)
{
    (void)arg;
    task_exit(RL_TARGET_STATUS);
}

static void rl_negative_entry(void *arg)
{
    (void)arg;
    task_exit(RL_NEGATIVE_STATUS);
}

static void rl_min_status_entry(void *arg)
{
    (void)arg;
    task_exit(RL_MIN_STATUS);
}

static bool rl_go_ready(void *arg)
{
    struct rl_ctx *ctx = arg;

    return ctx->go != 0U;
}

static void rl_set_go(void *arg)
{
    struct rl_ctx *ctx = arg;

    ctx->go = 1U;
}

static bool rl_all_peers_done(void *arg)
{
    struct rl_ctx *ctx = arg;

    return ctx->peer_done == ctx->peer_count;
}

static void rl_add_peer_done(void *arg)
{
    struct rl_ctx *ctx = arg;

    ctx->peer_done++;
}

static bool rl_all_joiners_done(void *arg)
{
    struct rl_ctx *ctx = arg;

    return ctx->join_done == 2U;
}

static void rl_add_join_done(void *arg)
{
    struct rl_ctx *ctx = arg;

    ctx->join_done++;
}

static void rl_peer_entry(void *arg)
{
    struct rl_peer_arg *pa = arg;
    struct rl_ctx *ctx = pa->ctx;
    uint32_t cpu = pa->cpu;

    if (this_cpu()->cpu_index != cpu)
        panic("review-lifecycle: peer for cpu %u ran on %u", cpu,
              this_cpu()->cpu_index);
    atomic_fetch_add_u32(&ctx->peer_started, 1U);
    if (!wait_queue_wait(&ctx->go_wq, rl_go_ready, ctx, 0U))
        panic("review-lifecycle: peer go wait failed");

    for (uint32_t i = 0U; i < RL_ROUNDS; i++) {
        struct task *child = task_create_on(cpu, rl_child_entry, NULL,
                                            "rl-child");
        int status = -1;

        if (child == NULL)
            panic("review-lifecycle: peer cpu %u create failed at %u",
                  cpu, i);
        sched_enqueue(child);
        if (!task_join(child, &status) || status != 0)
            panic("review-lifecycle: peer cpu %u join failed at %u",
                  cpu, i);
    }

    wait_queue_signal_all(&ctx->peer_done_wq, rl_add_peer_done, ctx);
    task_exit(0);
}

static void rl_join_entry(void *arg)
{
    struct rl_join_arg *ja = arg;
    struct rl_ctx *ctx = ja->ctx;
    int status = -1;
    bool ok;

    if (ja->index >= 2U)
        panic("review-lifecycle: invalid joiner index %u", ja->index);
    ok = task_join(ja->target, &status);
    atomic_store_release_u32(&ctx->join_success[ja->index], ok ? 1U : 0U);
    atomic_store_release_u32(&ctx->join_status[ja->index],
                             (uint32_t)status);
    wait_queue_signal_all(&ctx->joiner_done_wq, rl_add_join_done, ctx);
    task_exit(0);
}

static bool rl_wait_u32_at_least(uint32_t *field, uint32_t target,
                                 uint32_t timeout_ticks)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[0].timer_ticks);

    for (;;) {
        uint32_t now;

        if (atomic_load_acquire_u32(field) >= target)
            return true;
        now = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        if (timer_tick_reached(now, start + timeout_ticks))
            return false;
        task_sleep_ticks(1U);
    }
}

static bool rl_wait_zombie(struct task *task, uint32_t timeout_ticks)
{
    uint32_t cpu = task->cpu.affinity;
    uint32_t start = atomic_load_acquire_u32(&cpus[cpu].timer_ticks);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool dead;
        uint32_t now;

        spin_lock(&cpus[cpu].rq_lock);
        dead = task->state == TASK_STATE_DEAD && !task->cpu.on_cpu &&
               !task->cpu.switching_out;
        spin_unlock(&cpus[cpu].rq_lock);
        arch_irq_restore(flags);

        if (dead)
            return true;
        now = atomic_load_acquire_u32(&cpus[cpu].timer_ticks);
        if (timer_tick_reached(now, start + timeout_ticks))
            return false;
        task_sleep_ticks(1U);
    }
}

static void rl_join_ok(struct task *task, int expected, const char *what)
{
    int status = -1;

    if (!task_join(task, &status) || status != expected)
        panic("review-lifecycle: %s join failed status=%d expected=%d",
              what, status, expected);
}

static void rl_task_ext_group(struct rl_ctx *ctx)
{
    struct task_attr attr;
    struct task *task;

    rl_check_kthread_ext(&task_boot, "boot");
    for (uint32_t i = 1U; i < CONFIG_SMP_CPUS; i++) {
        if (cpus[i].idle_task == NULL)
            panic("review-lifecycle: cpu %u has no idle task", i);
        rl_check_kthread_ext(cpus[i].idle_task, "ap idle");
    }
    rl_check_kthread_ext(ctx->controller, "controller");

    attr.cpu = 0U;
    attr.pinned = false;
    attr.policy = TASK_SCHED_NORMAL;
    attr.rt_priority = 0U;
    task = task_create_kthread(rl_child_entry, NULL, &attr, "rl-ext-fair");
    if (task == NULL)
        panic("review-lifecycle: fair attr task allocation failed");
    if (task->sched.class != &sched_class_fair ||
        task->sched.policy != TASK_SCHED_NORMAL ||
        task->sched.rt_priority != 0U ||
        task->cpu.pinned ||
        task->cpu.affinity != 0U)
        panic("review-lifecycle: fair task attributes wrong");
    rl_check_kthread_ext(task, "fair kthread");
    sched_enqueue(task);
    rl_join_ok(task, 0, "fair attr task");

    attr.cpu = 0U;
    attr.pinned = true;
    attr.policy = TASK_SCHED_FIFO;
    attr.rt_priority = RL_PEER_PRIO;
    task = task_create_kthread(rl_child_entry, NULL, &attr, "rl-ext-rt");
    if (task == NULL)
        panic("review-lifecycle: RT attr task allocation failed");
    if (task->sched.class != &sched_class_rt ||
        task->sched.policy != TASK_SCHED_FIFO ||
        task->sched.rt_priority != RL_PEER_PRIO ||
        !task->cpu.pinned)
        panic("review-lifecycle: RT task attributes wrong");
    rl_check_kthread_ext(task, "RT kthread");

    atomic_store_release_u32(&rl_mock_ext.detach_count, 0U);
    atomic_store_release_u32(&rl_mock_ext.release_count, 0U);
    atomic_store_release_u32(&rl_mock_ext.release_irq_enabled, 0U);
    rl_mock_ext.base.domain = TASK_DOMAIN_KTHREAD;
    rl_mock_ext.base.ops = &rl_mock_ext_ops;
    rl_mock_ext.base.flags = 0U;
    task->ext = &rl_mock_ext.base;
    sched_enqueue(task);

    if (!rl_wait_zombie(task, RL_ZOMBIE_TICKS))
        panic("review-lifecycle: ext task did not become a zombie");
    if (atomic_load_acquire_u32(&rl_mock_ext.detach_count) != 1U ||
        atomic_load_acquire_u32(&rl_mock_ext.release_count) != 0U)
        panic("review-lifecycle: ext detach/release phase wrong");

    rl_join_ok(task, 0, "ext lifecycle task");
    if (atomic_load_acquire_u32(&rl_mock_ext.release_count) != 1U ||
        atomic_load_acquire_u32(&rl_mock_ext.release_irq_enabled) != 1U)
        panic("review-lifecycle: ext release phase wrong");

    console_printf("review-lifecycle: task_ext detach=%u release=%u irq=%u\n",
                   atomic_load_acquire_u32(&rl_mock_ext.detach_count),
                   atomic_load_acquire_u32(&rl_mock_ext.release_count),
                   atomic_load_acquire_u32(&rl_mock_ext.release_irq_enabled));
    console_write("TEST PASS: review-lifecycle-task-ext\n");
}

static void rl_concurrent_pool_group(struct rl_ctx *ctx)
{
    uint32_t peers = CONFIG_SMP_CPUS - 1U;
    int status;

    if (peers == 0U || peers > MAX_CPUS - 1U)
        panic("review-lifecycle: bad peer count %u", peers);
    ctx->peer_count = peers;
    ctx->peer_started = 0U;
    ctx->peer_done = 0U;
    ctx->go = 0U;
    wait_queue_init(&ctx->go_wq);
    wait_queue_init(&ctx->peer_done_wq);

    for (uint32_t i = 0U; i < peers; i++) {
        uint32_t cpu = i + 1U;

        ctx->peer_args[i].ctx = ctx;
        ctx->peer_args[i].cpu = cpu;
        ctx->peers[i] = task_create_rt_on(cpu, TASK_SCHED_FIFO,
                                          RL_PEER_PRIO, rl_peer_entry,
                                          &ctx->peer_args[i], "rl-peer");
        if (ctx->peers[i] == NULL)
            panic("review-lifecycle: peer allocation failed");
        sched_enqueue(ctx->peers[i]);
    }

    if (!rl_wait_u32_at_least(&ctx->peer_started, peers, RL_WAIT_TICKS))
        panic("review-lifecycle: peers did not start");
    wait_queue_signal_all(&ctx->go_wq, rl_set_go, ctx);

    for (uint32_t i = 0U; i < RL_ROUNDS; i++) {
        struct task *child = task_create_on(0U, rl_child_entry, NULL,
                                            "rl-child");

        if (child == NULL)
            panic("review-lifecycle: controller create failed at %u", i);
        sched_enqueue(child);
        if (!task_join(child, &status) || status != 0)
            panic("review-lifecycle: controller join failed at %u", i);
    }

    if (!wait_queue_wait(&ctx->peer_done_wq, rl_all_peers_done, ctx,
                         RL_WAIT_TICKS))
        panic("review-lifecycle: peers did not finish");
    for (uint32_t i = 0U; i < peers; i++) {
        rl_join_ok(ctx->peers[i], 0, "peer");
        ctx->peers[i] = NULL;
    }
    console_printf("review-lifecycle: peers=%u rounds=%u concurrent\n",
                   peers, RL_ROUNDS);
    console_write("TEST PASS: review-lifecycle-concurrent-pool\n");
}

static void rl_claim_race_group(struct rl_ctx *ctx)
{
    struct task *target;
    struct task *joiners[2];

    wait_queue_init(&ctx->joiner_done_wq);
    ctx->join_done = 0U;
    ctx->join_success[0] = 0U;
    ctx->join_success[1] = 0U;
    ctx->join_status[0] = 0xFFFFFFFFU;
    ctx->join_status[1] = 0xFFFFFFFFU;

    target = task_create_on(1U, rl_status_entry, NULL, "rl-claim-target");
    if (target == NULL)
        panic("review-lifecycle: claim target allocation failed");
    sched_enqueue(target);
    if (!rl_wait_zombie(target, RL_ZOMBIE_TICKS))
        panic("review-lifecycle: claim target did not become a zombie");

    for (uint32_t i = 0U; i < 2U; i++) {
        uint32_t cpu = i + 2U;

        ctx->join_args[i].ctx = ctx;
        ctx->join_args[i].target = target;
        ctx->join_args[i].index = i;
        joiners[i] = task_create_rt_on(cpu, TASK_SCHED_FIFO, RL_PEER_PRIO,
                                       rl_join_entry, &ctx->join_args[i],
                                       "rl-joiner");
        if (joiners[i] == NULL)
            panic("review-lifecycle: joiner allocation failed");
        sched_enqueue(joiners[i]);
    }

    if (!wait_queue_wait(&ctx->joiner_done_wq, rl_all_joiners_done, ctx,
                         RL_WAIT_TICKS))
        panic("review-lifecycle: joiners did not finish");
    for (uint32_t i = 0U; i < 2U; i++) {
        rl_join_ok(joiners[i], 0, "joiner");
        joiners[i] = NULL;
    }

    if (atomic_load_acquire_u32(&ctx->join_success[0]) +
            atomic_load_acquire_u32(&ctx->join_success[1]) != 1U)
        panic("review-lifecycle: claim winners=%u,%u",
              atomic_load_acquire_u32(&ctx->join_success[0]),
              atomic_load_acquire_u32(&ctx->join_success[1]));
    for (uint32_t i = 0U; i < 2U; i++) {
        if (atomic_load_acquire_u32(&ctx->join_success[i]) != 0U &&
            (int)atomic_load_acquire_u32(&ctx->join_status[i]) !=
                RL_TARGET_STATUS)
            panic("review-lifecycle: winning joiner status=%d",
                  (int)atomic_load_acquire_u32(&ctx->join_status[i]));
    }
    console_write("TEST PASS: review-lifecycle-join-claim\n");
}

static void rl_negative_status_group(struct rl_ctx *ctx)
{
    struct task *target;

    (void)ctx;
    target = task_create_on(1U, rl_negative_entry, NULL, "rl-negative");
    if (target == NULL)
        panic("review-lifecycle: negative target allocation failed");
    sched_enqueue(target);
    rl_join_ok(target, RL_NEGATIVE_STATUS, "negative status");
    console_write("TEST PASS: review-lifecycle-negative-status\n");
}

static void rl_min_status_group(struct rl_ctx *ctx)
{
    struct task *target;

    (void)ctx;
    target = task_create_on(1U, rl_min_status_entry, NULL, "rl-min-status");
    if (target == NULL)
        panic("review-lifecycle: minimum-status allocation failed");
    sched_enqueue(target);
    rl_join_ok(target, RL_MIN_STATUS, "minimum status");
    console_write("TEST PASS: review-lifecycle-status-min\n");
}

static void rl_pool_group(struct rl_ctx *ctx)
{
    struct task *children[RL_POOL_SLOTS];
    struct task *extra;
    uint32_t created = 0U;

    (void)ctx;
    while (created < RL_POOL_SLOTS) {
        struct task *child = task_create_on(0U, rl_child_entry, NULL,
                                            "rl-pool-child");

        if (child == NULL)
            break;
        children[created++] = child;
    }
    if (created != RL_POOL_SLOTS - 1U)
        panic("review-lifecycle: pool capacity=%u expected=%u", created,
              RL_POOL_SLOTS - 1U);
    extra = task_create_on(0U, rl_child_entry, NULL, "rl-pool-extra");
    if (extra != NULL)
        panic("review-lifecycle: pool accepted over-capacity task");

    for (uint32_t i = 0U; i < created; i++) {
        sched_enqueue(children[i]);
        rl_join_ok(children[i], 0, "pool child");
    }
    console_printf("review-lifecycle: pool_slots=%u created=%u\n",
                   RL_POOL_SLOTS, created);
    console_write("TEST PASS: review-lifecycle-pool-full\n");

    extra = task_create_on(0U, rl_child_entry, NULL, "rl-pool-recover");
    if (extra == NULL)
        panic("review-lifecycle: pool did not recover after joins");
    sched_enqueue(extra);
    rl_join_ok(extra, 0, "pool recover");
    console_write("TEST PASS: review-lifecycle-pool-recover\n");
}

static void rl_controller_entry(void *arg)
{
    struct rl_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-lifecycle: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (sched_current() != ctx->controller)
        panic("review-lifecycle: controller pointer mismatch");

    rl_task_ext_group(ctx);
    rl_concurrent_pool_group(ctx);
    rl_claim_race_group(ctx);
    rl_negative_status_group(ctx);
    rl_min_status_group(ctx);
    rl_pool_group(ctx);
    console_write("TEST PASS: review-lifecycle\n");

    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_review_lifecycle(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS < 4U)
        panic("review-lifecycle selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("review-lifecycle selftest requires a quiescent setup");
    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        if (!atomic_load_acquire_u32(&cpus[i].online))
            panic("review-lifecycle: cpu %u is not online", i);
        if (i != 0U && cpus[i].idle_task == NULL)
            panic("review-lifecycle: cpu %u scheduler is not ready", i);
    }

    task_init_boot();
    sched_init(&task_boot);
    timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-lifecycle: timer/IF setup is wrong");

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, SCHED_RT_PRIO_MAX,
                                   rl_controller_entry, &rl,
                                   "rl-controller");
    if (controller == NULL)
        panic("review-lifecycle: task pool exhausted");
    rl.controller = controller;
    sched_enqueue(controller);

    sched_schedule();
    cpu_idle_loop();
}
