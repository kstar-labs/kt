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
 * Calibrate the LAPIC timer once on the BSP, before APs are started.  The
 * measured ticks/interrupt value is shared by all CPUs (same LAPIC timer
 * frequency); APs must not use the PIT concurrently with BSP startup.
 */
void lapic_timer_calibrate(uint32_t hz);

/*
 * Start this CPU's LAPIC timer in periodic mode at `hz` using the calibrated
 * ticks/interrupt.  Requires IF=0 and a prior BSP calibration; leaves the
 * timer unmasked.
 */
void lapic_timer_start(uint8_t vector, uint32_t hz);

/*
 * TSC-deadline one-shot mode.  Start clears the current deadline and puts
 * the LVT timer in TSC-deadline mode; arm writes an absolute TSC deadline.
 * Requires IF=0 and CPUID.01H:ECX.TSC_Deadline support.
 */
void lapic_timer_start_oneshot(uint8_t vector);
void lapic_timer_arm_tsc(uint64_t deadline_tsc);
void lapic_eoi(void);
void lapic_send_ipi(uint32_t apic_id, uint8_t vector);
void lapic_send_init(uint32_t apic_id);
void lapic_send_sipi(uint32_t apic_id, uint8_t vector);

#endif /* TASK_LAB_LAPIC_H */
