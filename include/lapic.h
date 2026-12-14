#ifndef TASK_LAB_LAPIC_H
#define TASK_LAB_LAPIC_H

#include "types.h"

/*
 * Local APIC in xAPIC (MMIO) mode.
 *
 * lapic_init() must be called on each CPU after its IDT is loaded and
 * before interrupts are enabled.  It enables the APIC, masks the LVT
 * sources we do not use yet, and sets the spurious vector.
 */
void lapic_init(void);
uint32_t lapic_id(void);
bool lapic_timer_masked(void);
void lapic_eoi(void);
void lapic_send_ipi(uint32_t apic_id, uint8_t vector);
void lapic_send_init(uint32_t apic_id);
void lapic_send_sipi(uint32_t apic_id, uint8_t vector);

#endif /* TASK_LAB_LAPIC_H */
