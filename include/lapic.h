#ifndef TASK_LAB_LAPIC_H
#define TASK_LAB_LAPIC_H

#include "types.h"

/*
 * Local APIC in xAPIC (MMIO) mode.
 *
 * lapic_init() must be called on each CPU after its IDT is loaded and
 * before interrupts are enabled.  It enables the APIC, masks the LVT
 * sources, and sets the spurious vector.  lapic_timer_start() explicitly
 * unmasks and starts the timer when the phase 4 timer is enabled.
 */
void lapic_init(void);
uint32_t lapic_id(void);
bool lapic_timer_masked(void);

/*
 * Calibrate and start this CPU's LAPIC timer in periodic mode at `hz`.
 * Requires IF=0 (the PIT calibration is a busy wait) and leaves the timer
 * unmasked.  The BSP starts it only after the scheduler is initialized.
 */
void lapic_timer_start(uint8_t vector, uint32_t hz);
void lapic_eoi(void);
void lapic_send_ipi(uint32_t apic_id, uint8_t vector);
void lapic_send_init(uint32_t apic_id);
void lapic_send_sipi(uint32_t apic_id, uint8_t vector);

#endif /* TASK_LAB_LAPIC_H */
