#ifndef TASK_LAB_SELFTEST_H
#define TASK_LAB_SELFTEST_H

#include "kt/types.h"

/*
 * 各阶段验收检查。它们打印明确的 TEST PASS 行，并在任一检查失败时触发 panic。
 * 阶段 3 的测试结束于 worker 任务上下文。
 */
void selftest_phase1a(void);
void selftest_phase2(void);
KT_NORETURN void selftest_phase3(void);
KT_NORETURN void selftest_phase4(void);
KT_NORETURN void selftest_phase5(void);
KT_NORETURN void selftest_phase6(void);
KT_NORETURN void selftest_smp(void);
KT_NORETURN void selftest_fair(void);
KT_NORETURN void selftest_affinity(void);
KT_NORETURN void selftest_balance(void);
KT_NORETURN void selftest_balance_stress(void);
KT_NORETURN void selftest_perf(void);
KT_NORETURN void selftest_rt_perf(void);
KT_NORETURN void selftest_class_coexist(void);
KT_NORETURN void selftest_rt_order(void);
KT_NORETURN void selftest_rt_wake(void);
KT_NORETURN void selftest_rt_mutex(void);
KT_NORETURN void selftest_rt_mutex_smp(void);
KT_NORETURN void selftest_task_exit(void);
KT_NORETURN void selftest_review_timeout(void);
KT_NORETURN void selftest_review_affinity(void);
KT_NORETURN void selftest_review_wait(void);
KT_NORETURN void selftest_review_timebase(void);
KT_NORETURN void selftest_review_lifecycle(void);
KT_NORETURN void selftest_review_fair(void);
KT_NORETURN void selftest_review_rt(void);
KT_NORETURN void selftest_review_races(void);
KT_NORETURN void selftest_review_core(void);
KT_NORETURN void selftest_review_units(void);
KT_NORETURN void selftest_review_api(void);
KT_NORETURN void selftest_rwlock_bench(void);
KT_NORETURN void selftest_completion(void);
KT_NORETURN void selftest_sem(void);
KT_NORETURN void selftest_rwlock(void);
KT_NORETURN void selftest_sync_multi(void);
KT_NORETURN void selftest_sync_irq(void);
KT_NORETURN void selftest_sync_migration(void);
KT_NORETURN void selftest_sync_timeout_race(void);
KT_NORETURN void selftest_rwlock_stress(void);
KT_NORETURN void selftest_rwlock_mixed_bench(void);

#endif /* TASK_LAB_SELFTEST_H */
