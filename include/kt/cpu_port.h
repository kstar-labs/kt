#ifndef KT_CPU_PORT_H
#define KT_CPU_PORT_H

#include "kt/config.h"
#include "kt/types.h"

/*
 * 可选的内置本地 CPU port。
 *
 * KT_CONFIG_ENABLE_BUILTIN_CPU_PORT=1 时使用 x86_64（ring 0）、AArch64
 * （EL1/EL2）或 RISC-V64（Zicsr）的 inline 实现。保持 0 则由宿主实现这六个
 * kt_port_* 函数，以覆盖内置实现（例如 GIC priority masking、IRQ tracing）。
 *
 * RISC-V 的 S/M mode 不自动猜测：必须且只能定义
 * KT_CONFIG_RISCV_SMODE / KT_CONFIG_RISCV_MMODE 之一。
 */

#if KT_CONFIG_ENABLE_BUILTIN_CPU_PORT

#if defined(__x86_64__)

static inline uint64_t kt_port_irq_save(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static inline void kt_port_irq_restore(uint64_t flags)
{
    __asm__ volatile("pushq %0; popfq" :: "r"(flags) : "memory", "cc");
}

static inline void kt_port_irq_enable(void)
{
    __asm__ volatile("sti" ::: "memory");
}

static inline bool kt_port_irq_enabled(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq; popq %0" : "=r"(flags) :: "memory");
    return (flags & (1ULL << 9)) != 0U;
}

static inline bool kt_port_irq_flags_enabled(uint64_t flags)
{
    return (flags & (1ULL << 9)) != 0U;
}

static inline void kt_port_cpu_relax(void)
{
    __asm__ volatile("pause" ::: "memory");
}

#elif defined(__aarch64__)

static inline uint64_t kt_port_irq_save(void)
{
    uint64_t flags;

    __asm__ volatile("mrs %0, daif\n\t"
                     "msr daifset, #2"
                     : "=r"(flags) :: "memory");
    return flags;
}

static inline void kt_port_irq_restore(uint64_t flags)
{
    __asm__ volatile("msr daif, %0" :: "r"(flags) : "memory");
}

static inline void kt_port_irq_enable(void)
{
    __asm__ volatile("msr daifclr, #2" ::: "memory");
}

static inline bool kt_port_irq_enabled(void)
{
    uint64_t flags;

    __asm__ volatile("mrs %0, daif" : "=r"(flags));
    return (flags & 0x80ULL) == 0ULL;
}

static inline bool kt_port_irq_flags_enabled(uint64_t flags)
{
    return (flags & 0x80ULL) == 0ULL;
}

static inline void kt_port_cpu_relax(void)
{
    __asm__ volatile("yield" ::: "memory");
}

#elif defined(__riscv) && (__riscv_xlen == 64)

#if defined(KT_CONFIG_RISCV_SMODE) && defined(KT_CONFIG_RISCV_MMODE)
#error "kt: define only one of KT_CONFIG_RISCV_SMODE / KT_CONFIG_RISCV_MMODE"
#elif !defined(KT_CONFIG_RISCV_SMODE) && !defined(KT_CONFIG_RISCV_MMODE)
#error "kt: RISC-V built-in CPU port requires KT_CONFIG_RISCV_SMODE or KT_CONFIG_RISCV_MMODE"
#endif

#if defined(KT_CONFIG_RISCV_SMODE)
#define KT_CPU_PORT_RISCV_CSR "sstatus"
#define KT_CPU_PORT_RISCV_IE_MASK 2ULL
#define KT_CPU_PORT_RISCV_IE_IMM "2"
#else
#define KT_CPU_PORT_RISCV_CSR "mstatus"
#define KT_CPU_PORT_RISCV_IE_MASK 8ULL
#define KT_CPU_PORT_RISCV_IE_IMM "8"
#endif

static inline uint64_t kt_port_irq_save(void)
{
    uint64_t flags;

    __asm__ volatile("csrr %0, " KT_CPU_PORT_RISCV_CSR "\n\t"
                     "csrci " KT_CPU_PORT_RISCV_CSR ", " KT_CPU_PORT_RISCV_IE_IMM
                     : "=r"(flags) :: "memory");
    return flags;
}

static inline void kt_port_irq_restore(uint64_t flags)
{
    /* 只恢复中断使能位；sstatus/mstatus 还保存其他状态。 */
    if ((flags & KT_CPU_PORT_RISCV_IE_MASK) != 0ULL)
        __asm__ volatile("csrsi " KT_CPU_PORT_RISCV_CSR ", " KT_CPU_PORT_RISCV_IE_IMM ::: "memory");
    else
        __asm__ volatile("csrci " KT_CPU_PORT_RISCV_CSR ", " KT_CPU_PORT_RISCV_IE_IMM ::: "memory");
}

static inline void kt_port_irq_enable(void)
{
    __asm__ volatile("csrsi " KT_CPU_PORT_RISCV_CSR ", " KT_CPU_PORT_RISCV_IE_IMM ::: "memory");
}

static inline bool kt_port_irq_enabled(void)
{
    uint64_t flags;

    __asm__ volatile("csrr %0, " KT_CPU_PORT_RISCV_CSR : "=r"(flags));
    return (flags & KT_CPU_PORT_RISCV_IE_MASK) != 0ULL;
}

static inline bool kt_port_irq_flags_enabled(uint64_t flags)
{
    return (flags & KT_CPU_PORT_RISCV_IE_MASK) != 0ULL;
}

static inline void kt_port_cpu_relax(void)
{
    __asm__ volatile("nop" ::: "memory");
}

#undef KT_CPU_PORT_RISCV_CSR
#undef KT_CPU_PORT_RISCV_IE_MASK
#undef KT_CPU_PORT_RISCV_IE_IMM

#else
#error "kt: no built-in CPU port for this target; set KT_CONFIG_ENABLE_BUILTIN_CPU_PORT=0 and provide kt_port_irq_*/kt_port_cpu_relax()"
#endif

#else /* !KT_CONFIG_ENABLE_BUILTIN_CPU_PORT */

uint64_t kt_port_irq_save(void);
void kt_port_irq_restore(uint64_t flags);
void kt_port_irq_enable(void);
bool kt_port_irq_enabled(void);
bool kt_port_irq_flags_enabled(uint64_t flags);
void kt_port_cpu_relax(void);

#endif /* KT_CONFIG_ENABLE_BUILTIN_CPU_PORT */

#endif /* KT_CPU_PORT_H */
