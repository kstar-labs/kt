#include "latency.h"

#include "cpu.h"
#include "kt/task.h"
#include "kt/time.h"
#include "kt/host.h"
#include "kt/types.h"

static inline struct latency_stats *latency_stats_current(void)
{
    return &host_this_cpu()->latency;
}

void latency_reset_current(void)
{
    struct latency_stats *stats = latency_stats_current();

    *stats = (struct latency_stats){ 0 };
}

const struct latency_stats *latency_current_stats(void)
{
    return latency_stats_current();
}

void latency_mark_wake(struct kt_task *task)
{
    uint64_t now;

    if (task == NULL)
        return;
    now = kt_time_now_ns();
    if (now != 0U)
        task->timing.wake_ns = now;
}

void latency_mark_run(struct kt_task *task, uint64_t now_ns)
{
    struct latency_stats *stats;
    uint64_t delta;

    if (task == NULL || task->timing.wake_ns == 0U)
        return;

    delta = now_ns >= task->timing.wake_ns ? now_ns - task->timing.wake_ns : 0U;
    task->timing.wake_ns = 0U;
    stats = latency_stats_current();

    if (stats->wake_count == 0U || delta < stats->wake_min_ns)
        stats->wake_min_ns = delta;
    if (delta > stats->wake_max_ns)
        stats->wake_max_ns = delta;
    stats->wake_sum_ns += delta;
    stats->wake_last_ns = delta;
    stats->wake_count++;
}

void latency_tick(uint64_t now_ns)
{
    struct latency_stats *stats = latency_stats_current();
    uint64_t gap;

    if (stats->last_tick_ns != 0U && now_ns >= stats->last_tick_ns) {
        gap = now_ns - stats->last_tick_ns;
        if (stats->tick_count == 0U || gap < stats->tick_gap_min_ns)
            stats->tick_gap_min_ns = gap;
        if (gap > stats->tick_gap_max_ns)
            stats->tick_gap_max_ns = gap;
        stats->tick_gap_sum_ns += gap;
        stats->tick_gap_last_ns = gap;
        stats->tick_count++;
    }
    stats->last_tick_ns = now_ns;
}

void latency_timer_irq(uint64_t latency_ns)
{
    struct latency_stats *stats = latency_stats_current();

    if (stats->timer_irq_count == 0U ||
        latency_ns < stats->timer_irq_min_ns)
        stats->timer_irq_min_ns = latency_ns;
    if (latency_ns > stats->timer_irq_max_ns)
        stats->timer_irq_max_ns = latency_ns;
    stats->timer_irq_sum_ns += latency_ns;
    stats->timer_irq_last_ns = latency_ns;
    stats->timer_irq_count++;
}

void latency_switch(void)
{
    latency_stats_current()->switches++;
}


#if KT_CONFIG_ENABLE_LATENCY
void kt_host_latency_mark_wake(struct kt_task *task)
{
    latency_mark_wake(task);
}

void kt_host_latency_mark_run(struct kt_task *task, uint64_t now_ns)
{
    latency_mark_run(task, now_ns);
}

void kt_host_latency_switch(void)
{
    latency_switch();
}

void kt_host_latency_tick(uint64_t now_ns)
{
    latency_tick(now_ns);
}

void kt_host_latency_timer_irq(uint64_t latency_ns)
{
    latency_timer_irq(latency_ns);
}
#endif
