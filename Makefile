# task-lab — x86_64 kernel-only learning project
#
#   make                  build build/smp<N>/kernel.bin
#   make run [SMP=N]      launch QEMU with the serial console on stdio
#   make test [SMP=N]     run the phase 1a selftest under QEMU
#   make test-phase2      run the manual task-switch selftest (SMP=1)
#   make test-phase3      run the cooperative scheduler selftest (SMP=1)
#   make test-phase4      run the timer/preemption selftest (SMP=1)
#   make test-phase5      run the spinlock/preempt-control selftest (SMP=1)
#   make test-phase6      run the blocking/wait-queue/mutex selftest (SMP=1)
#   make test-smp         run the multi-CPU affinity/spinlock/IPI/mutex test
#   make test-smp-matrix  run test-smp for SMP_MATRIX (default 2 4)
#   make test-fair        run the fair-class weight/vruntime selftest (SMP=1)
#   make test-affinity    run the READY/BLOCKED affinity migration test (SMP>=2)
#   make test-phase7a     run test-fair and test-affinity
#   make test-balance     run unpinned spread/wake/idle-pull test (SMP=4)
#   make test-balance-stress run block/wake migration stress (SMP>=4)
#   make test-phase7c     run balance and stress tests
#   make test-phase7      run all phase 7 acceptance targets
#   make test-perf        run the fair high-res baseline performance test
#   make test-rt          run phase 8 RT order/wakeup/mutex/PI/RT-perf tests
#   make test-task-exit   run task DEAD/exit/join/slot-reuse test
#   make test-task-exit-matrix run the lifecycle test at SMP=1 and SMP=4
#   make test-review-timeout  run review: timed-wait migration regression
#   make test-review-affinity run review: affinity/PI guard contracts (SMP>=2)
#   make test-review-wait run review: wait-queue/mutex edge semantics (SMP=1)
#   make test-review-timebase run review: TSC/hrtimer edge semantics (SMP=1)
#   make test-review-lifecycle run review: concurrent pool/join lifecycle (SMP>=4)
#   make test-review-fair run review: dynamic weight and vruntime floor (SMP=1)
#   make test-review-rt run review: rt_mutex handoff and RR+PI behavior (SMP=1)
#   make test-review-races run review: enqueue/wake vs concurrent migration (SMP>=4)
#   make test-review-core run review: strings/atomic/preempt/trap/console printf (SMP=1)
#   make test-review-units run review: pure helper unit checks (SMP=1)
#   make test-review     run all review tests over their SMP matrix
#   make test-matrix      run the phase 1a selftest for TEST_SMP_MATRIX
#   make clean
#
# Requires /dev/kvm and qemu-system-x86_64.  KVM is intentional: the
# learning plan targets KVM, not TCG.
#
# SMP is compiled into the kernel (CONFIG_SMP_CPUS), so every SMP count gets
# its own object directory.  Changing SMP can never reuse objects built with
# a different CPU count.

SMP              ?= 1
QEMU             ?= qemu-system-x86_64
BUILD_ROOT       := build
BUILD_DIR        := $(BUILD_ROOT)/smp$(SMP)
OBJ_DIR          := $(BUILD_DIR)/obj
KERNEL_ELF       := $(BUILD_DIR)/kernel.elf
KERNEL_BIN       := $(BUILD_DIR)/kernel.bin
TEST_LOG         ?= $(BUILD_DIR)/test-smp$(SMP).log
TEST_TIMEOUT     ?= 10
TEST_APPEND      ?= selftest=boot-serial
TEST_SMP_MATRIX  ?= 1 2 4

