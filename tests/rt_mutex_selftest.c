#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "kt/mutex.h"
#include "panic.h"
#include "platform.h"
#include "kt/rt_mutex.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/sched_prio.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

#define RTM_ORD_H_PRIO        80U
#define RTM_ORD_MED_PRIO      40U
#define RTM_ORD_MED_TICKS     20U

#define RTM_PI_H_PRIO         80U
#define RTM_PI_MED_PRIO       40U

#define RTM_CHAIN_L_PRIO      50U
#define RTM_CHAIN_M_PRIO      60U
#define RTM_CHAIN_H_PRIO      80U
#define RTM_CHAIN_MED_PRIO    65U

#define RTM_TIMEOUT_TICKS     200U

struct rt_mutex_test_ctx {
    kt_wait_queue_t park_wq;

    kt_wait_queue_t ord_l_wq;
    kt_wait_queue_t ord_done_wq;
    kt_wait_queue_t pi_l_wq;
    kt_wait_queue_t pi_done_wq;
    kt_wait_queue_t chain_l_wq;
    kt_wait_queue_t chain_m_wq;
    kt_wait_queue_t chain_done_wq;

    volatile uint32_t ord_l_ready;
    volatile uint32_t ord_done;
    volatile uint32_t pi_l_ready;
    volatile uint32_t pi_done;
    volatile uint32_t chain_l_ready;
    volatile uint32_t chain_m_ready;
    volatile uint32_t chain_done;

    kt_mutex_t ordinary_m;
    kt_rt_mutex_t pi_m;
    kt_rt_mutex_t chain_m1;
    kt_rt_mutex_t chain_m2;
    kt_rt_mutex_t probe_m;

    struct kt_task *controller;
    struct kt_task *ord_l;
    struct kt_task *ord_h;
    struct kt_task *ord_med;
    struct kt_task *pi_l;
    struct kt_task *pi_h;
    struct kt_task *pi_med;
    struct kt_task *chain_l;
    struct kt_task *chain_m;
    struct kt_task *chain_h;
    struct kt_task *chain_med;

    uint32_t ord_h_attempted;
    volatile uint32_t ord_h_acquired;
    volatile uint32_t ord_medium_finished;
    volatile uint32_t ord_l_medium_loops;
    volatile uint64_t ord_medium_loops;
    volatile uint32_t ord_l_pi;
    volatile uint32_t ord_l_class_fair;
    volatile uint32_t ord_l_effective;

    uint32_t pi_h_attempted;
    volatile uint32_t pi_h_acquired;
    volatile uint32_t pi_l_medium_loops;
    volatile uint32_t pi_l_policy;
    volatile uint32_t pi_l_base_priority;
    volatile uint32_t pi_l_pi_before_unlock;
    volatile uint32_t pi_l_effective_before_unlock;
    volatile uint32_t pi_l_class_rt_before_unlock;
    volatile uint64_t pi_medium_loops;

    uint32_t chain_h_attempted;
    volatile uint32_t chain_h_acquired;
    volatile uint32_t chain_l_policy;
    volatile uint32_t chain_l_base_priority;
    volatile uint32_t chain_l_pi;
    volatile uint32_t chain_l_effective;
    volatile uint32_t chain_l_medium_loops;
    volatile uint32_t chain_m_policy;
    volatile uint32_t chain_m_base_priority;
    volatile uint32_t chain_m_pi_before_m1;
    volatile uint32_t chain_m_effective_before_m1;
    volatile uint32_t chain_m_pi_after_m1;
    volatile uint32_t chain_m_effective_after_m1;
    volatile uint64_t chain_medium_loops;
};

static struct rt_mutex_test_ctx rtm_ctx;

static bool rtm_flag_ready(void *arg)
{
    volatile uint32_t *flag = arg;

    return *flag != 0U;
}

static void rtm_set_flag(void *arg)
{
    volatile uint32_t *flag = arg;

    *flag = 1U;
}

