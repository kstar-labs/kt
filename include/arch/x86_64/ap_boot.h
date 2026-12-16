#ifndef TASK_LAB_ARCH_X86_64_AP_BOOT_H
#define TASK_LAB_ARCH_X86_64_AP_BOOT_H

/*
 * 固定的低端内存引导窗口。QEMU 的 Multiboot 信息从 0x9000 开始，
 * 因此加载器把控制权交给内核之后，0x7000..0x7FFF 是空闲的。
 * 这个 4 KiB 页面存放复制来的 trampoline、临时实模式栈，以及当前
 * 正在启动的 AP 的 mailbox。
 */
#define AP_TRAMPOLINE_PHYS        0x00007000
#define AP_TRAMPOLINE_VECTOR      (AP_TRAMPOLINE_PHYS >> 12)
#define AP_TRAMPOLINE_MAX_SIZE    0x00001000
#define AP_BOOT_MAILBOX_PHYS      0x00007F00

#define AP_BOOT_MAILBOX_STACK_TOP_OFF 0
#define AP_BOOT_MAILBOX_CPU_INDEX_OFF 8

#ifndef __ASSEMBLER__

#include "kt/types.h"

struct ap_boot_mailbox {
    uint64_t stack_top;
    uint32_t cpu_index;
} KT_PACKED;

KT_STATIC_ASSERT(offsetof(struct ap_boot_mailbox, stack_top) ==
                   AP_BOOT_MAILBOX_STACK_TOP_OFF,
               "mailbox stack_top offset");
KT_STATIC_ASSERT(offsetof(struct ap_boot_mailbox, cpu_index) ==
                   AP_BOOT_MAILBOX_CPU_INDEX_OFF,
               "mailbox cpu_index offset");

#endif /* __ASSEMBLER__ */

#endif /* TASK_LAB_ARCH_X86_64_AP_BOOT_H */
