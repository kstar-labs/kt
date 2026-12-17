#ifdef KT_SINGLE_HEADER
#include "kt.h"
#else
#include "kt/host.h"
#include "kt/kernel_port.h"
#include "kt/time_port.h"
#endif

/*
 * Link-only host stub for `make check-link` and `make check-single-header`.
 *
 * This is intentionally not a bootable host and never runs a scheduler. Its
 * purpose is to satisfy every mandatory kt_port_* and kt_host_* reference that
 * the implementation can emit. Optional services are compiled only when the
 * matching KT_CONFIG_ENABLE_* macro is enabled, so the default release build
 * proves the minimal host contract.
 */

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    (void)fmt;
    for (;;) {
    }
}

#if KT_CONFIG_ENABLE_LOG
void kt_host_log(const char *fmt, ...)
{
    (void)fmt;
}
#endif

#if KT_CONFIG_ENABLE_LATENCY
void kt_host_latency_mark_wake(struct kt_task *task)
{
    (void)task;
}

void kt_host_latency_mark_run(struct kt_task *task, uint64_t now_ns)
{
    (void)task;
    (void)now_ns;
}

void kt_host_latency_switch(void)
{
}

void kt_host_latency_tick(uint64_t now_ns)
{
    (void)now_ns;
}

void kt_host_latency_timer_irq(uint64_t latency_ns)
{
    (void)latency_ns;
}
#endif

/* The optional built-in CPU port replaces these six functions. */
#if !KT_CONFIG_ENABLE_BUILTIN_CPU_PORT
uint64_t kt_port_irq_save(void)
{
    return 0U;
}

void kt_port_irq_restore(uint64_t flags)
{
    (void)flags;
}

void kt_port_irq_enable(void)
{
}

bool kt_port_irq_enabled(void)
{
    return false;
}

bool kt_port_irq_flags_enabled(uint64_t flags)
{
    (void)flags;
    return false;
}

void kt_port_cpu_relax(void)
{
}
#endif

struct kt_cpu *kt_port_this_cpu(void)
{
    return NULL;
}

bool kt_port_in_irq_context(void)
{
    return false;
}

void kt_port_context_switch(struct kt_task *prev, struct kt_task *next)
{
    (void)prev;
    (void)next;
}

void kt_port_task_init_context(struct kt_task *task)
{
    (void)task;
}

void kt_port_send_resched_ipi(uint32_t cpu_index)
{
    (void)cpu_index;
}

void kt_port_boot_stack_bounds(uintptr_t *stack_low, uintptr_t *stack_high)
{
    *stack_low = 0U;
    *stack_high = 0U;
}

void kt_port_time_init_bsp(void)
{
}

bool kt_port_time_highres_available(void)
{
    return false;
}

uint64_t kt_port_time_now_counter(void)
{
    return 0U;
}

uint64_t kt_port_time_counter_frequency(void)
{
    return 1000000000ULL;
}

const char *kt_port_time_source(void)
{
    return "minimal-host-stub";
}

bool kt_port_time_oneshot_supported(void)
{
    return false;
}

void kt_port_timer_init_bsp(uint32_t tick_hz)
{
    (void)tick_hz;
}

void kt_port_timer_start_oneshot(void)
{
}

void kt_port_timer_start_periodic(uint32_t tick_hz)
{
    (void)tick_hz;
}

void kt_port_timer_arm_ns(uint64_t deadline_ns)
{
    (void)deadline_ns;
}

void kt_port_timer_handle_interrupt(void)
{
}
