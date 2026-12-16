#ifndef TASK_LAB_MULTIBOOT_H
#define TASK_LAB_MULTIBOOT_H

#include "kt/types.h"

/*
 * Multiboot1 信息结构（bootloader 在 EBX 中传入它的物理地址）。
 * 所有指针都是物理地址；本内核以恒等映射运行，因此可以直接使用。
 *
 * 这里与 Multiboot1 规范的布局保持一致。只有在实际使用对应特性时
 * 才扩展或读取字段；不要悄悄依赖未指定的字段。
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
    uint32_t mem_lower;       /* 1 MiB 以下的 KiB 数 */
    uint32_t mem_upper;       /* 1 MiB 以上的 KiB 数 */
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
} KT_PACKED;

#endif /* TASK_LAB_MULTIBOOT_H */