CC      := gcc
CFLAGS  := -std=gnu11 -O2 -g -Wall -Wextra -Werror
CFLAGS  += -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns
CFLAGS  += -fno-stack-protector -fno-stack-clash-protection -fno-common
CFLAGS  += -fno-pic -fno-pie -mcmodel=small -mno-red-zone
CFLAGS  += -mno-mmx -mno-sse -mno-sse2 -mno-80387
CFLAGS  += -fno-asynchronous-unwind-tables -fno-unwind-tables
CFLAGS  += -U_FORTIFY_SOURCE -nostdinc -Iinclude
CFLAGS  += -DCONFIG_SMP_CPUS=$(SMP)
CFLAGS  += -MMD -MP

LDFLAGS := -nostdlib -nostartfiles -nodefaultlibs -no-pie
LDFLAGS += -Wl,-T,arch/x86_64/link.ld
LDFLAGS += -Wl,-z,max-page-size=0x1000 -Wl,--build-id=none

C_SRCS   := \
	lib/string.c \
	driver/serial.c \
	arch/x86_64/platform.c \
	arch/x86_64/lapic.c \
	arch/x86_64/time.c \
	arch/x86_64/ap_boot.c \
	arch/x86_64/delay.c \
	arch/x86_64/task_switch.c \
	arch/x86_64/trap.c \
	kernel/cpu.c \
	kernel/preempt.c \
	kernel/waitqueue.c \
	kernel/mutex.c \
	kernel/time.c \
	kernel/hrtimer.c \
	kernel/latency.c \
	kernel/timer.c \
	kernel/sched.c \
	kernel/rt_mutex.c \
	kernel/sched_rt.c \
	kernel/sched_fair.c \
	kernel/sched_idle.c \
	tests/selftest.c \
	kernel/task.c \
	tests/task_selftest.c \
	tests/sched_selftest.c \
	tests/preempt_selftest.c \
	tests/lock_selftest.c \
	tests/wait_selftest.c \
	tests/smp_selftest.c \
	tests/fair_selftest.c \
	tests/affinity_selftest.c \
	tests/balance_selftest.c \
	tests/balance_stress_selftest.c \
	tests/perf_selftest.c \
	tests/rt_order_selftest.c \
	tests/rt_wake_selftest.c \
	tests/rt_mutex_selftest.c \
	tests/rt_mutex_smp_selftest.c \
	tests/task_exit_selftest.c \
	tests/review_timeout_selftest.c \
	tests/review_affinity_selftest.c \
	tests/review_wait_selftest.c \
	tests/review_timebase_selftest.c \
	tests/review_lifecycle_selftest.c \
	tests/review_fair_selftest.c \
	tests/review_rt_selftest.c \
	tests/review_races_selftest.c \
	tests/review_core_selftest.c \
	tests/review_units_selftest.c \
	kernel/console.c \
	kernel/panic.c \
	kernel/main.c

ASM_SRCS := arch/x86_64/boot.S arch/x86_64/exception.S \
            arch/x86_64/ap_trampoline.S arch/x86_64/switch.S \
            arch/x86_64/switch_test.S

# Keep the source extension in object names: foo.c and foo.S must never
# collide on the same foo.o (this actually happened with switch.c/switch.S).
C_OBJS   := $(patsubst %.c,$(OBJ_DIR)/%.c.o,$(C_SRCS))
ASM_OBJS := $(patsubst %.S,$(OBJ_DIR)/%.S.o,$(ASM_SRCS))
OBJS     := $(C_OBJS) $(ASM_OBJS)
DEPS     := $(OBJS:.o=.d)

QEMU_BASE := -machine q35 -enable-kvm -cpu host -smp $(SMP) -m 256M \
             -display none -no-reboot
QEMU_RUN  := $(QEMU_BASE) -serial mon:stdio -kernel $(KERNEL_BIN)

.PHONY: all kernel run test test-phase2 test-phase3 test-phase4 test-phase5 test-phase6 test-smp test-smp-matrix test-fair test-affinity test-phase7a test-balance test-balance-stress test-phase7c test-phase7 test-perf test-rt-order test-rt-wake test-rt-mutex test-rt-mutex-smp test-rt-perf test-rt test-task-exit test-task-exit-matrix test-review-timeout test-review-affinity test-review-wait test-review-timebase test-review-lifecycle test-review-fair test-review-rt test-review-races test-review-core test-review-units test-review test-matrix clean

