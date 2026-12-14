#ifndef TASK_LAB_AP_BOOT_H
#define TASK_LAB_AP_BOOT_H

#include "types.h"

/*
 * Architecture-provided AP bootstrap:
 *   arch_ap_prepare()               copy the trampoline to low memory
 *   arch_ap_start(index, stack_top) write the mailbox and send INIT/SIPI
 *
 * The caller (the BSP) is responsible for waiting until cpus[index].online
 * becomes true before starting the next AP.
 */
void arch_ap_prepare(void);
void arch_ap_start(uint32_t cpu_index, uintptr_t stack_top);

#endif /* TASK_LAB_AP_BOOT_H */