static bool rtm_never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void rtm_park(void)
{
    if (kt_wait_queue_wait(&rtm_ctx.park_wq, rtm_never_ready, NULL, 0U))
        panic("rt-mutex: parked task's condition became true");
    panic("rt-mutex: parked task returned");
}

static void rtm_wait(kt_wait_queue_t *wq, volatile uint32_t *flag,
                     const char *what)
{
    if (!kt_wait_queue_wait(wq, rtm_flag_ready, (void *)flag, RTM_TIMEOUT_TICKS))
        panic("rt-mutex: timeout waiting for %s", what);
}

static void rtm_cleanup(void)
{
    kt_task_sleep_ticks(2U);
}

/* ---- 普通 mutex：fair 持有者不会被提升 ---- */

static void rtm_ord_l_entry(void *arg)
{
    struct kt_task *cur = kt_sched_current();
    (void)arg;

    kt_mutex_lock(&rtm_ctx.ordinary_m);
    kt_wait_queue_signal_one(&rtm_ctx.ord_l_wq, rtm_set_flag,
                          (void *)&rtm_ctx.ord_l_ready);
    while (kt_atomic_load_acquire_u32(&rtm_ctx.ord_h_attempted) == 0U)
        arch_cpu_relax();

    rtm_ctx.ord_l_pi = cur->pi.priority;
    rtm_ctx.ord_l_class_fair = cur->sched.class == &kt_sched_class_fair;
    rtm_ctx.ord_l_effective = kt_task_effective_rt_prio(cur);
    rtm_ctx.ord_l_medium_loops = rtm_ctx.ord_medium_loops;
    kt_mutex_unlock(&rtm_ctx.ordinary_m);
    rtm_park();
}

static void rtm_ord_h_entry(void *arg)
{
    (void)arg;
    kt_atomic_store_release_u32(&rtm_ctx.ord_h_attempted, 1U);
    kt_mutex_lock(&rtm_ctx.ordinary_m);
    rtm_ctx.ord_h_acquired = 1U;
    kt_wait_queue_signal_one(&rtm_ctx.ord_done_wq, rtm_set_flag,
                          (void *)&rtm_ctx.ord_done);
    rtm_park();
}

static void rtm_ord_med_entry(void *arg)
{
    struct kt_cpu *cpu = this_cpu();
    uint32_t start = kt_timer_ticks_of(cpu->cpu_index);
    (void)arg;

    while (kt_timer_ticks_of(cpu->cpu_index) - start <
           RTM_ORD_MED_TICKS)
        rtm_ctx.ord_medium_loops++;
    rtm_ctx.ord_medium_finished = 1U;
    rtm_park();
}

/* ---- rt_mutex：fair 持有者继承 RT 等待者的优先级 ---- */

static void rtm_pi_l_entry(void *arg)
{
    struct kt_task *cur = kt_sched_current();
    (void)arg;

    kt_rt_mutex_lock(&rtm_ctx.pi_m);
    kt_wait_queue_signal_one(&rtm_ctx.pi_l_wq, rtm_set_flag,
                          (void *)&rtm_ctx.pi_l_ready);
    while (kt_atomic_load_acquire_u32(&rtm_ctx.pi_h_attempted) == 0U)
        arch_cpu_relax();

    rtm_ctx.pi_l_policy = cur->sched.policy;
    rtm_ctx.pi_l_base_priority = cur->sched.rt_priority;
    rtm_ctx.pi_l_pi_before_unlock = cur->pi.priority;
    rtm_ctx.pi_l_effective_before_unlock = kt_task_effective_rt_prio(cur);
    rtm_ctx.pi_l_class_rt_before_unlock =
        cur->sched.class == &kt_sched_class_rt;
    rtm_ctx.pi_l_medium_loops = rtm_ctx.pi_medium_loops;
    kt_rt_mutex_unlock(&rtm_ctx.pi_m);
    rtm_park();
}