all: kernel

kernel: $(KERNEL_BIN)

$(KERNEL_BIN): $(KERNEL_ELF)
	objcopy -O binary $< $@

$(KERNEL_ELF): $(OBJS) arch/x86_64/link.ld Makefile
	$(CC) $(LDFLAGS) -o $@ -Wl,--start-group $(OBJS) -Wl,--end-group

$(OBJ_DIR)/%.c.o: %.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.S.o: %.S Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

-include $(DEPS)

run: $(KERNEL_BIN)
	$(QEMU) $(QEMU_RUN)

test: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "$(TEST_APPEND)" \
		--log "$(TEST_LOG)" \
		--expect "boot: BSP reached C" \
		--expect "trap: breakpoint" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: smp-online" \
		--expect "TEST PASS: per-cpu" \
		--expect "TEST PASS: interrupts" \
		--expect "TEST PASS: ipi" \
		--expect "TEST PASS: idle" \
		--expect "TEST PASS: boot-serial" \
		--expect-cpu-lines

# Phase 4 LAPIC timer + trap-return preemption + console serialization.
# SMP=1: only the BSP scheduler/timer is initialized in this stage.
test-phase4: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-phase4 requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=preempt" \
		--log "$(BUILD_DIR)/test-phase4.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "TEST PASS: timer-irq" \
		--expect "TEST PASS: preempt-no-yield" \
		--expect "TEST PASS: trap-return-sched" \
		--expect "TEST PASS: console-lock" \
		--expect "TEST PASS: phase4" \
		--expect-regex '^CONSOLE-A-[0-9]{2048}-END$$' \
		--expect-regex '^CONSOLE-B-[0-9]{2048}-END$$' \
		--expect-cpu-lines

# Phase 5 preemption-control + spinlock semantics (single CPU boundary).
test-phase5: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-phase5 requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=locks" \
		--log "$(BUILD_DIR)/test-phase5.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "TEST PASS: spinlock-normal" \
		--expect "TEST PASS: spinlock-irqsave" \
		--expect "TEST PASS: preempt-count" \
		--expect "TEST PASS: preempt-enable-sched" \
		--expect "TEST PASS: phase5" \
		--expect-cpu-lines

# Phase 6 blocking, wait queues, tick timeouts and non-recursive mutex.
test-phase6: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-phase6 requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=block" \
		--log "$(BUILD_DIR)/test-phase6.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "block: waits=128 consumed=128 mutex=128 mutex_done=2" \
		--expect "TEST PASS: wait-queue" \
		--expect "TEST PASS: wait-timeout" \
		--expect "TEST PASS: sleep-tick" \
		--expect "TEST PASS: wake-before-block" \
		--expect "TEST PASS: lost-wakeup" \
		--expect "TEST PASS: mutex" \
		--expect "TEST PASS: phase6" \
		--expect-cpu-lines

