#include "console.h"
#include "cpu.h"
#include "multiboot.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "selftest.h"
#include "string.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "trap.h"
#include "kt/types.h"

KT_NORETURN void kernel_main(uint32_t magic, uint32_t info_phys)
{
    const struct multiboot_info *mbi;
    const char *cmdline = "";

    console_init();

    /*
     * 在 console 锁能够查询 this_cpu() 之前，以及在 IDT 处理程序
     * 能够使用它之前，必须先建立 per-CPU 寻址。
     */
    cpu_init_local(0);
    console_write("\n[task-lab] x86_64 BSP: entered C\n");
    idt_init();

    /* 加载器约定：magic 在 EAX，信息指针在 EBX（由 boot.S 保存）。 */
    if (magic != MULTIBOOT_BOOTLOADER_MAGIC)
        panic("bad multiboot magic 0x%x (info=0x%x)", magic, info_phys);
    if (info_phys == 0U)
        panic("multiboot info pointer is null");

    mbi = (const struct multiboot_info *)(uintptr_t)info_phys;

    console_printf("boot: BSP reached C (magic=0x%x info=0x%x flags=0x%x)\n",
                   magic, info_phys, mbi->flags);

    if ((mbi->flags & MULTIBOOT_INFO_MEMORY) == 0U)
        panic("multiboot memory info missing (flags=0x%x)", mbi->flags);
    if (mbi->mem_upper == 0U)
        panic("multiboot mem_upper is zero");
    if (mbi->flags & MULTIBOOT_INFO_CMDLINE)
        cmdline = (const char *)(uintptr_t)mbi->cmdline;

    console_printf("boot: mem lower=%u KiB upper=%u KiB\n",
                   mbi->mem_lower, mbi->mem_upper);
    console_printf("boot: cmdline \"%s\"\n", cmdline);

    bool phase1a_selftest = str_contains(cmdline, "selftest=boot-serial");
    bool phase2_selftest = str_contains(cmdline, "selftest=task-switch");
    bool phase3_selftest = str_contains(cmdline, "selftest=sched");
    bool phase4_selftest = str_contains(cmdline, "selftest=preempt");
    bool phase5_selftest = str_contains(cmdline, "selftest=locks");
    bool phase6_selftest = str_contains(cmdline, "selftest=block");
    bool smp_selftest = str_contains(cmdline, "selftest=smp");
    bool fair_selftest = str_contains(cmdline, "selftest=fair");
    bool class_coexist_selftest =
        str_contains(cmdline, "selftest=class-coexist");
    bool affinity_selftest = str_contains(cmdline, "selftest=affinity");
    bool perf_selftest = str_contains(cmdline, "selftest=perf");
    bool rt_order_selftest = str_contains(cmdline, "selftest=rt-order");
    bool rt_wake_selftest = str_contains(cmdline, "selftest=rt-wake");
    bool rt_mutex_smp_selftest =
        str_contains(cmdline, "selftest=rt-mutex-smp");
    bool rt_mutex_selftest =
        str_contains(cmdline, "selftest=rt-mutex") && !rt_mutex_smp_selftest;
    bool rt_perf_selftest = str_contains(cmdline, "selftest=rt-perf");
    bool task_exit_selftest = str_contains(cmdline, "selftest=task-exit");
    bool review_timeout_selftest =
        str_contains(cmdline, "selftest=review-timeout");
    bool review_affinity_selftest =
        str_contains(cmdline, "selftest=review-affinity");
    bool review_wait_selftest =
        str_contains(cmdline, "selftest=review-wait");
    bool review_timebase_selftest =
        str_contains(cmdline, "selftest=review-timebase");
    bool review_lifecycle_selftest =
        str_contains(cmdline, "selftest=review-lifecycle");
    bool review_fair_selftest =
        str_contains(cmdline, "selftest=review-fair");
    bool review_rt_selftest =
        str_contains(cmdline, "selftest=review-rt");
    bool review_races_selftest =
        str_contains(cmdline, "selftest=review-races");
    bool review_core_selftest =
        str_contains(cmdline, "selftest=review-core");
    bool review_units_selftest =
        str_contains(cmdline, "selftest=review-units");
    bool review_api_selftest =
        str_contains(cmdline, "selftest=review-api");
    bool rwlock_bench_selftest =
        str_contains(cmdline, "selftest=rwlock-bench");
    bool completion_selftest =
        str_contains(cmdline, "selftest=completion");
    bool sem_selftest =
        str_contains(cmdline, "selftest=sem");
    bool rwlock_selftest =
        str_contains(cmdline, "selftest=rwlock") &&
        !str_contains(cmdline, "selftest=rwlock-bench") &&
        !str_contains(cmdline, "selftest=rwlock-stress") &&
        !str_contains(cmdline, "selftest=rwlock-mixed-bench");
    bool sync_multi_selftest =
        str_contains(cmdline, "selftest=sync-multi");
    bool sync_irq_selftest =
        str_contains(cmdline, "selftest=sync-irq");
    bool sync_migration_selftest =
        str_contains(cmdline, "selftest=sync-migration");
    bool sync_timeout_race_selftest =
        str_contains(cmdline, "selftest=sync-timeout-race");
    bool rwlock_stress_selftest =
        str_contains(cmdline, "selftest=rwlock-stress");
    bool rwlock_mixed_bench_selftest =
        str_contains(cmdline, "selftest=rwlock-mixed-bench");
    bool balance_stress_selftest =
        str_contains(cmdline, "selftest=balance-stress");
    bool balance_selftest =
        str_contains(cmdline, "selftest=balance") && !balance_stress_selftest;

    /* 阶段 2/3/4/5/6 与 fair 自测刻意限定为单 CPU。 */
    if (phase2_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("task-switch selftest requires SMP=1");
    if (phase3_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("sched selftest requires SMP=1");
    if (phase4_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("preempt selftest requires SMP=1");
    if (phase5_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("lock selftest requires SMP=1");
    if (phase6_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("wait selftest requires SMP=1");
    if (smp_selftest && KT_CONFIG_SMP_CPUS < 2U)
        panic("smp selftest requires SMP>=2");
    if (fair_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("fair selftest requires SMP=1");
    if (rt_order_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("rt-order selftest requires SMP=1");
    if (rt_mutex_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("rt-mutex selftest requires SMP=1");
    if (rt_wake_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("rt-wake selftest requires SMP=1");
    if (rt_mutex_smp_selftest && KT_CONFIG_SMP_CPUS < 3U)
        panic("rt-mutex-smp selftest requires SMP>=3");
    if (affinity_selftest && KT_CONFIG_SMP_CPUS < 2U)
        panic("affinity selftest requires SMP>=2");
    if (review_affinity_selftest && KT_CONFIG_SMP_CPUS < 2U)
        panic("review-affinity selftest requires SMP>=2");
    if (review_wait_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("review-wait selftest requires SMP=1");
    if (review_timebase_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("review-timebase selftest requires SMP=1");
    if (review_lifecycle_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("review-lifecycle selftest requires SMP>=4");
    if (review_fair_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("review-fair selftest requires SMP=1");
    if (review_rt_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("review-rt selftest requires SMP=1");
    if (review_races_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("review-races selftest requires SMP>=4");
    if (review_core_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("review-core selftest requires SMP=1");
    if (review_units_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("review-units selftest requires SMP=1");
    if (review_api_selftest && KT_CONFIG_SMP_CPUS != 1U)
        panic("review-api selftest requires SMP=1");
    if (rwlock_bench_selftest && KT_CONFIG_SMP_CPUS != 4U)
        panic("rwlock-bench selftest requires SMP=4");
    if (completion_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("completion selftest requires SMP>=4");
    if (sem_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("sem selftest requires SMP>=4");
    if (rwlock_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("rwlock selftest requires SMP>=4");
    if (sync_multi_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("sync-multi selftest requires SMP>=4");
    if (sync_irq_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("sync-irq selftest requires SMP>=4");
    if (sync_migration_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("sync-migration selftest requires SMP>=4");
    if (sync_timeout_race_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("sync-timeout-race selftest requires SMP>=4");
    if (rwlock_stress_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("rwlock-stress selftest requires SMP>=4");
    if (rwlock_mixed_bench_selftest && KT_CONFIG_SMP_CPUS != 4U)
        panic("rwlock-mixed-bench selftest requires SMP=4");
    if (balance_selftest && KT_CONFIG_SMP_CPUS != 4U)
        panic("balance selftest requires SMP=4");
    if (balance_stress_selftest && KT_CONFIG_SMP_CPUS < 4U)
        panic("balance-stress selftest requires SMP>=4");

    /*
     * 单核自测（以及仅测 CPU0 的 perf 基准）让 AP 停留在阶段 1a 的
     * 直接 idle 循环中。正常多核启动与 SMP 桥接会在每个 AP 报告
     * 上线前，为其启动调度器、idle 任务和 LAPIC 定时器。
     */
    bool single_cpu_selftest = phase1a_selftest || phase2_selftest ||
                               phase3_selftest || phase4_selftest ||
                               phase5_selftest || phase6_selftest ||
                               fair_selftest || perf_selftest ||
                               rt_order_selftest || rt_mutex_selftest ||
                               rt_wake_selftest || rt_perf_selftest ||
                               review_api_selftest;
    smp_set_ap_scheduler(!single_cpu_selftest || smp_selftest);

    cpu_init_bsp();
    smp_start_secondaries();

    if (smp_selftest)
        selftest_smp();

    if (affinity_selftest)
        selftest_affinity();

    if (balance_stress_selftest)
        selftest_balance_stress();

    if (balance_selftest)
        selftest_balance();

    if (perf_selftest)
        selftest_perf();

    if (rt_perf_selftest)
        selftest_rt_perf();

    if (rt_order_selftest)
        selftest_rt_order();

    if (class_coexist_selftest)
        selftest_class_coexist();

    if (rt_wake_selftest)
        selftest_rt_wake();

    if (rt_mutex_selftest)
        selftest_rt_mutex();

    if (rt_mutex_smp_selftest)
        selftest_rt_mutex_smp();

    if (task_exit_selftest)
        selftest_task_exit();

    if (review_timeout_selftest)
        selftest_review_timeout();

    if (review_affinity_selftest)
        selftest_review_affinity();

    if (review_wait_selftest)
        selftest_review_wait();

    if (review_timebase_selftest)
        selftest_review_timebase();

    if (review_lifecycle_selftest)
        selftest_review_lifecycle();

    if (review_fair_selftest)
        selftest_review_fair();

    if (review_rt_selftest)
        selftest_review_rt();

    if (review_races_selftest)
        selftest_review_races();

    if (review_core_selftest)
        selftest_review_core();

    if (review_units_selftest)
        selftest_review_units();

    if (review_api_selftest)
        selftest_review_api();

    if (rwlock_bench_selftest)
        selftest_rwlock_bench();

    if (completion_selftest)
        selftest_completion();

    if (sem_selftest)
        selftest_sem();

    if (rwlock_selftest)
        selftest_rwlock();

    if (sync_multi_selftest)
        selftest_sync_multi();

    if (sync_irq_selftest)
        selftest_sync_irq();

    if (sync_migration_selftest)
        selftest_sync_migration();

    if (sync_timeout_race_selftest)
        selftest_sync_timeout_race();

    if (rwlock_stress_selftest)
        selftest_rwlock_stress();

    if (rwlock_mixed_bench_selftest)
        selftest_rwlock_mixed_bench();

    if (fair_selftest)
        selftest_fair();

    if (phase6_selftest)
        selftest_phase6();

    if (phase5_selftest)
        selftest_phase5();

    if (phase4_selftest)
        selftest_phase4();

    if (phase3_selftest)
        selftest_phase3();

    if (phase2_selftest) {
        selftest_phase2();
        platform_exit(PLATFORM_EXIT_PASS);
    }

    if (phase1a_selftest) {
        /* 所有 AP 上线后，BSP 运行阶段 1a 验收检查。 */
        selftest_phase1a();

        /*
         * 只有在上述加载器约定检查通过、且串口 console 已经
         * 输出启动记录之后，才打印 PASS 行。
         */
        console_write("TEST PASS: boot-serial\n");
        platform_exit(PLATFORM_EXIT_PASS);
    }

    /*
     * 正常 BSP idle 路径：CPU0 的启动任务成为调度器的每核 idle
     * 任务，LAPIC 定时器启动，在没有可运行任务时由 idle 循环
     * 占有 CPU。AP 已经在 cpu_ap_entry() 中拥有各自的调度器、
     * AP idle 任务和 LAPIC 定时器。
     */
    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    console_write("idle: no selftest requested; entering idle loop\n");
    cpu_idle_loop();
}
