#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "hrtimer.h"
#include "lapic.h"
#include "latency.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "sched_class.h"
#include "task.h"
#include "time.h"
#include "timer.h"
#include "types.h"

/*
 * Baseline (pre-RT) performance observation.
 *
 * The test itself is a fair task pinned to CPU0.  A fair CPU0 hog runs while
 * the task performs absolute 1ms sleeps through the TSC-deadline hrtimer
 * path.  This is the "before RT" baseline: total wake latency, timer IRQ
 * latency, tick gap, wake->run and context-switch counters are all recorded
 * by the always-on observation path.
 */
#define PERF_PERIOD_NS 1000000ULL
#define PERF_WARMUP 100U
#define PERF_CYCLES 2000U

struct perf_ctx {
    struct task *main;
    struct task *hog;
    volatile uint64_t hog_iters;
    uint32_t hog_started;
};

static struct perf_ctx perf_ctx;
static uint32_t perf_lat[PERF_CYCLES];
static uint32_t perf_irq_lat[PERF_CYCLES];
static uint32_t perf_samples;
static uint32_t perf_irq_samples;
static uint64_t perf_sum;
static uint64_t perf_min;
static uint64_t perf_max;
static uint64_t perf_irq_sum;
static uint64_t perf_irq_min;
static uint64_t perf_irq_max;
static uint32_t perf_overruns;
static uint32_t perf_early;
static bool perf_rt_mode;

static const char *perf_prefix(void)
{
    return perf_rt_mode ? "rt-perf" : "perf";
}

static const char *perf_class_label(void)
{
    return perf_rt_mode ? "rt-fifo" : "fair";
}

static void perf_hog_entry(void *arg)
{
    struct perf_ctx *ctx = arg;

    atomic_store_release_u32(&ctx->hog_started, 1U);
    for (;;)
        ctx->hog_iters++;
}

static void perf_record(uint32_t *samples, uint32_t *count, uint64_t *sum,
                        uint64_t *min, uint64_t *max, uint64_t value)
{
    uint32_t v = value > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)value;

    if (*count < PERF_CYCLES)
        samples[(*count)++] = v;
    *sum += v;
    if (*min > v)
        *min = v;
    if (*max < v)
        *max = v;
}

static void perf_sort(uint32_t *a, uint32_t n)
{
    for (uint32_t i = 1U; i < n; i++) {
        uint32_t value = a[i];
        uint32_t j = i;

        while (j > 0U && a[j - 1U] > value) {
            a[j] = a[j - 1U];
            j--;
        }
        a[j] = value;
    }
}

static uint32_t perf_percentile(const uint32_t *a, uint32_t n,
                                uint32_t permille)
{
    uint32_t idx;

    if (n == 0U)
        return 0U;
    idx = (uint32_t)(((uint64_t)n * permille) / 1000ULL);
    if (idx >= n)
        idx = n - 1U;
    return a[idx];
}