static void rtm_pi_h_entry(void *arg)
{
    (void)arg;
    kt_atomic_store_release_u32(&rtm_ctx.pi_h_attempted, 1U);
    kt_rt_mutex_lock(&rtm_ctx.pi_m);
    rtm_ctx.pi_h_acquired = 1U;
    kt_wait_queue_signal_one(&rtm_ctx.pi_done_wq, rtm_set_flag,
                          (void *)&rtm_ctx.pi_done);
    rtm_park();
}

static void rtm_pi_med_entry(void *arg)
{
    (void)arg;
    for (;;)
        rtm_ctx.pi_medium_loops++;
}

/* ---- 两级 PI 链 ---- */

static void rtm_chain_l_entry(void *arg)
{
    struct kt_task *cur = kt_sched_current();
    (void)arg;

    kt_rt_mutex_lock(&rtm_ctx.chain_m1);
    rtm_ctx.chain_l_base_priority = cur->sched.rt_priority;
    kt_wait_queue_signal_one(&rtm_ctx.chain_l_wq, rtm_set_flag,
                          (void *)&rtm_ctx.chain_l_ready);
    while (kt_atomic_load_acquire_u32(&rtm_ctx.chain_h_attempted) == 0U)
        arch_cpu_relax();

    rtm_ctx.chain_l_policy = cur->sched.policy;
    rtm_ctx.chain_l_pi = cur->pi.priority;
    rtm_ctx.chain_l_effective = kt_task_effective_rt_prio(cur);
    rtm_ctx.chain_l_medium_loops = rtm_ctx.chain_medium_loops;
    kt_rt_mutex_unlock(&rtm_ctx.chain_m1);
    rtm_park();
}

static void rtm_chain_m_entry(void *arg)
{
    struct kt_task *cur = kt_sched_current();
    (void)arg;

    kt_rt_mutex_lock(&rtm_ctx.chain_m2);
    rtm_ctx.chain_m_base_priority = cur->sched.rt_priority;
    kt_wait_queue_signal_one(&rtm_ctx.chain_m_wq, rtm_set_flag,
                          (void *)&rtm_ctx.chain_m_ready);
    while (kt_atomic_load_acquire_u32(&rtm_ctx.chain_h_attempted) == 0U)
        arch_cpu_relax();

    rtm_ctx.chain_m_policy = cur->sched.policy;
    rtm_ctx.chain_m_pi_before_m1 = cur->pi.priority;
    rtm_ctx.chain_m_effective_before_m1 = kt_task_effective_rt_prio(cur);
    kt_rt_mutex_lock(&rtm_ctx.chain_m1);
    rtm_ctx.chain_m_pi_after_m1 = cur->pi.priority;
    rtm_ctx.chain_m_effective_after_m1 = kt_task_effective_rt_prio(cur);
    kt_rt_mutex_unlock(&rtm_ctx.chain_m1);
    kt_rt_mutex_unlock(&rtm_ctx.chain_m2);
    rtm_park();
}

static void rtm_chain_h_entry(void *arg)
{
    (void)arg;
    kt_atomic_store_release_u32(&rtm_ctx.chain_h_attempted, 1U);
    kt_rt_mutex_lock(&rtm_ctx.chain_m2);
    rtm_ctx.chain_h_acquired = 1U;
    kt_wait_queue_signal_one(&rtm_ctx.chain_done_wq, rtm_set_flag,
                          (void *)&rtm_ctx.chain_done);
    rtm_park();
}

static void rtm_chain_med_entry(void *arg)
{
    (void)arg;
    for (;;)
        rtm_ctx.chain_medium_loops++;
}

