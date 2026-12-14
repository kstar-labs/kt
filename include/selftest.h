#ifndef TASK_LAB_SELFTEST_H
#define TASK_LAB_SELFTEST_H

#include "types.h"

/*
 * Stage acceptance checks.  They print explicit TEST PASS lines and panic on
 * any failed check.  Phase 3's test ends in worker task context.
 */
void selftest_phase1a(void);
void selftest_phase2(void);
NORETURN void selftest_phase3(void);
NORETURN void selftest_phase4(void);
NORETURN void selftest_phase5(void);
NORETURN void selftest_phase6(void);
NORETURN void selftest_smp(void);

#endif /* TASK_LAB_SELFTEST_H */
