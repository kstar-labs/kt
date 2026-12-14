#ifndef TASK_LAB_MULTIBOOT_H
#define TASK_LAB_MULTIBOOT_H

#include "types.h"

/*
 * Multiboot1 information structure (the boot loader passes a physical
 * pointer to it in EBX).  All pointers are physical addresses; this kernel
 * runs identity-mapped, so they can be used directly.
 *
 * This mirrors the Multiboot1 spec layout.  Extend/consume fields only when
 * the matching feature is actually used; do not silently rely on
 * unspecified fields.
 */
#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002U

#define MULTIBOOT_INFO_MEMORY    (1U << 0)
#define MULTIBOOT_INFO_BOOTDEV   (1U << 1)
#define MULTIBOOT_INFO_CMDLINE   (1U << 2)
#define MULTIBOOT_INFO_MODS      (1U << 3)
#define MULTIBOOT_INFO_AOUT_SYMS (1U << 4)
#define MULTIBOOT_INFO_ELF_SHDR  (1U << 5)
#define MULTIBOOT_INFO_MEM_MAP   (1U << 6)

struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower;       /* KiB below 1 MiB */
    uint32_t mem_upper;       /* KiB above 1 MiB */
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;
} PACKED;

#endif /* TASK_LAB_MULTIBOOT_H */