static void check_ordinary(struct rt_mutex_test_ctx *ctx)
{
    if (ctx->ordinary_m.owner != ctx->ord_h)
        panic("rt-mutex: ordinary owner is not H after unlock");
    if (ctx->ord_h_acquired == 0U || ctx->ord_medium_finished == 0U ||
        ctx->ord_l_medium_loops == 0U)
        panic("rt-mutex: ordinary inversion scenario incomplete "
              "acquired=%u medium_done=%u l_loops=%u",
              ctx->ord_h_acquired, ctx->ord_medium_finished,
              ctx->ord_l_medium_loops);
    if (ctx->ord_l_pi != 0U || ctx->ord_l_class_fair == 0U ||
        ctx->ord_l_effective != 0U)
        panic("rt-mutex: ordinary mutex unexpectedly boosted owner "
              "pi=%u fair=%u eff=%u",
              ctx->ord_l_pi, ctx->ord_l_class_fair,
              ctx->ord_l_effective);
    console_printf("rt-mutex: ordinary_inversion medium_loops=%llu "
                   "owner_medium_loops=%u\n",
                   (unsigned long long)ctx->ord_medium_loops,
                   ctx->ord_l_medium_loops);
    console_write("TEST PASS: rt-mutex-ordinary-inversion\n");
}

static void check_pi(struct rt_mutex_test_ctx *ctx)
{
    if (ctx->pi_m.owner != ctx->pi_h)
        panic("rt-mutex: PI owner is not H after unlock");
    if (ctx->pi_h_acquired == 0U)
        panic("rt-mutex: PI H did not acquire");
    if (ctx->pi_l_policy != KT_TASK_SCHED_NORMAL ||
        ctx->pi_l_base_priority != 0U)
        panic("rt-mutex: PI overwrote base policy/priority policy=%u base=%u",
              ctx->pi_l_policy, ctx->pi_l_base_priority);
    if (ctx->pi_l_pi_before_unlock != RTM_PI_H_PRIO ||
        ctx->pi_l_effective_before_unlock != RTM_PI_H_PRIO ||
        ctx->pi_l_class_rt_before_unlock == 0U)
        panic("rt-mutex: owner did not inherit high priority "
              "pi=%u eff=%u rt_class=%u",
              ctx->pi_l_pi_before_unlock,
              ctx->pi_l_effective_before_unlock,
              ctx->pi_l_class_rt_before_unlock);
    if (ctx->pi_l_medium_loops != 0U)
        panic("rt-mutex: medium ran while owner held inherited priority (%u)",
              ctx->pi_l_medium_loops);
    if (ctx->pi_l->pi.priority != 0U ||
        ctx->pi_l->sched.class != &kt_sched_class_fair)
        panic("rt-mutex: owner did not return to fair after unlock "
              "pi=%u class=%s",
              ctx->pi_l->pi.priority,
              ctx->pi_l->sched.class != NULL
                  ? ctx->pi_l->sched.class->name : "null");
    console_printf("rt-mutex: pi_owner inherited_prio=%u medium_loops=%u\n",
                   ctx->pi_l_effective_before_unlock,
                   ctx->pi_l_medium_loops);
    console_write("TEST PASS: rt-mutex-pi\n");
}

