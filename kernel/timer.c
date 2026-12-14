#include "timer.h"

#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "trap.h"
#include "types.h"

void timer_start(void)
{
    struct cpu *cpu = this_cpu();

    if (cpu->current == NULL || cpu->idle_task == NULL)
        panic("timer_start: scheduler is not initialized");
    if (arch_irq_enabled())
        panic("timer_start: interrupts must be disabled");

    lapic_timer_start((uint8_t)TRAP_VECTOR_TIMER, TIMER_TICK_HZ);
}
