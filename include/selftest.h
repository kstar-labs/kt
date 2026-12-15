#ifndef TASK_LAB_SELFTEST_H
#define TASK_LAB_SELFTEST_H

#include "types.h"

/*
 * 各阶段验收检查。它们打印明确的 TEST PASS 行，并在任一检查失败时触发 panic。
 * 阶段 3 的测试结束于 worker 任务上下文。
 */
void selftest_phase1a(void);
void selftest_phase2(void);
NORETURN void selftest_phase3(void);
NORETURN void selftest_phase4(void);
NORETURN void selftest_phase5(void);
NORETURN void selftest_phase6(void);
NORETURN void selftest_smp(void);
NORETURN void selftest_fair(void);
NORETURN void selftest_affinity(void);
NORETURN void selftest_balance(void);
NORETURN void selftest_balance_stress(void);
NORETURN void selftest_perf(void);
NORETURN void selftest_rt_perf(void);
NORETURN void selftest_class_coexist(void);
NORETURN void selftest_rt_order(void);
NORETURN void selftest_rt_wake(void);
NORETURN void selftest_rt_mutex(void);
NORETURN void selftest_rt_mutex_smp(void);
NORETURN void selftest_task_exit(void);
NORETURN void selftest_review_timeout(void);
NORETURN void selftest_review_affinity(void);
NORETURN void selftest_review_wait(void);
NORETURN void selftest_review_timebase(void);
NORETURN void selftest_review_lifecycle(void);
NORETURN void selftest_review_fair(void);
NORETURN void selftest_review_rt(void);
NORETURN void selftest_review_races(void);
NORETURN void selftest_review_core(void);
NORETURN void selftest_review_units(void);

#endif /* TASK_LAB_SELFTEST_H */
