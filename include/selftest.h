#ifndef TASK_LAB_SELFTEST_H
#define TASK_LAB_SELFTEST_H

/*
 * Phase 1a acceptance checks.  Runs on the BSP after all APs are online;
 * prints explicit TEST PASS lines and panics on any failed check.
 */
void selftest_phase1a(void);
void selftest_phase2(void);

#endif /* TASK_LAB_SELFTEST_H */