static void perf_main_entry(void *arg)
{
    struct perf_ctx *ctx = arg;
    struct cpu *cpu = this_cpu();
    struct task *cur = sched_current();
    const struct latency_stats *ls;
    uint64_t next;
    uint64_t hog_iters;
    uint64_t now;
    uint64_t lat;
    uint64_t irq_lat;

    if (cpu->cpu_index != 0U || cur != ctx->main)
        panic("perf: main is on the wrong cpu/task");
    if (!time_highres_available())
        panic("perf: high-resolution TSC timebase is unavailable");
    if (!hrtimer_available() || !timer_oneshot_enabled())
        panic("perf: TSC-deadline one-shot timer is unavailable");
    if (perf_rt_mode) {
        if (cur->sched.class != &sched_class_rt ||
            cur->sched.policy != TASK_SCHED_FIFO ||
            cur->sched.rt_priority != 80U)
            panic("perf: main is not an RT FIFO priority-80 task");
    } else if (cur->sched.class != &sched_class_fair) {
        panic("perf: main is not a fair task");
    }

    console_printf("perf: clock tsc_mhz=%llu source=%s timer=tsc-deadline\n",
                   (unsigned long long)(time_tsc_frequency() / 1000000ULL),
                   time_source());
    console_printf("TEST PASS: %s-clock\n", perf_prefix());

    perf_samples = 0U;
    perf_irq_samples = 0U;
    perf_sum = 0U;
    perf_min = ~(uint64_t)0U;
    perf_max = 0U;
    perf_irq_sum = 0U;
    perf_irq_min = ~(uint64_t)0U;
    perf_irq_max = 0U;
    perf_overruns = 0U;
    perf_early = 0U;
    ctx->hog_iters = 0U;
    ctx->hog_started = 0U;

    ctx->hog = task_create_on(0U, perf_hog_entry, ctx, "perf-hog");
    if (ctx->hog == NULL)
        panic("perf: task pool exhausted");
    sched_enqueue(ctx->hog);

    /*
     * Ensure the fair hog really gets CPU time before measuring.  A fair
     * main can yield to an equal-class hog; an RT main would immediately
     * select itself again, so it must sleep (hrtimer) while the hog runs.
     */
    if (perf_rt_mode) {
        task_sleep_until_ns(time_now_ns() + 2ULL * PERF_PERIOD_NS);
    } else {
        while (atomic_load_acquire_u32(&ctx->hog_started) == 0U)
            sched_yield();
    }
    if (atomic_load_acquire_u32(&ctx->hog_started) == 0U)
        panic("perf: hog never got CPU time");

    next = time_now_ns() + PERF_PERIOD_NS;
    for (uint32_t i = 0U; i < PERF_WARMUP; i++) {
        task_sleep_until_ns(next);
        now = time_now_ns();
        next += PERF_PERIOD_NS;
        if (now > next)
            next = now + PERF_PERIOD_NS;
    }

    /* Counters below describe the measured 2000 cycles only. */
    latency_reset_current();

    for (uint32_t i = 0U; i < PERF_CYCLES; i++) {
        task_sleep_until_ns(next);
        now = time_now_ns();
        lat = now >= next ? now - next : 0U;
        if (now < next)
            perf_early++;
        perf_record(perf_lat, &perf_samples, &perf_sum, &perf_min,
                    &perf_max, lat);

        if (now >= next) {
            irq_lat = cur->timing.timer_irq_latency_ns;
            perf_record(perf_irq_lat, &perf_irq_samples, &perf_irq_sum,
                        &perf_irq_min, &perf_irq_max, irq_lat);
        }

        next += PERF_PERIOD_NS;
        if (now > next) {
            perf_overruns++;
            next = now + PERF_PERIOD_NS;
        }
    }

    hog_iters = ctx->hog_iters;
    ls = latency_current_stats();
    perf_sort(perf_lat, perf_samples);
    perf_sort(perf_irq_lat, perf_irq_samples);

    if (perf_samples != PERF_CYCLES)
        panic("perf: sample count=%u", perf_samples);
    if (perf_irq_samples != PERF_CYCLES)
        panic("perf: timer IRQ samples=%u", perf_irq_samples);
    if (hog_iters == 0U)
        panic("perf: hog never ran");
    if (!task_check_canary(cur) || !task_check_canary(ctx->hog))
        panic("perf: stack canary corrupted");
    if (ls->wake_count == 0U || ls->tick_count == 0U ||
        ls->switches == 0U)
        panic("perf: observation counters are empty");

    console_printf("perf: class=%s period=%llu warmup=%u samples=%u "
                   "min=%llu avg=%llu p50=%llu p99=%llu p999=%llu max=%llu "
                   "overruns=%u early=%u hog_iters=%llu\n",
                   perf_class_label(),
                   (unsigned long long)PERF_PERIOD_NS, PERF_WARMUP,
                   perf_samples, (unsigned long long)perf_min,
                   (unsigned long long)(perf_samples == 0U
                                            ? 0U
                                            : perf_sum / perf_samples),
                   (unsigned long long)perf_percentile(perf_lat,
                                                       perf_samples, 500U),
                   (unsigned long long)perf_percentile(perf_lat,
                                                       perf_samples, 990U),
                   (unsigned long long)perf_percentile(perf_lat,
                                                       perf_samples, 999U),
                   (unsigned long long)perf_max, perf_overruns, perf_early,
                   (unsigned long long)hog_iters);
    console_printf("perf: timerirq samples=%u min=%llu avg=%llu p99=%llu "
                   "max=%llu\n", perf_irq_samples,
                   (unsigned long long)perf_irq_min,
                   (unsigned long long)(perf_irq_samples == 0U
                                            ? 0U
                                            : perf_irq_sum /
                                                  perf_irq_samples),
                   (unsigned long long)perf_percentile(perf_irq_lat,
                                                       perf_irq_samples,
                                                       990U),
                   (unsigned long long)perf_irq_max);
    console_printf("perf: observe wake_n=%llu wake_min=%llu wake_avg=%llu "
                   "wake_max=%llu tick_n=%llu tick_avg=%llu tick_max=%llu "
                   "switches=%llu\n",
                   (unsigned long long)ls->wake_count,
                   (unsigned long long)ls->wake_min_ns,
                   (unsigned long long)(ls->wake_count == 0U
                                            ? 0U
                                            : ls->wake_sum_ns /
                                                  ls->wake_count),
                   (unsigned long long)ls->wake_max_ns,
                   (unsigned long long)ls->tick_count,
                   (unsigned long long)(ls->tick_count == 0U
                                            ? 0U
                                            : ls->tick_gap_sum_ns /
                                                  ls->tick_count),
                   (unsigned long long)ls->tick_gap_max_ns,
                   (unsigned long long)ls->switches);

    console_printf("TEST PASS: %s-timerlat\n", perf_prefix());
    console_printf("TEST PASS: %s\n", perf_prefix());
    platform_exit(PLATFORM_EXIT_PASS);
}

static NORETURN void perf_run(bool rt_mode)
{
    struct task *main_task;

    if (arch_irq_enabled())
        panic("perf selftest requires a quiescent setup");

    perf_rt_mode = rt_mode;
    task_init_boot();
    sched_init(&task_boot);
    timer_start();

    if (task_boot.sched.class != &sched_class_idle)
        panic("perf selftest: boot/idle class is wrong");
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("perf selftest: timer/IF setup is wrong");

    if (rt_mode)
        main_task = task_create_rt_on(0U, TASK_SCHED_FIFO, 80U,
                                      perf_main_entry, &perf_ctx,
                                      "rt-perf-main");
    else
        main_task = task_create(perf_main_entry, &perf_ctx, "perf-main");
    if (main_task == NULL)
        panic("perf selftest: task pool exhausted");
    perf_ctx.main = main_task;
    perf_ctx.hog = NULL;
    sched_enqueue(main_task);

    sched_schedule();
    cpu_idle_loop();
}

NORETURN void selftest_perf(void)
{
    perf_run(false);
}

NORETURN void selftest_rt_perf(void)
{
    perf_run(true);
}
