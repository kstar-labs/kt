#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/sched_prio.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"
#include "kt/waitqueue.h"

/*
 * 调度类共存测试。
 *
 * CPU0 的协调者先在本 CPU 上做一轮本地测试，然后依次为每个 AP 创建
 * 一个 RT99 控制任务；该控制任务在自己的 CPU 上完成同样的本地测试后
 * 退出并被协调者 join。这样每个 CPU 都覆盖：
 *   - 同时排队 fair、RT FIFO 80、RT RR 60 三个任务；
 *   - fair 类队列与 RT 类的两个优先级队列同时非空；
 *   - 实际运行顺序为 RT FIFO 80、RT RR 60、最后 fair；
 *   - 所有非 idle 任务阻塞后，该 CPU 的 boot/AP idle 任务接管 CPU。
 *
 * 任务池是全局共享的，因此 AP 测试按 CPU 串行执行，避免同时为所有 CPU
 * 创建三倍的工作任务而耗尽 MAX_TASKS；控制任务和 worker 在每个 CPU
 * 测试结束后都会被 join 回收。
 */
#define SC_RT_HIGH_PRIO    80U
#define SC_RT_LOW_PRIO     60U
#define SC_ORDER_SLOTS     3U
#define SC_SLEEP_TICKS     4U
#define SC_RT_HIGH_ID      1U
#define SC_RT_LOW_ID       2U
#define SC_FAIR_ID         3U

struct sc_ctx {
    kt_wait_queue_t release_wq;
    uint32_t release;
    uint32_t order_seq;
    uint32_t order[SC_ORDER_SLOTS];
    uint32_t cpu_index;
    struct kt_task *controller;
    struct kt_task *fair_task;
    struct kt_task *fifo_task;
    struct kt_task *rr_task;
};

static struct sc_ctx scs[KT_MAX_CPUS];

static bool sc_release_ready(void *arg)
{
    struct sc_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->release) != 0U;
}

static void sc_set_release(void *arg)
{
    struct sc_ctx *ctx = arg;

    kt_atomic_store_release_u32(&ctx->release, 1U);
}

static void sc_record_and_park(struct sc_ctx *ctx, uint32_t id)
{
    uint32_t pos = kt_atomic_fetch_add_u32(&ctx->order_seq, 1U);

    if (pos >= SC_ORDER_SLOTS)
        panic("sched-classes: order overflow %u", pos);
    kt_atomic_store_release_u32(&ctx->order[pos], id);
    if (!kt_wait_queue_wait(&ctx->release_wq, sc_release_ready, ctx, 0U))
        panic("sched-classes: release wait returned false");
    kt_task_exit(0);
}

static void sc_fair_entry(void *arg)
{
    struct sc_ctx *ctx = arg;

    if (this_cpu()->cpu_index != ctx->cpu_index ||
        kt_sched_current()->sched.class != &kt_sched_class_fair)
        panic("sched-classes: fair task class/cpu wrong");
    sc_record_and_park(ctx, SC_FAIR_ID);
}

static void sc_fifo_entry(void *arg)
{
    struct sc_ctx *ctx = arg;

    if (this_cpu()->cpu_index != ctx->cpu_index ||
        kt_sched_current()->sched.class != &kt_sched_class_rt ||
        kt_sched_current()->sched.policy != KT_TASK_SCHED_FIFO ||
        kt_sched_current()->sched.rt_priority != SC_RT_HIGH_PRIO)
        panic("sched-classes: FIFO task class/policy wrong");
    sc_record_and_park(ctx, SC_RT_HIGH_ID);
}

static void sc_rr_entry(void *arg)
{
    struct sc_ctx *ctx = arg;

    if (this_cpu()->cpu_index != ctx->cpu_index ||
        kt_sched_current()->sched.class != &kt_sched_class_rt ||
        kt_sched_current()->sched.policy != KT_TASK_SCHED_RR ||
        kt_sched_current()->sched.rt_priority != SC_RT_LOW_PRIO)
        panic("sched-classes: RR task class/policy wrong");
    sc_record_and_park(ctx, SC_RT_LOW_ID);
}

static bool sc_rt_priority_queued(const struct kt_cpu *cpu, uint32_t prio)
{
    return (cpu->rt_bitmap[prio / 64U] &
            (1ULL << (prio % 64U))) != 0U;
}

