#ifndef TASK_LAB_ARCH_X86_64_AP_BOOT_H
#define TASK_LAB_ARCH_X86_64_AP_BOOT_H

/*
 * Fixed low-memory bootstrap window.  QEMU's Multiboot info starts at
 * 0x9000, so 0x7000..0x7FFF is free after the loader has handed control to
 * the kernel.  The 4 KiB page holds the copied trampoline, a temporary
 * real-mode stack, and the mailbox for the AP currently being started.
 */
#define AP_TRAMPOLINE_PHYS        0x00007000
#define AP_TRAMPOLINE_VECTOR      (AP_TRAMPOLINE_PHYS >> 12)
#define AP_TRAMPOLINE_MAX_SIZE    0x00001000
#define AP_BOOT_MAILBOX_PHYS      0x00007F00

#define AP_BOOT_MAILBOX_STACK_TOP_OFF 0
#define AP_BOOT_MAILBOX_CPU_INDEX_OFF 8

#ifndef __ASSEMBLER__

#include "types.h"

struct ap_boot_mailbox {
    uint64_t stack_top;
    uint32_t cpu_index;
} PACKED;

_Static_assert(offsetof(struct ap_boot_mailbox, stack_top) ==
                   AP_BOOT_MAILBOX_STACK_TOP_OFF,
               "mailbox stack_top offset");
_Static_assert(offsetof(struct ap_boot_mailbox, cpu_index) ==
                   AP_BOOT_MAILBOX_CPU_INDEX_OFF,
               "mailbox cpu_index offset");

#endif /* __ASSEMBLER__ */

#endif /* TASK_LAB_ARCH_X86_64_AP_BOOT_H */