static void check_chain(struct rt_mutex_test_ctx *ctx)
{
    if (ctx->chain_m1.owner != NULL)
        panic("rt-mutex: chain m1 still owned");
    if (ctx->chain_m2.owner != ctx->chain_h)
        panic("rt-mutex: chain m2 owner is not H");
    if (ctx->chain_h_acquired == 0U)
        panic("rt-mutex: chain H did not acquire");
    if (ctx->chain_l_policy != KT_TASK_SCHED_FIFO ||
        ctx->chain_l_base_priority != RTM_CHAIN_L_PRIO)
        panic("rt-mutex: chain L policy/base wrong policy=%u base=%u",
              ctx->chain_l_policy, ctx->chain_l_base_priority);
    if (ctx->chain_l_pi != RTM_CHAIN_H_PRIO ||
        ctx->chain_l_effective != RTM_CHAIN_H_PRIO)
        panic("rt-mutex: chain L did not inherit 80 pi=%u eff=%u",
              ctx->chain_l_pi, ctx->chain_l_effective);
    if (ctx->chain_l_medium_loops != 0U)
        panic("rt-mutex: chain medium ran before L released (%u)",
              ctx->chain_l_medium_loops);
    if (ctx->chain_m_policy != KT_TASK_SCHED_FIFO ||
        ctx->chain_m_base_priority != RTM_CHAIN_M_PRIO)
        panic("rt-mutex: chain M policy/base wrong policy=%u base=%u",
              ctx->chain_m_policy, ctx->chain_m_base_priority);
    if (ctx->chain_m_pi_before_m1 != RTM_CHAIN_H_PRIO ||
        ctx->chain_m_effective_before_m1 != RTM_CHAIN_H_PRIO ||
        ctx->chain_m_pi_after_m1 != RTM_CHAIN_H_PRIO ||
        ctx->chain_m_effective_after_m1 != RTM_CHAIN_H_PRIO)
        panic("rt-mutex: chain M did not inherit 80 "
              "before=%u/%u after=%u/%u",
              ctx->chain_m_pi_before_m1,
              ctx->chain_m_effective_before_m1,
              ctx->chain_m_pi_after_m1,
              ctx->chain_m_effective_after_m1);
    if (ctx->chain_medium_loops != 0U)
        panic("rt-mutex: chain medium ran while chain was active (%llu)",
              (unsigned long long)ctx->chain_medium_loops);
    if (ctx->chain_l->pi.priority != 0U ||
        ctx->chain_m->pi.priority != 0U)
        panic("rt-mutex: chain boost did not clear L=%u M=%u",
              ctx->chain_l->pi.priority, ctx->chain_m->pi.priority);
    if (ctx->chain_l->sched.policy != KT_TASK_SCHED_FIFO ||
        ctx->chain_l->sched.rt_priority != RTM_CHAIN_L_PRIO ||
        ctx->chain_m->sched.policy != KT_TASK_SCHED_FIFO ||
        ctx->chain_m->sched.rt_priority != RTM_CHAIN_M_PRIO)
        panic("rt-mutex: chain base priority/policy was overwritten");
    console_printf("rt-mutex: pi_chain m_pi=%u l_pi=%u medium_loops=%llu\n",
                   ctx->chain_m_pi_before_m1, ctx->chain_l_pi,
                   (unsigned long long)ctx->chain_medium_loops);
    console_write("TEST PASS: rt-mutex-pi-chain\n");
}