static void sc_run_local(struct sc_ctx *ctx)
{
    struct kt_cpu *cpu = &kt_cpus[ctx->cpu_index];
    struct kt_task *controller = kt_sched_current();
    uint64_t flags;
    uint32_t idle_before;
    uint32_t idle_after;
    uint32_t order_seq;
    uint32_t order0;
    uint32_t order1;
    uint32_t order2;
    struct kt_task *workers[SC_ORDER_SLOTS];
    int status;

    if (this_cpu() != cpu || controller != ctx->controller)
        panic("sched-classes: controller is on the wrong cpu/task");
    if (controller->sched.class != &kt_sched_class_rt)
        panic("sched-classes: controller is not an RT task");
    if (cpu->idle_task == NULL ||
        cpu->idle_task->sched.class != &kt_sched_class_idle)
        panic("sched-classes: idle task is not in the idle class");

    kt_wait_queue_init(&ctx->release_wq);
    ctx->release = 0U;
    ctx->order_seq = 0U;
    for (uint32_t i = 0U; i < SC_ORDER_SLOTS; i++)
        ctx->order[i] = 0U;

    ctx->fair_task = kt_task_create_on(ctx->cpu_index, sc_fair_entry, ctx,
                                    "sc-fair");
    ctx->fifo_task = kt_task_create_rt_on(ctx->cpu_index, KT_TASK_SCHED_FIFO,
                                       SC_RT_HIGH_PRIO, sc_fifo_entry, ctx,
                                       "sc-fifo");
    ctx->rr_task = kt_task_create_rt_on(ctx->cpu_index, KT_TASK_SCHED_RR,
                                     SC_RT_LOW_PRIO, sc_rr_entry, ctx,
                                     "sc-rr");
    if (ctx->fair_task == NULL || ctx->fifo_task == NULL ||
        ctx->rr_task == NULL)
        panic("sched-classes: task pool exhausted");

    if (ctx->fair_task->sched.class != &kt_sched_class_fair ||
        ctx->fair_task->sched.policy != KT_TASK_SCHED_NORMAL ||
        kt_task_sched_is_rt(ctx->fair_task))
        panic("sched-classes: fair task class/policy wrong");
    if (ctx->fifo_task->sched.class != &kt_sched_class_rt ||
        ctx->fifo_task->sched.policy != KT_TASK_SCHED_FIFO ||
        ctx->fifo_task->sched.rt_priority != SC_RT_HIGH_PRIO ||
        !kt_task_sched_is_rt(ctx->fifo_task))
        panic("sched-classes: FIFO task class/policy wrong");
    if (ctx->rr_task->sched.class != &kt_sched_class_rt ||
        ctx->rr_task->sched.policy != KT_TASK_SCHED_RR ||
        ctx->rr_task->sched.rt_priority != SC_RT_LOW_PRIO ||
        !kt_task_sched_is_rt(ctx->rr_task))
        panic("sched-classes: RR task class/policy wrong");
    console_write("TEST PASS: class-create\n");

    /*
     * 在关闭中断时一次排队全部任务，确保 fair 任务与 RT 类的两个优先级任务
     * 同时存在于同一 CPU 的相应类队列中；此时控制器仍是最高优先级的 RT99。
     */
    flags = arch_irq_save();
    kt_sched_enqueue(ctx->fair_task);
    kt_sched_enqueue(ctx->rr_task);
    kt_sched_enqueue(ctx->fifo_task);

    kt_spin_lock(&cpu->rq_lock);
    if (!ctx->fair_task->sched.on_rq ||
        !ctx->fifo_task->sched.on_rq || !ctx->rr_task->sched.on_rq ||
        kt_list_is_empty(&cpu->runq) ||
        !sc_rt_priority_queued(cpu, SC_RT_HIGH_PRIO) ||
        !sc_rt_priority_queued(cpu, SC_RT_LOW_PRIO))
        panic("sched-classes: classes are not queued together");
    kt_spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
    console_write("TEST PASS: class-coexist\n");

    idle_before = kt_atomic_load_acquire_u32(&host_cpu_of(cpu)->idle_count);
    kt_task_sleep_ticks(SC_SLEEP_TICKS);
    idle_after = kt_atomic_load_acquire_u32(&host_cpu_of(cpu)->idle_count);

    order_seq = kt_atomic_load_acquire_u32(&ctx->order_seq);
    order0 = kt_atomic_load_acquire_u32(&ctx->order[0]);
    order1 = kt_atomic_load_acquire_u32(&ctx->order[1]);
    order2 = kt_atomic_load_acquire_u32(&ctx->order[2]);
    if (order_seq != SC_ORDER_SLOTS)
        panic("sched-classes: cpu %u only ran %u tasks", ctx->cpu_index,
              order_seq);
    if (order0 != SC_RT_HIGH_ID || order1 != SC_RT_LOW_ID ||
        order2 != SC_FAIR_ID)
        panic("sched-classes: cpu %u run order %u,%u,%u", ctx->cpu_index,
              order0, order1, order2);
    console_write("TEST PASS: class-order\n");

    if (idle_after <= idle_before)
        panic("sched-classes: cpu %u idle did not run (before=%u after=%u)",
              ctx->cpu_index, idle_before, idle_after);
    console_printf("sched-classes: cpu=%u order=%u,%u,%u idle_delta=%u\n",
                   ctx->cpu_index, order0, order1, order2,
                   idle_after - idle_before);
    console_write("TEST PASS: class-idle\n");

    kt_wait_queue_signal_all(&ctx->release_wq, sc_set_release, ctx);
    workers[0] = ctx->fifo_task;
    workers[1] = ctx->rr_task;
    workers[2] = ctx->fair_task;
    for (uint32_t i = 0U; i < SC_ORDER_SLOTS; i++) {
        status = -1;
        if (!kt_task_join(workers[i], &status) || status != 0)
            panic("sched-classes: cpu %u join failed at %u status=%d",
                  ctx->cpu_index, i, status);
    }
}