# SMP bridge: per-CPU schedulers/timers, affinity, cross-CPU wakeups, spinlock
# and mutex stress.  Requires SMP>=2.
test-smp: $(KERNEL_BIN)
	@test "$(SMP)" -ge 2 || { echo "test-smp requires SMP>=2"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=smp" \
		--log "$(BUILD_DIR)/test-smp.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect-regex '^smp: cpus=[0-9]+ stress=[0-9]+ mutex=[0-9]+' \
		--expect "TEST PASS: smp-affinity" \
		--expect "TEST PASS: smp-spinlock" \
		--expect "TEST PASS: smp-ipi-wake" \
		--expect "TEST PASS: smp-mutex" \
		--expect "TEST PASS: smp" \
		--expect-cpu-lines

SMP_MATRIX ?= 2 4
test-smp-matrix:
	@set -e; for n in $(SMP_MATRIX); do \
		echo "=== smp bridge: SMP=$$n ==="; \
		$(MAKE) --no-print-directory test-smp SMP=$$n; \
	done

# Phase 7a fair scheduler: weights, vruntime and idle-class fallback.
test-fair: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-fair requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=fair" \
		--log "$(BUILD_DIR)/test-fair.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "TEST PASS: fair-idle" \
		--expect "TEST PASS: fair-class" \
		--expect "TEST PASS: fair-weight" \
		--expect "TEST PASS: fair-no-starve" \
		--expect "TEST PASS: fair" \
		--expect-regex '^fair: window=[0-9]+ a=[0-9]+ b=[0-9]+ c=[0-9]+' \
		--expect-cpu-lines

# READY and BLOCKED task affinity changes across CPUs.
test-affinity: $(KERNEL_BIN)
	@test "$(SMP)" -ge 2 || { echo "test-affinity requires SMP>=2"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=affinity" \
		--log "$(BUILD_DIR)/test-affinity.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: affinity-running-reject" \
		--expect "TEST PASS: affinity-ready" \
		--expect "TEST PASS: affinity-blocked" \
		--expect "TEST PASS: affinity" \
		--expect-regex '^affinity: cpus=[0-9]+ timeout_ticks=[0-9]+ resched1=[0-9]+' \
		--expect-cpu-lines

# Both halves of the phase 7a deliverable.
test-phase7a:
	$(MAKE) --no-print-directory test-fair SMP=1
	$(MAKE) --no-print-directory test-affinity SMP=2

# Phase 7c: unpinned creation spread, pinned isolation, wake placement and idle pull.
test-balance: $(KERNEL_BIN)
	@test "$(SMP)" = "4" || { echo "test-balance requires SMP=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=balance" \
		--log "$(BUILD_DIR)/test-balance.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=4/4" \
		--expect "TEST PASS: balance-spread" \
		--expect "TEST PASS: balance-pinned" \
		--expect "TEST PASS: balance-wake-placement" \
		--expect "TEST PASS: balance-idle-pull" \
		--expect "TEST PASS: balance" \
		--expect-regex '^balance: spread=[0-9]+ wake_cpu=[0-9]+ pull_cpu=[0-9]+' \
		--expect-cpu-lines

# Phase 7c: repeated block/wake migration with pinned anchors.
test-balance-stress: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-balance-stress requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=balance-stress" \
		--log "$(BUILD_DIR)/test-balance-stress.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: balance-stress-pinned" \
		--expect "TEST PASS: balance-stress-migrate" \
		--expect "TEST PASS: balance-stress" \
		--expect-regex '^balance-stress: cpus=[0-9]+ rounds=[0-9]+ workers=[0-9]+ migrations=[0-9]+' \
		--expect-cpu-lines

test-phase7c:
	$(MAKE) --no-print-directory test-balance SMP=4
	$(MAKE) --no-print-directory test-balance-stress SMP=4
	$(MAKE) --no-print-directory test-balance-stress SMP=8

test-perf: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=perf" \
		--log "$(BUILD_DIR)/test-perf.log" \
		--expect "time: tsc=" \
		--expect "timer: mode=tsc-deadline" \
		--expect "TEST PASS: perf-clock" \
		--expect "TEST PASS: perf-timerlat" \
		--expect "TEST PASS: perf" \
		--expect-regex '^perf: class=fair period=1000000 warmup=100 samples=2000 min=[0-9]+ avg=[0-9]+ p50=[0-9]+ p99=[0-9]+ p999=[0-9]+ max=[0-9]+ overruns=[0-9]+ early=[0-9]+ hog_iters=[1-9][0-9]*' \
		--expect-regex '^perf: timerirq samples=[0-9]+ min=[0-9]+ avg=[0-9]+ p99=[0-9]+ max=[0-9]+' \
		--expect-regex '^perf: observe wake_n=[0-9]+ wake_min=[0-9]+ wake_avg=[0-9]+ wake_max=[0-9]+ tick_n=[0-9]+ tick_avg=[0-9]+ tick_max=[0-9]+ switches=[0-9]+' \
		--expect-cpu-lines

# Phase 8 RT: ordering/FIFO/RR, immediate wakeup, PI (single and cross-CPU),
# and RT FIFO high-res performance (the phase 8a fair baseline is test-perf).
test-rt:
	$(MAKE) --no-print-directory test-rt-order SMP=1
	$(MAKE) --no-print-directory test-rt-wake SMP=1
	$(MAKE) --no-print-directory test-rt-mutex SMP=1
	$(MAKE) --no-print-directory test-rt-mutex-smp SMP=4
	$(MAKE) --no-print-directory test-rt-perf SMP=1
	$(MAKE) --no-print-directory test-rt-perf SMP=4

# Task lifecycle: entry-return/task_exit -> DEAD, blocking task_join, and
# static-slot reclaim.  Runs on one CPU and with a cross-CPU joiner.
test-task-exit: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=task-exit" \
		--log "$(BUILD_DIR)/test-task-exit.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: task-join-invalid" \
		--expect "TEST PASS: task-exit-entry-return" \
		--expect "TEST PASS: task-exit-status" \
		--expect "TEST PASS: task-join-blocking" \
		--expect "TEST PASS: task-exit-zombie" \
		--expect "TEST PASS: task-exit-pool-reuse" \
		--expect "TEST PASS: task-exit" \
		--expect-regex '^task-exit: worker_cpu=[0-9]+ created=68 reaped=68 reuse=64' \
		--expect-cpu-lines

test-task-exit-matrix:
	$(MAKE) --no-print-directory test-task-exit SMP=1
	$(MAKE) --no-print-directory test-task-exit SMP=4

# Review regression: timed-wait timeout must survive BLOCKED CPU migration.
test-review-timeout: $(KERNEL_BIN)
	@test "$(SMP)" -ge 2 || { echo "test-review-timeout requires SMP>=2"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-timeout" \
		--log "$(BUILD_DIR)/test-review-timeout.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: review-timeout-migration" \
		--expect "TEST PASS: review-timeout-wake-placement" \
		--expect-regex '^review-timeout: tick_offset=[0-9]+ timeout=200 remaining=[0-9]+' \
		--expect "TEST PASS: review-timeout" \
		--expect "TEST PASS: review-timeout-timeout" \
		--expect-cpu-lines

# Review coverage: RT/PI/waiter/idle/lifecycle affinity guards.
test-review-affinity: $(KERNEL_BIN)
	@test "$(SMP)" -ge 2 || { echo "test-review-affinity requires SMP>=2"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-affinity" \
		--log "$(BUILD_DIR)/test-review-affinity.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: review-affinity-idle-reject" \
		--expect "TEST PASS: review-affinity-rt-reject" \
		--expect "TEST PASS: review-affinity-rtmutex-waiter-reject" \
		--expect "TEST PASS: review-affinity-pi-owner-reject" \
		--expect "TEST PASS: review-affinity-hrtimer-reject" \
		--expect "TEST PASS: review-affinity-dead-reject" \
		--expect "TEST PASS: review-affinity-new-reject" \
		--expect "TEST PASS: review-affinity" \
		--expect "TEST PASS: review-affinity-pre-enqueue" \
		--expect-cpu-lines

# Review coverage: wait-queue and mutex edge semantics.
test-review-wait: $(KERNEL_BIN)
	@test "$(SMP)" -eq 1 || { echo "test-review-wait requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-wait" \
		--log "$(BUILD_DIR)/test-review-wait.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-wait-signal-one" \
		--expect "TEST PASS: review-wait-split-update" \
		--expect "TEST PASS: review-wait-signal-all" \
		--expect "TEST PASS: review-wait-wake-all" \
		--expect "TEST PASS: review-wait-empty-signal" \
		--expect "TEST PASS: review-wait-timeout-order" \
		--expect "TEST PASS: review-mutex-three-waiters" \
		--expect "TEST PASS: review-wait" \
		--expect "TEST PASS: review-wait-one-signal-one" \
		--expect "TEST PASS: review-wait-one-signal-all" \
		--expect-cpu-lines

# Review coverage: TSC conversion and hrtimer edge semantics.
test-review-timebase: $(KERNEL_BIN)
	@test "$(SMP)" -eq 1 || { echo "test-review-timebase requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-timebase" \
		--log "$(BUILD_DIR)/test-review-timebase.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-time-conversions" \
		--expect "TEST PASS: review-time-monotonic" \
		--expect "TEST PASS: review-hrtimer-order" \
		--expect "TEST PASS: review-hrtimer-not-early" \
		--expect "TEST PASS: review-hrtimer-cancel-wake" \
		--expect "TEST PASS: review-hrtimer-resleep" \
		--expect "TEST PASS: review-sleep-immediate" \
		--expect "TEST PASS: review-timebase" \
		--expect "TEST PASS: review-hrtimer-same-deadline" \
		--expect-cpu-lines

# Review coverage: lifecycle concurrency, claim race and pool exhaustion.
test-review-lifecycle: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-review-lifecycle requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-lifecycle" \
		--log "$(BUILD_DIR)/test-review-lifecycle.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-lifecycle-concurrent-pool" \
		--expect "TEST PASS: review-lifecycle-join-claim" \
		--expect "TEST PASS: review-lifecycle-negative-status" \
		--expect "TEST PASS: review-lifecycle-pool-full" \
		--expect "TEST PASS: review-lifecycle-pool-recover" \
		--expect "TEST PASS: review-lifecycle" \
		--expect "TEST PASS: review-lifecycle-status-min" \
		--expect-cpu-lines

# Review coverage: dynamic fair weight and vruntime floor clamping.
test-review-fair: $(KERNEL_BIN)
	@test "$(SMP)" -eq 1 || { echo "test-review-fair requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-fair" \
		--log "$(BUILD_DIR)/test-review-fair.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-weight-dynamic" \
		--expect "TEST PASS: review-vruntime-floor" \
		--expect "TEST PASS: review-fair" \
		--expect "TEST PASS: review-weight-bounds" \
		--expect-cpu-lines

# Review coverage: rt_mutex handoff/boost and RR owner PI behavior.
test-review-rt: $(KERNEL_BIN)
	@test "$(SMP)" -eq 1 || { echo "test-review-rt requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-rt" \
		--log "$(BUILD_DIR)/test-review-rt.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-rtmutex-trylock-held" \
		--expect "TEST PASS: review-rtmutex-waiter-order" \
		--expect "TEST PASS: review-rtmutex-transfer-boost" \
		--expect "TEST PASS: review-rtmutex-ready-requeue" \
		--expect "TEST PASS: review-rt-rr-pi-fifo" \
		--expect "TEST PASS: review-rt-rr-pi-slice" \
		--expect "TEST PASS: review-rt-rr-pi-restore" \
		--expect "TEST PASS: review-rt" \
		--expect-cpu-lines

# Review stress: affinity changes racing enqueue/wake.
test-review-races: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-review-races requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-races" \
		--log "$(BUILD_DIR)/test-review-races.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-enqueue-affinity-race" \
		--expect "TEST PASS: review-wake-affinity-race" \
		--expect "TEST PASS: review-races" \
		--expect-cpu-lines

# Review coverage: helper primitives, nested preemption, traps and printf.
test-review-core: $(KERNEL_BIN)
	@test "$(SMP)" -eq 1 || { echo "test-review-core requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-core" \
		--log "$(BUILD_DIR)/test-review-core.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-string-basic" \
		--expect "TEST PASS: review-string-memory" \
		--expect "TEST PASS: review-atomic-basic" \
		--expect "TEST PASS: review-preempt-nested" \
		--expect "TEST PASS: review-trap-breakpoint" \
		--expect "TEST PASS: review-console-format" \
		--expect "rvfmt: d=-123 u=4000000000 x=cafe ll=-9000000000 ld=-123456789 zu=42 s=hello c=Z pct=%" \
		--expect "TEST PASS: review-core" \
		--expect-cpu-lines

# Review coverage: pure helper unit tests.
test-review-units: $(KERNEL_BIN)
	@test "$(SMP)" -eq 1 || { echo "test-review-units requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-units" \
		--log "$(BUILD_DIR)/test-review-units.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-list-basic" \
		--expect "TEST PASS: review-list-parent" \
		--expect "TEST PASS: review-timer-tick-wrap" \
		--expect "TEST PASS: review-atomic-wrap" \
		--expect "TEST PASS: review-string-signed-edge" \
		--expect "TEST PASS: review-memory-guards" \
		--expect "TEST PASS: review-sched-classify" \
		--expect "TEST PASS: review-sched-priority" \
		--expect "TEST PASS: review-sched-rr-effective" \
		--expect "TEST PASS: review-time-edge" \
		--expect "TEST PASS: review-units" \
		--expect "TEST PASS: review-list-single" \
		--expect "TEST PASS: review-string-empty" \
		--expect-cpu-lines

test-phase7:
	$(MAKE) --no-print-directory test-fair SMP=1
	$(MAKE) --no-print-directory test-affinity SMP=2
	$(MAKE) --no-print-directory test-affinity SMP=4
	$(MAKE) --no-print-directory test-affinity SMP=8
	$(MAKE) --no-print-directory test-smp SMP=2
	$(MAKE) --no-print-directory test-smp SMP=4
	$(MAKE) --no-print-directory test-smp SMP=8
	$(MAKE) --no-print-directory test-balance SMP=4
	$(MAKE) --no-print-directory test-balance-stress SMP=4
	$(MAKE) --no-print-directory test-balance-stress SMP=8

# Phase 2 context-switch selftest.  Its task pool/boot task are single-CPU;
# use the default SMP=1 build.
test-phase2: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-phase2 requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=task-switch" \
		--log "$(BUILD_DIR)/test-phase2.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "task: switches=20 callee_checks=20" \
		--expect "TEST PASS: callee-saved" \
		--expect "TEST PASS: stack-canary" \
		--expect "TEST PASS: task-switch" \
		--expect-cpu-lines

# Phase 3 cooperative scheduler selftest.  The per-CPU current/runqueue/idle
# fields are still a single-CPU test this stage; use the default SMP=1 build.
test-phase3: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-phase3 requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=sched" \
		--log "$(BUILD_DIR)/test-phase3.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "TEST PASS: list" \
		--expect "TEST PASS: sched-idle" \
		--expect "sched: tasks=4 rounds=5" \
		--expect "TEST PASS: sched-no-timer" \
		--expect "TEST PASS: sched-round-robin" \
		--expect "TEST PASS: sched" \
		--expect-cpu-lines

test-rt-perf: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=rt-perf" \
		--log "$(BUILD_DIR)/test-rt-perf.log" \
		--expect "time: tsc=" \
		--expect "timer: mode=tsc-deadline" \
		--expect "TEST PASS: rt-perf-clock" \
		--expect "TEST PASS: rt-perf-timerlat" \
		--expect "TEST PASS: rt-perf" \
		--expect-regex '^perf: class=rt-fifo period=1000000 warmup=100 samples=2000 min=[0-9]+ avg=[0-9]+ p50=[0-9]+ p99=[0-9]+ p999=[0-9]+ max=[0-9]+ overruns=[0-9]+ early=[0-9]+ hog_iters=[1-9][0-9]*' \
		--expect-regex '^perf: timerirq samples=[0-9]+ min=[0-9]+ avg=[0-9]+ p99=[0-9]+ max=[0-9]+' \
		--expect-regex '^perf: observe wake_n=[0-9]+ wake_min=[0-9]+ wake_avg=[0-9]+ wake_max=[0-9]+ tick_n=[0-9]+ tick_avg=[0-9]+ tick_max=[0-9]+ switches=[0-9]+' \
		--expect-cpu-lines

test-rt-mutex-smp: $(KERNEL_BIN)
	@test "$(SMP)" = "4" || { echo "test-rt-mutex-smp requires SMP=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=rt-mutex-smp" \
		--log "$(BUILD_DIR)/test-rt-mutex-smp.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=4/4" \
		--expect "TEST PASS: rt-mutex-smp-pi" \
		--expect "TEST PASS: rt-mutex-smp" \
		--expect-regex '^rt-mutex-smp: l_cpu=1 h_cpu=2 l_pi=80 medium_loops=[1-9][0-9]*' \
		--expect-cpu-lines

test-rt-mutex: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-rt-mutex requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=rt-mutex" \
		--log "$(BUILD_DIR)/test-rt-mutex.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "TEST PASS: rt-mutex-ordinary-inversion" \
		--expect "TEST PASS: rt-mutex-pi" \
		--expect "TEST PASS: rt-mutex-pi-chain" \
		--expect "TEST PASS: rt-mutex" \
		--expect-regex '^rt-mutex: pi_owner inherited_prio=80 medium_loops=0' \
		--expect-regex '^rt-mutex: pi_chain m_pi=80 l_pi=80 medium_loops=0' \
		--expect-cpu-lines

test-rt-wake: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-rt-wake requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=rt-wake" \
		--log "$(BUILD_DIR)/test-rt-wake.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "TEST PASS: rt-wakeup-preempt" \
		--expect "TEST PASS: rt-wake" \
		--expect-regex '^rt-wake: signal_tick=[0-9]+ worker_tick=[0-9]+ worker_cpu=0' \
		--expect-cpu-lines

test-rt-order: $(KERNEL_BIN)
	@test "$(SMP)" = "1" || { echo "test-rt-order requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=rt-order" \
		--log "$(BUILD_DIR)/test-rt-order.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=1/1" \
		--expect "TEST PASS: rt-priority" \
		--expect "TEST PASS: rt-fifo" \
		--expect "TEST PASS: rt-rr" \
		--expect "TEST PASS: rt-order" \
		--expect-regex '^rt-order: fifo_a_ticks=[0-9]+ trap_sched_delta=0' \
		--expect-regex '^rt-order: rr_elapsed_ticks=[0-9]+' \
		--expect-cpu-lines

test-review:
	$(MAKE) --no-print-directory test-review-units SMP=1
	$(MAKE) --no-print-directory test-review-core SMP=1
	$(MAKE) --no-print-directory test-review-timebase SMP=1
	$(MAKE) --no-print-directory test-review-wait SMP=1
	$(MAKE) --no-print-directory test-review-fair SMP=1
	$(MAKE) --no-print-directory test-review-rt SMP=1
	$(MAKE) --no-print-directory test-review-affinity SMP=2
	$(MAKE) --no-print-directory test-review-affinity SMP=4
	$(MAKE) --no-print-directory test-review-timeout SMP=2
	$(MAKE) --no-print-directory test-review-timeout SMP=4
	$(MAKE) --no-print-directory test-review-lifecycle SMP=4
	$(MAKE) --no-print-directory test-review-lifecycle SMP=8
	$(MAKE) --no-print-directory test-review-races SMP=4
	$(MAKE) --no-print-directory test-review-races SMP=8

test-matrix: $(KERNEL_BIN)
	@set -e; for n in $(TEST_SMP_MATRIX); do \
		echo "=== boot selftest: SMP=$$n ==="; \
		$(MAKE) --no-print-directory test SMP=$$n; \
	done

clean:
	rm -rf $(BUILD_ROOT)
