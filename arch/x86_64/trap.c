#include "trap.h"

#include "arch/x86_64/io.h"
#include "atomic.h"
#include "barrier.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "preempt.h"
#include "sched.h"
#include "task.h"
#include "types.h"

#define KERNEL_CODE_SELECTOR 0x10U
#define IDT_INTERRUPT_GATE   0x8EU

struct idt_gate {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} PACKED;

struct idtr {
    uint16_t limit;
    uint64_t base;
} PACKED;

_Static_assert(sizeof(struct idt_gate) == 16, "IDT gate must be 16 bytes");
_Static_assert(sizeof(struct idtr) == 10, "IDTR descriptor must be 10 bytes");
_Static_assert(offsetof(struct trap_frame, vector) == 120,
               "trap_frame layout must match exception.S");
_Static_assert(offsetof(struct trap_frame, error_code) == 128,
               "trap_frame layout must match exception.S");
_Static_assert(offsetof(struct trap_frame, rip) == 136,
               "trap_frame layout must match exception.S");
_Static_assert(sizeof(struct trap_frame) == 176,
               "trap_frame layout must match exception.S");

static struct idt_gate idt[256] ALIGNED(16);
static struct idtr idtr;

extern const uintptr_t isr_stub_table[256];

static const char *const exception_names[32] = {
    "#DE divide error",
    "#DB debug",
    "NMI",
    "#BP breakpoint",
    "#OF overflow",
    "#BR bound range",
    "#UD invalid opcode",
    "#NM device not available",
    "#DF double fault",
    "coprocessor segment overrun",
    "#TS invalid TSS",
    "#NP segment not present",
    "#SS stack-segment fault",
    "#GP general protection",
    "#PF page fault",
    "reserved",
    "#MF x87 FPU error",
    "#AC alignment check",
    "#MC machine check",
    "#XM SIMD FP exception",
    "#VE virtualization exception",
    "#CP control protection",
    "reserved",
    "reserved",
    "reserved",
    "reserved",
    "reserved",
    "reserved",
    "reserved",
    "#VC VMM communication",
    "#SX security exception",
    "reserved",
};

static void idt_set_gate(uint32_t vector, uintptr_t handler)
{
    struct idt_gate *gate = &idt[vector];

    gate->offset_low = (uint16_t)(handler & 0xFFFFU);
    gate->selector = KERNEL_CODE_SELECTOR;
    gate->ist = 0;
    gate->type_attr = IDT_INTERRUPT_GATE;
    gate->offset_mid = (uint16_t)((handler >> 16) & 0xFFFFU);
    gate->offset_high = (uint32_t)(handler >> 32);
    gate->zero = 0;
}

void idt_load(void)
{
    __asm__ volatile("lidt %0" ::"m"(idtr) : "memory");
}

void idt_init(void)
{
    for (uint32_t vector = 0; vector < 256U; vector++)
        idt_set_gate(vector, isr_stub_table[vector]);

    idtr.limit = (uint16_t)(sizeof(idt) - 1U);
    idtr.base = (uint64_t)(uintptr_t)&idt[0];
    barrier_sync();
    idt_load();

    /* Legacy 8259 PIC IRQs are not used; keep them from reaching vectors. */
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
}

static NORETURN void exception_fatal(struct trap_frame *frame)
{
    uint32_t vector = (uint32_t)frame->vector;
    const char *name = vector < 32U ? exception_names[vector] : "unknown";
    struct cpu *me = this_cpu();

    console_printf("\nEXCEPTION cpu=%u: %s (vector %u, error=0x%lx)\n",
                   me->cpu_index, name, vector, frame->error_code);
    console_printf("  rip=0x%lx cs=0x%lx rflags=0x%lx\n",
                   frame->rip, frame->cs, frame->rflags);
    console_printf("  rsp=0x%lx ss=0x%lx\n", frame->rsp, frame->ss);
    if (vector == 14U)
        console_printf("  cr2=0x%lx\n", arch_read_cr2());
    panic("fatal CPU exception");
}

static void trap_handle(struct trap_frame *frame)
{
    uint32_t vector = (uint32_t)frame->vector;
    struct cpu *me;

    if (vector == TRAP_VECTOR_TIMER) {
        me = this_cpu();
        atomic_fetch_add_u32(&me->timer_ticks, 1U);
        task_sleep_tick(); /* expire wait/sleep deadlines; never schedules */
        sched_tick();      /* charge current task's class; never schedules */
        atomic_store_release_u32(&me->need_resched, 1U);
        lapic_eoi();
        return;
    }

    if (vector == TRAP_VECTOR_IPI) {
        me = this_cpu();
        atomic_fetch_add_u32(&me->ipi_count, 1U);
        lapic_eoi();
        return;
    }

    if (vector == TRAP_VECTOR_RESCHED) {
        me = this_cpu();
        atomic_fetch_add_u32(&me->resched_ipi_count, 1U);
        atomic_store_release_u32(&me->need_resched, 1U);
        lapic_eoi();
        return;
    }

    if (vector == TRAP_VECTOR_SPURIOUS) {
        me = this_cpu();
        atomic_fetch_add_u32(&me->spurious_count, 1U);
        return; /* spurious interrupts must not be acknowledged */
    }

    if (vector < 32U) {
        if (vector == TRAP_VECTOR_BREAKPOINT) {
            me = this_cpu();
            atomic_fetch_add_u32(&me->breakpoint_count, 1U);
            console_printf("trap: breakpoint cpu=%u vector=%u rip=0x%lx\n",
                           me->cpu_index, vector, frame->rip);
            return;
        }
        exception_fatal(frame);
    }

    panic("unexpected interrupt vector=0x%x", vector);
}

void trap_dispatch(struct trap_frame *frame)
{
    struct cpu *me = this_cpu();

    me->irq_depth++;
    trap_handle(frame);
    me->irq_depth--;
}

bool in_irq_context(void)
{
    return this_cpu()->irq_depth != 0U;
}

void trap_return_check(void)
{
    struct cpu *me = this_cpu();

    if (!preemptible())
        return;
    if (atomic_load_acquire_u32(&me->need_resched) == 0U)
        return;

    me->trap_sched_count++;
    sched_schedule();
}

void trap_breakpoint_test(void)
{
    arch_breakpoint();
}