static void sc_cpu_controller_entry(void *arg)
{
    struct sc_ctx *ctx = arg;

    if (this_cpu()->cpu_index != ctx->cpu_index)
        panic("sched-classes: controller for cpu %u ran on cpu %u",
              ctx->cpu_index, this_cpu()->cpu_index);
    sc_run_local(ctx);
    kt_task_exit(0);
}

static void sc_coordinator_entry(void *arg)
{
    struct sc_ctx *ctx = arg;
    uint32_t cpus_done = 1U;

    if (this_cpu()->cpu_index != 0U || ctx != &scs[0])
        panic("sched-classes: coordinator is on the wrong cpu/context");
    for (uint32_t cpu_index = 0U; cpu_index < KT_CONFIG_SMP_CPUS; cpu_index++) {
        if (kt_atomic_load_acquire_u32(&kt_cpus[cpu_index].online) != 1U ||
            kt_cpus[cpu_index].idle_task == NULL ||
            kt_cpus[cpu_index].idle_task->sched.class != &kt_sched_class_idle)
            panic("sched-classes: cpu %u idle task is not ready", cpu_index);
    }

    sc_run_local(ctx);

    for (uint32_t cpu_index = 1U; cpu_index < KT_CONFIG_SMP_CPUS;
         cpu_index++) {
        struct sc_ctx *ap_ctx = &scs[cpu_index];
        int status = -1;

        ap_ctx->cpu_index = cpu_index;
        ap_ctx->controller = kt_task_create_rt_on(
            cpu_index, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
            sc_cpu_controller_entry, ap_ctx, "sc-cpu-main");
        if (ap_ctx->controller == NULL)
            panic("sched-classes: cpu %u controller allocation failed",
                  cpu_index);
        kt_sched_enqueue(ap_ctx->controller);
        if (!kt_task_join(ap_ctx->controller, &status) || status != 0)
            panic("sched-classes: cpu %u test failed status=%d", cpu_index,
                  status);
        cpus_done++;
    }

    console_printf("sched-classes: cpus=%u/%u order=1,2,3\n", cpus_done,
                   KT_CONFIG_SMP_CPUS);
    console_write("TEST PASS: sched-classes\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_class_coexist(void)
{
    struct kt_task *controller;

    if (arch_irq_enabled())
        panic("sched-classes selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("sched-classes: timer/IF setup is wrong");

    scs[0].cpu_index = 0U;
    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   sc_coordinator_entry, &scs[0],
                                   "sched-classes-main");
    if (controller == NULL)
        panic("sched-classes selftest: task pool exhausted");
    scs[0].controller = controller;
    kt_sched_enqueue(controller);
    kt_sched_schedule();
    cpu_idle_loop();
}
