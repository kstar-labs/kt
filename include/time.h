#ifndef TASK_LAB_TIME_H
#define TASK_LAB_TIME_H

#include "types.h"

/*
 * High-resolution timebase, phase 8 preparation.
 *
 * The BSP detects the invariant TSC frequency once (CPUID.15H/16H first,
 * PIT channel 2 measurement as the QEMU fallback) and publishes it to all
 * CPUs.  time_now_ns() is monotonic per TSC and safe from task/IRQ context;
 * no locks are taken.  If the TSC cannot be calibrated the high-resolution
 * path is unavailable and coarse tick-based fallback is used.
 */
#define TIME_NS_PER_SEC 1000000000ULL
#define TIME_TSC_MIN_HZ 50000000ULL
#define TIME_TSC_MAX_HZ 10000000000ULL

/* BSP-only: calibrate the TSC once before APs and timer calibration. */
void time_init_bsp(void);

/* True when the TSC frequency was calibrated and timestamps are high-res. */
bool time_highres_available(void);

/* Raw TSC / calibrated frequency and conversions. */
uint64_t time_now_tsc(void);
uint64_t time_tsc_frequency(void);
uint64_t time_tsc_to_ns(uint64_t tsc);
uint64_t time_ns_to_tsc(uint64_t ns);

/* Monotonic nanoseconds; coarse BSP tick fallback when the TSC is absent. */
uint64_t time_now_ns(void);

/* "cpuid", "pit" or "none" (diagnostics only). */
const char *time_source(void);

/* CPUID.01H:ECX.TSC_Deadline (the LAPIC TSC-deadline one-shot capability). */
bool time_tsc_deadline_supported(void);

#endif /* TASK_LAB_TIME_H */