static void rtm_controller_entry(void *arg)
{
    struct rt_mutex_test_ctx *ctx = &rtm_ctx;
    struct kt_task *controller = kt_sched_current();

    (void)arg;
    if (this_cpu()->cpu_index != 0U || controller != ctx->controller)
        panic("rt-mutex: controller is on wrong cpu/task");

    kt_wait_queue_init(&ctx->park_wq);
    kt_wait_queue_init(&ctx->ord_l_wq);
    kt_wait_queue_init(&ctx->ord_done_wq);
    kt_wait_queue_init(&ctx->pi_l_wq);
    kt_wait_queue_init(&ctx->pi_done_wq);
    kt_wait_queue_init(&ctx->chain_l_wq);
    kt_wait_queue_init(&ctx->chain_m_wq);
    kt_wait_queue_init(&ctx->chain_done_wq);
    kt_mutex_init(&ctx->ordinary_m);
    kt_rt_mutex_init(&ctx->pi_m);
    kt_rt_mutex_init(&ctx->chain_m1);
    kt_rt_mutex_init(&ctx->chain_m2);
    kt_rt_mutex_init(&ctx->probe_m);

    ctx->ord_l = kt_task_create_on(0U, rtm_ord_l_entry, NULL, "rtm-ord-l");
    ctx->ord_h = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, RTM_ORD_H_PRIO,
                                   rtm_ord_h_entry, NULL, "rtm-ord-h");
    ctx->ord_med = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO,
                                     RTM_ORD_MED_PRIO, rtm_ord_med_entry,
                                     NULL, "rtm-ord-med");
    ctx->pi_l = kt_task_create_on(0U, rtm_pi_l_entry, NULL, "rtm-pi-l");
    ctx->pi_h = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, RTM_PI_H_PRIO,
                                  rtm_pi_h_entry, NULL, "rtm-pi-h");
    ctx->pi_med = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, RTM_PI_MED_PRIO,
                                    rtm_pi_med_entry, NULL, "rtm-pi-med");
    ctx->chain_l = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO,
                                     RTM_CHAIN_L_PRIO, rtm_chain_l_entry,
                                     NULL, "rtm-ch-l");
    ctx->chain_m = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO,
                                     RTM_CHAIN_M_PRIO, rtm_chain_m_entry,
                                     NULL, "rtm-ch-m");
    ctx->chain_h = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO,
                                     RTM_CHAIN_H_PRIO, rtm_chain_h_entry,
                                     NULL, "rtm-ch-h");
    ctx->chain_med = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO,
                                       RTM_CHAIN_MED_PRIO,
                                       rtm_chain_med_entry, NULL,
                                       "rtm-ch-med");
    if (ctx->ord_l == NULL || ctx->ord_h == NULL || ctx->ord_med == NULL ||
        ctx->pi_l == NULL || ctx->pi_h == NULL || ctx->pi_med == NULL ||
        ctx->chain_l == NULL || ctx->chain_m == NULL ||
        ctx->chain_h == NULL || ctx->chain_med == NULL)
        panic("rt-mutex: task pool exhausted");

    if (kt_rt_mutex_trylock(&ctx->probe_m) == false)
        panic("rt-mutex: trylock failed on free mutex");
    if (kt_rt_mutex_trylock(&ctx->probe_m) == true)
        panic("rt-mutex: recursive trylock succeeded");
    if (kt_rt_mutex_unlock(&ctx->probe_m) == false)
        panic("rt-mutex: unlock of owned probe failed");

    /* 1. 普通 mutex 不得提升 fair 持有者。 */
    kt_sched_enqueue(ctx->ord_l);
    rtm_wait(&ctx->ord_l_wq, &ctx->ord_l_ready, "ordinary L lock");
    if (ctx->ordinary_m.owner != ctx->ord_l)
        panic("rt-mutex: ordinary L did not acquire mutex");
    if (kt_rt_mutex_unlock(&ctx->pi_m) != false)
        panic("rt-mutex: non-owner unlock unexpectedly succeeded");
    kt_sched_enqueue(ctx->ord_h);
    kt_sched_enqueue(ctx->ord_med);
    rtm_wait(&ctx->ord_done_wq, &ctx->ord_done, "ordinary H");
    check_ordinary(ctx);
    rtm_cleanup();

    /* 2. rt_mutex 将 fair 持有者提升到高于 RT 中等优先级任务。 */
    kt_sched_enqueue(ctx->pi_l);
    rtm_wait(&ctx->pi_l_wq, &ctx->pi_l_ready, "PI L lock");
    if (ctx->pi_m.owner != ctx->pi_l)
        panic("rt-mutex: PI L did not acquire mutex");
    kt_sched_enqueue(ctx->pi_h);
    kt_sched_enqueue(ctx->pi_med);
    rtm_wait(&ctx->pi_done_wq, &ctx->pi_done, "PI H");
    check_pi(ctx);
    rtm_cleanup();

    /* 3. H -> M -> L：两个持有者沿两条 rt_mutex 边依次继承。 */
    kt_sched_enqueue(ctx->chain_l);
    rtm_wait(&ctx->chain_l_wq, &ctx->chain_l_ready, "chain L lock");
    kt_sched_enqueue(ctx->chain_m);
    rtm_wait(&ctx->chain_m_wq, &ctx->chain_m_ready, "chain M lock");
    kt_sched_enqueue(ctx->chain_h);
    kt_sched_enqueue(ctx->chain_med);
    rtm_wait(&ctx->chain_done_wq, &ctx->chain_done, "chain H");
    check_chain(ctx);

    console_write("TEST PASS: rt-mutex\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_rt_mutex(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("rt-mutex selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("rt-mutex selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("rt-mutex selftest: timer/IF setup is wrong");

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   rtm_controller_entry, NULL,
                                   "rt-mutex-main");
    if (controller == NULL)
        panic("rt-mutex selftest: task pool exhausted");
    rtm_ctx.controller = controller;
    kt_sched_enqueue(controller);
    kt_sched_schedule();
    cpu_idle_loop();
}
