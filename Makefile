# task-lab —— x86_64 纯内核学习项目
#
#   make                  构建 build/smp<N>/kernel.bin
#   make run [SMP=N]      启动 QEMU，串口 console 接到 stdio
#   make test [SMP=N]     在 QEMU 下运行阶段 1a 自测
#   make test-phase2      运行手工任务切换自测（SMP=1）
#   make test-phase3      运行协作式调度器自测（SMP=1）
#   make test-phase4      运行定时器/抢占自测（SMP=1）
#   make test-phase5      运行自旋锁/抢占控制自测（SMP=1）
#   make test-phase6      运行阻塞/等待队列/互斥锁自测（SMP=1）
#   make test-smp         运行多 CPU 亲和性/自旋锁/IPI/互斥锁测试
#   make test-smp-matrix  对 SMP_MATRIX 运行 test-smp（默认 2 4）
#   make test-class-coexist 在全部在线 CPU 上运行 fair/RT/idle 调度类共存测试
#   make test-fair        运行 fair 类权重/vruntime 自测（SMP=1）
#   make test-affinity    运行 READY/BLOCKED 亲和性迁移测试（SMP>=2）
#   make test-phase7a     运行 test-fair 与 test-affinity
#   make test-balance     运行未绑核分布/唤醒/idle pull 测试（SMP=4）
#   make test-balance-stress 运行阻塞/唤醒迁移压力测试（SMP>=4）
#   make test-phase7c     运行 balance 与压力测试
#   make test-phase7      运行全部阶段 7 验收目标
#   make test-perf        运行 fair 高精度基线性能测试
#   make test-rt          运行阶段 8 RT 排序/唤醒/互斥锁/PI/RT-perf 测试
#   make test-task-exit   运行任务 DEAD/退出/join/槽复用测试
#   make test-task-exit-matrix 在 SMP=1 与 SMP=4 下运行生命周期测试
#   make test-review-timeout  运行审查：定时等待迁移回归
#   make test-review-affinity 运行审查：亲和性/PI 守卫约定（SMP>=2）
#   make test-review-wait 运行审查：等待队列/互斥锁边界语义（SMP=1）
#   make test-review-timebase 运行审查：时间基准/hrtimer 边界语义（SMP=1）
#   make test-review-lifecycle 运行审查：并发池/join/执行域扩展生命周期（SMP>=4）
#   make test-review-fair 运行审查：动态权重与 vruntime 下限（SMP=1）
#   make test-review-rt 运行审查：rt_mutex 交接与 RR+PI 行为（SMP=1）
#   make test-review-races 运行审查：入队/唤醒与并发迁移的竞争（SMP>=4）
#   make test-review-core 运行审查：字符串/原子/抢占/trap/console printf（SMP=1）
#   make test-review-units 运行审查：纯辅助函数单元检查（SMP=1）
#   make test-review     在其 SMP 矩阵上运行全部审查测试
#   make test-review-api 运行外部任务存储/执行域扩展审查（SMP=1）
#   make test-matrix     对 TEST_SMP_MATRIX 运行阶段 1a 自测
#   make check-release   只用 include/kt + kernel 编译，验证发布自洽
#   make release-lib     用 -c 编译对象并打包 build/release/libkt.a
#   make check-link      用最小 host stub 链接 libkt.a
#   make single-header   生成 build/single-header/kt.h（STB 风格单头）
#   make check-single-header 编译并链接生成的单头实现
#   make check-core-portability 检查核心没有直接包含架构/宿主头
#   make clean
#
# 需要 /dev/kvm 与 qemu-system-x86_64。刻意使用 KVM：学习计划面向
# KVM，而非 TCG。
#
# SMP 会编译进内核（KT_CONFIG_SMP_CPUS），因此每个 SMP 计数都拥有
# 独立的对象目录。修改 SMP 绝不会复用按不同 CPU 数量构建的对象。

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

AR      := ar
CC      := gcc
KTYPES_INCLUDE ?= ../ktypes/include
CFLAGS  := -std=gnu11 -O2 -g -Wall -Wextra -Werror
CFLAGS  += -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns
CFLAGS  += -fno-stack-protector -fno-stack-clash-protection -fno-common
CFLAGS  += -fno-pic -fno-pie -mcmodel=small -mno-red-zone
CFLAGS  += -mno-mmx -mno-sse -mno-sse2 -mno-80387
CFLAGS  += -fno-asynchronous-unwind-tables -fno-unwind-tables
CFLAGS  += -U_FORTIFY_SOURCE -nostdinc -Iinclude -I$(KTYPES_INCLUDE)
CFLAGS  += -DKT_CONFIG_SMP_CPUS=$(SMP)
CFLAGS  += -MMD -MP
export KTYPES_INCLUDE

LDFLAGS := -nostdlib -nostartfiles -nodefaultlibs -no-pie
LDFLAGS += -Wl,-T,arch/x86_64/link.ld
LDFLAGS += -Wl,-z,max-page-size=0x1000 -Wl,--build-id=none

# release-lib/check-link use their own host-oriented compile flags. The
# default is the minimal host contract: single CPU, no log/latency services.
KT_RELEASE_DEFINES ?= -DKT_CONFIG_SMP_CPUS=$(SMP) -DKT_CONFIG_ENABLE_LOG=0 -DKT_CONFIG_ENABLE_LATENCY=0

C_SRCS   := \
	lib/string.c \
	lib/panic.c \
	driver/serial.c \
	driver/console.c \
	driver/latency.c \
	init/main.c \
	arch/x86_64/cpu.c \
	arch/x86_64/platform.c \
	arch/x86_64/lapic.c \
	arch/x86_64/time.c \
	arch/x86_64/ap_boot.c \
	arch/x86_64/task_switch.c \
	arch/x86_64/trap.c \
	port/x86_64/kernel_port.c \
	port/x86_64/time_port.c \
	kernel/time/time.c \
	kernel/time/hrtimer.c \
	kernel/time/timer.c \
	kernel/task.c \
	kernel/task_ext.c \
	kernel/kernel_cpu.c \
	kernel/sched/sched.c \
	kernel/sched/sched_balance.c \
	kernel/sched/sched_rt.c \
	kernel/sched/sched_fair.c \
	kernel/sched/sched_idle.c \
	kernel/sched/preempt.c \
	kernel/locking/spinlock.c \
	kernel/locking/waitqueue.c \
	kernel/locking/completion.c \
	kernel/locking/sem.c \
	kernel/locking/rwlock.c \
	kernel/locking/mutex.c \
	kernel/locking/mutex_rt.c \
	tests/selftest.c \
	tests/task_selftest.c \
	tests/sched_selftest.c \
	tests/preempt_selftest.c \
	tests/lock_selftest.c \
	tests/wait_selftest.c \
	tests/smp_selftest.c \
	tests/class_coexist_selftest.c \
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
	tests/review_api_selftest.c \
	tests/rwlock_bench_selftest.c \
	tests/completion_selftest.c \
	tests/sync_multi_selftest.c \
	tests/sync_irq_selftest.c \
	tests/sync_migration_selftest.c \
	tests/sync_timeout_race_selftest.c \
	tests/rwlock_stress_selftest.c \
	tests/rwlock_mixed_bench_selftest.c \
	tests/sem_selftest.c \
	tests/rwlock_selftest.c

ASM_SRCS := arch/x86_64/boot.S arch/x86_64/exception.S \
            arch/x86_64/ap_trampoline.S arch/x86_64/switch.S \
            arch/x86_64/switch_test.S

# 在目标文件名中保留源文件扩展名：foo.c 与 foo.S 绝不能
# 碰撞到同一个 foo.o（switch.c/switch.S 就真的发生过）。
C_OBJS   := $(patsubst %.c,$(OBJ_DIR)/%.c.o,$(C_SRCS))
ASM_OBJS := $(patsubst %.S,$(OBJ_DIR)/%.S.o,$(ASM_SRCS))
OBJS     := $(C_OBJS) $(ASM_OBJS)
DEPS     := $(OBJS:.o=.d)

QEMU_BASE := -machine q35 -enable-kvm -cpu host -smp $(SMP) -m 256M \
             -display none -no-reboot
QEMU_RUN  := $(QEMU_BASE) -serial mon:stdio -kernel $(KERNEL_BIN)

.PHONY: all kernel run test test-phase2 test-phase3 test-phase4 test-phase5 test-phase6 test-smp test-smp-matrix test-class-coexist test-completion test-sem test-rwlock test-sync-multi test-sync-irq test-sync-migration test-sync-timeout-race test-rwlock-stress test-rwlock-mixed-bench test-sync-primitives test-fair verify-tla verify-cbmc test-affinity test-phase7a test-balance test-balance-stress test-phase7c test-phase7 test-perf test-rt-order test-rt-wake test-rt-mutex test-rt-mutex-smp test-rt-perf test-rt test-task-exit test-task-exit-matrix test-review-timeout test-review-affinity test-review-wait test-review-timebase test-review-lifecycle test-review-fair test-review-rt test-review-races test-review-core test-review-units test-review-api test-rwlock-bench check-core-portability check-release release-lib check-link single-header check-single-header test-review test-matrix clean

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

# 阶段 4：LAPIC 定时器 + trap 返回抢占 + console 串行化。
# SMP=1：本阶段只初始化 BSP 的调度器/定时器。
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

# 阶段 5：抢占控制 + 自旋锁语义（单 CPU 边界）。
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

# 阶段 6：阻塞、等待队列、tick 超时与非递归互斥锁。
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

# SMP 桥接：每核调度器/定时器、亲和性、跨核唤醒、自旋锁
# 与互斥锁压力测试。要求 SMP>=2。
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

# 调度类共存：逐 CPU 排队 fair、RT FIFO、RT RR 任务，验证类队列、运行顺序与 idle 回退。
test-class-coexist: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=class-coexist" \
		--log "$(BUILD_DIR)/test-class-coexist.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: class-create" \
		--expect "TEST PASS: class-coexist" \
		--expect "TEST PASS: class-order" \
		--expect "TEST PASS: class-idle" \
		--expect "TEST PASS: sched-classes" \
		--expect-regex '^sched-classes: cpu=0 order=1,2,3 idle_delta=[1-9][0-9]*' \
		--expect-regex '^sched-classes: cpus=$(SMP)/$(SMP) order=1,2,3' \
		--expect-cpu-lines

# 阶段 7a 公平调度器：权重、vruntime 与 idle 类回退。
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

# READY 与 BLOCKED 状态任务的跨 CPU 亲和性变更。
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

# 阶段 7a 交付物的两部分。
test-phase7a:
	$(MAKE) --no-print-directory test-fair SMP=1
	$(MAKE) --no-print-directory test-affinity SMP=2

# 阶段 7c：未绑核任务的创建分布、绑核隔离、唤醒放置与 idle pull。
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
		--expect "TEST PASS: balance-weight-placement" \
		--expect "TEST PASS: balance-spread" \
		--expect "TEST PASS: balance-pinned" \
		--expect "TEST PASS: balance-wake-placement" \
		--expect "TEST PASS: balance-idle-pull" \
		--expect "TEST PASS: balance" \
		--expect-regex '^balance: spread=[0-9]+ wake_cpu=[0-9]+ pull_cpu=[0-9]+' \
		--expect-cpu-lines

# 阶段 7c：带绑核锚点的重复阻塞/唤醒迁移。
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

# completion 语义：计数、单次唤醒、complete_all、timeout 和跨 CPU 唤醒。
test-completion: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-completion requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 60 \
		--append "selftest=completion" \
		--log "$(BUILD_DIR)/test-completion.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: completion-before-wait" \
		--expect "TEST PASS: completion-complete-all" \
		--expect "TEST PASS: completion-one-waiter" \
		--expect "TEST PASS: completion-all" \
		--expect "TEST PASS: completion-timeout" \
		--expect "TEST PASS: completion" \
		--expect-cpu-lines

# semaphore 语义：计数、单次唤醒、超时和跨 CPU 唤醒。
test-sem: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-sem requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 60 \
		--append "selftest=sem" \
		--log "$(BUILD_DIR)/test-sem.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: semaphore-basic" \
		--expect "TEST PASS: semaphore-one" \
		--expect "TEST PASS: semaphore-timed-wake" \
		--expect "TEST PASS: semaphore-timeout" \
		--expect "TEST PASS: semaphore" \
		--expect-cpu-lines

# sleeping rwlock 语义：trylock、reader 并发、writer 优先和交接。
test-rwlock: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-rwlock requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 60 \
		--append "selftest=rwlock" \
		--log "$(BUILD_DIR)/test-rwlock.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: rwlock-trylock" \
		--expect "TEST PASS: rwlock-reader-concurrency" \
		--expect "TEST PASS: rwlock-writer-preference" \
		--expect "TEST PASS: rwlock" \
		--expect-cpu-lines

# completion/semaphore 多等待者计数语义。
test-sync-multi: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-sync-multi requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 60 \
		--append "selftest=sync-multi" \
		--log "$(BUILD_DIR)/test-sync-multi.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: sync-multi-completion" \
		--expect "TEST PASS: sync-multi-sem" \
		--expect "TEST PASS: sync-multi" \
		--expect-cpu-lines

# 真实 IRQ 上下文中的 completion / semaphore 唤醒与 try 操作。
test-sync-irq: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-sync-irq requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 60 \
		--append "selftest=sync-irq" \
		--log "$(BUILD_DIR)/test-sync-irq.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: sync-irq-context" \
		--expect "TEST PASS: sync-irq-completion" \
		--expect "TEST PASS: sync-irq-complete-all" \
		--expect "TEST PASS: sync-irq-sem-up" \
		--expect "TEST PASS: sync-irq-try" \
		--expect "TEST PASS: sync-irq" \
		--expect-cpu-lines

# unpinned/timed waiter 在阻塞期间迁移后的唤醒和超时语义。
test-sync-migration: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-sync-migration requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 60 \
		--append "selftest=sync-migration" \
		--log "$(BUILD_DIR)/test-sync-migration.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: sync-migration-timed" \
		--expect "TEST PASS: sync-migration-timeout" \
		--expect "TEST PASS: sync-migration" \
		--expect-cpu-lines

# completion/semaphore 的 timeout 与 signal 并发计数不变量。
test-sync-timeout-race: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-sync-timeout-race requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 60 \
		--append "selftest=sync-timeout-race" \
		--log "$(BUILD_DIR)/test-sync-timeout-race.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: sync-timeout-race-completion" \
		--expect "TEST PASS: sync-timeout-race-sem" \
		--expect "TEST PASS: sync-timeout-race" \
		--expect-cpu-lines

# rwlock 多 reader/multi-writer 并发压力与互斥不变量。
test-rwlock-stress: $(KERNEL_BIN)
	@test "$(SMP)" -ge 4 || { echo "test-rwlock-stress requires SMP>=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 90 \
		--append "selftest=rwlock-stress" \
		--log "$(BUILD_DIR)/test-rwlock-stress.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: rwlock-stress-readers" \
		--expect "TEST PASS: rwlock-stress-writers" \
		--expect "TEST PASS: rwlock-stress" \
		--expect-cpu-lines

# 新增同步原语的完整测试集合。
test-sync-primitives:
	$(MAKE) --no-print-directory test-completion SMP=4
	$(MAKE) --no-print-directory test-sem SMP=4
	$(MAKE) --no-print-directory test-rwlock SMP=4
	$(MAKE) --no-print-directory test-sync-multi SMP=4
	$(MAKE) --no-print-directory test-sync-irq SMP=4
	$(MAKE) --no-print-directory test-sync-migration SMP=4
	$(MAKE) --no-print-directory test-sync-timeout-race SMP=4
	$(MAKE) --no-print-directory test-rwlock-stress SMP=4
	$(MAKE) --no-print-directory test-rwlock-bench SMP=4
	$(MAKE) --no-print-directory test-rwlock-mixed-bench SMP=4

# rwlock 混合读写性能：3 reader + 1 writer，mutex 与 rwlock 对比。
test-rwlock-mixed-bench: $(KERNEL_BIN)
	@test "$(SMP)" = "4" || { echo "test-rwlock-mixed-bench requires SMP=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 90 \
		--append "selftest=rwlock-mixed-bench" \
		--log "$(BUILD_DIR)/test-rwlock-mixed-bench.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: rwlock-mixed-bench-mutex" \
		--expect "TEST PASS: rwlock-mixed-bench-rwlock" \
		--expect "TEST PASS: rwlock-mixed-bench" \
		--expect-regex '^bench-mixed: lock=mutex readers=3 writer=1 reader_iters=5000 writer_iters=1000 total_ops=16000 elapsed_ns=[1-9][0-9]* ns_per_op=[0-9]+ ops_per_sec=[1-9][0-9]*' \
		--expect-regex '^bench-mixed: lock=rwlock readers=3 writer=1 reader_iters=5000 writer_iters=1000 total_ops=16000 elapsed_ns=[1-9][0-9]* ns_per_op=[0-9]+ ops_per_sec=[1-9][0-9]*' \
		--expect-regex '^bench-mixed: compare mutex_ns=[1-9][0-9]* rwlock_ns=[1-9][0-9]* speedup_x100=[0-9]+' \
		--expect-cpu-lines

# rwlock mutex baseline: four pinned readers execute the same read-only
# critical section through a mutex. The rwlock backend will be added later
# and compared with these measurements.
test-rwlock-bench: $(KERNEL_BIN)
	@test "$(SMP)" = "4" || { echo "test-rwlock-bench requires SMP=4"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout 60 \
		--append "selftest=rwlock-bench" \
		--log "$(BUILD_DIR)/test-rwlock-bench.log" \
		--expect "boot: BSP reached C" \
		--expect "smp: online=$(SMP)/$(SMP)" \
		--expect "TEST PASS: rwlock-bench-mutex" \
		--expect "TEST PASS: rwlock-bench-rwlock" \
		--expect "TEST PASS: rwlock-bench" \
		--expect-regex '^bench: lock=mutex mode=read-only smp=4 readers=4 iters=5000 total_ops=20000 elapsed_ns=[1-9][0-9]* ns_per_op=[0-9]+ ops_per_sec=[1-9][0-9]*' \
		--expect-regex '^bench: lock=rwlock mode=read-only smp=4 readers=4 iters=5000 total_ops=20000 elapsed_ns=[1-9][0-9]* ns_per_op=[0-9]+ ops_per_sec=[1-9][0-9]*' \
		--expect-regex '^bench: compare read-only mutex_ns=[1-9][0-9]* rwlock_ns=[1-9][0-9]* speedup_x100=[0-9]+' \
		--expect-cpu-lines

test-perf: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=perf" \
		--log "$(BUILD_DIR)/test-perf.log" \
		--expect "time: counter=" \
		--expect "timer: mode=one-shot" \
		--expect "TEST PASS: perf-clock" \
		--expect "TEST PASS: perf-timerlat" \
		--expect "TEST PASS: perf" \
		--expect-regex '^perf: class=fair period=1000000 warmup=100 samples=2000 min=[0-9]+ avg=[0-9]+ p50=[0-9]+ p99=[0-9]+ p999=[0-9]+ max=[0-9]+ overruns=[0-9]+ early=[0-9]+ hog_iters=[1-9][0-9]*' \
		--expect-regex '^perf: timerirq samples=[0-9]+ min=[0-9]+ avg=[0-9]+ p99=[0-9]+ max=[0-9]+' \
		--expect-regex '^perf: observe wake_n=[0-9]+ wake_min=[0-9]+ wake_avg=[0-9]+ wake_max=[0-9]+ tick_n=[0-9]+ tick_avg=[0-9]+ tick_max=[0-9]+ switches=[0-9]+' \
		--expect-cpu-lines

# 阶段 8 RT：排序/FIFO/RR、立即唤醒、PI（单核与跨核），
# 以及 RT FIFO 高精度性能（阶段 8a 的 fair 基线是 test-perf）。
test-rt:
	$(MAKE) --no-print-directory test-rt-order SMP=1
	$(MAKE) --no-print-directory test-rt-wake SMP=1
	$(MAKE) --no-print-directory test-rt-mutex SMP=1
	$(MAKE) --no-print-directory test-rt-mutex-smp SMP=4
	$(MAKE) --no-print-directory test-rt-perf SMP=1
	$(MAKE) --no-print-directory test-rt-perf SMP=4

# 任务生命周期：入口返回/task_exit -> DEAD、阻塞式 task_join 与
# 静态槽回收。既有单 CPU 运行，也有跨 CPU 的 join 者。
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

# 审查回归：定时等待的超时必须能经受 BLOCKED 状态下的 CPU 迁移。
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

# 审查覆盖：RT/PI/等待者/idle/生命周期的亲和性守卫。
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

# 审查覆盖：等待队列与互斥锁的边界语义。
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
		--expect "TEST PASS: review-wait-stale-timeout" \
		--expect "TEST PASS: review-mutex-three-waiters" \
		--expect "TEST PASS: review-wait" \
		--expect "TEST PASS: review-wait-one-signal-one" \
		--expect "TEST PASS: review-wait-one-signal-all" \
		--expect-cpu-lines

# 审查覆盖：TSC 转换与 hrtimer 边界语义。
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

# 审查覆盖：生命周期并发、认领竞争与任务池耗尽。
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
		--expect "TEST PASS: review-lifecycle-task-ext" \
		--expect "TEST PASS: review-lifecycle-concurrent-pool" \
		--expect "TEST PASS: review-lifecycle-join-claim" \
		--expect "TEST PASS: review-lifecycle-negative-status" \
		--expect "TEST PASS: review-lifecycle-pool-full" \
		--expect "TEST PASS: review-lifecycle-pool-recover" \
		--expect "TEST PASS: review-lifecycle" \
		--expect "TEST PASS: review-lifecycle-status-min" \
		--expect-cpu-lines

# 审查覆盖：动态 fair 权重与 vruntime 下限钳制。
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
		--expect "TEST PASS: review-fair-yield" \
		--expect "TEST PASS: review-weight-dynamic" \
		--expect "TEST PASS: review-vruntime-floor" \
		--expect "TEST PASS: review-fair" \
		--expect "TEST PASS: review-weight-bounds" \
		--expect-cpu-lines

# 审查覆盖：rt_mutex 交接/提升与 RR 持有者的 PI 行为。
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

# 审查压力：亲和性变更与入队/唤醒竞争。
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

# 审查覆盖：辅助原语、嵌套抢占、trap 与 printf。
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
		--expect "rvfmt-tail-l: %l" \
		--expect "rvfmt-tail-z: %z" \
		--expect "TEST PASS: review-core" \
		--expect-cpu-lines

# 审查覆盖：纯辅助函数单元测试。
test-review-api: $(KERNEL_BIN)
	@test "$(SMP)" -eq 1 || { echo "test-review-api requires SMP=1"; exit 1; }
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" \
		--kernel "$(KERNEL_BIN)" \
		--smp $(SMP) \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=review-api" \
		--log "$(BUILD_DIR)/test-review-api.log" \
		--expect "boot: BSP reached C" \
		--expect "TEST PASS: review-api-storage" \
		--expect "TEST PASS: review-api-handles" \
		--expect "TEST PASS: review-api-ext" \
		--expect "TEST PASS: review-api" \
		--expect-cpu-lines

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

# 阶段 2 上下文切换自测。其任务池/启动任务均为单 CPU；
# 请使用默认的 SMP=1 构建。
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

# 阶段 3 协作式调度器自测。本阶段的每核 current/runqueue/idle
# 字段仍只做单 CPU 测试；请使用默认的 SMP=1 构建。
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
		--expect "time: counter=" \
		--expect "timer: mode=one-shot" \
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

check-core-portability:
	python3 tests/check_core_portability.py

check-release:
	CC="$(CC)" python3 tests/check_release.py

release-lib:
	CC="$(CC)" AR="$(AR)" KT_RELEASE_DEFINES='$(KT_RELEASE_DEFINES)' python3 tests/release_lib.py

check-link: release-lib
	CC="$(CC)" KT_RELEASE_DEFINES='$(KT_RELEASE_DEFINES)' python3 tests/check_link.py

single-header:
	python3 tools/amalgamate.py

check-single-header: single-header
	CC="$(CC)" python3 tests/check_single_header.py

test-review: check-core-portability check-release check-link check-single-header
	$(MAKE) --no-print-directory test-review-units SMP=1
	$(MAKE) --no-print-directory test-review-api SMP=1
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
	$(MAKE) --no-print-directory test-sync-primitives

test-matrix: $(KERNEL_BIN)
	@set -e; for n in $(TEST_SMP_MATRIX); do \
		echo "=== boot selftest: SMP=$$n ==="; \
		$(MAKE) --no-print-directory test SMP=$$n; \
	done

TLA2TOOLS_JAR ?= $(HOME)/.local/share/formal-verification/tla2tools.jar
CBMC ?= cbmc
CBMC_FLAGS ?= --function main --unwind 8 --unwinding-assertions --conversion-check --signed-overflow-check --pointer-overflow-check
CBMC_DEFS ?= -DKT_CONFIG_ENABLE_BUILTIN_CPU_PORT=0 -DKT_CONFIG_ENABLE_LOG=0 -DKT_CONFIG_ENABLE_LATENCY=0
CBMC_DROP_FLAGS ?= --drop-unused-functions
CBMC_SCHED_FLAGS ?= --function main --conversion-check --signed-overflow-check --pointer-overflow-check --unwind 128 --unwinding-assertions --drop-unused-functions
CBMC_BALANCE_FLAGS ?= --function main --signed-overflow-check --pointer-overflow-check --unwind 128 --unwinding-assertions --drop-unused-functions

verify-cbmc:
	@command -v "$(CBMC)" >/dev/null || { echo "missing CBMC: $(CBMC)"; exit 1; }
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/sem_harness.c verification/cbmc/stubs.c kernel/locking/sem.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/completion_harness.c verification/cbmc/stubs.c kernel/locking/completion.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/rwlock_harness.c verification/cbmc/stubs.c kernel/locking/rwlock.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DROP_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/task_harness.c verification/cbmc/task_stubs.c kernel/task.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DROP_FLAGS) $(CBMC_DEFS) \
		-DKT_CONFIG_MAX_TASKS=1 -DKT_CONFIG_TASK_STACK_SIZE=16 \
		-I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/task_create_harness.c verification/cbmc/task_stubs.c kernel/task.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DROP_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/task_join_harness.c verification/cbmc/task_stubs.c kernel/task.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DROP_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/task_block_harness.c verification/cbmc/task_stubs.c kernel/task.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DROP_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/task_exit_harness.c verification/cbmc/task_stubs.c kernel/task.c
	$(CBMC) $(CBMC_SCHED_FLAGS) $(CBMC_DEFS) -I include -I kernel/sched -I $(KTYPES_INCLUDE) \
		verification/cbmc/scheduler_harness.c verification/cbmc/sched_stubs.c kernel/sched/sched.c
	$(CBMC) $(CBMC_SCHED_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/sched_class_harness.c verification/cbmc/class_stubs.c \
		kernel/sched/sched_fair.c kernel/sched/sched_rt.c kernel/sched/sched_idle.c
	$(CBMC) $(CBMC_BALANCE_FLAGS) $(CBMC_DEFS) -DKT_CONFIG_SMP_CPUS=2 -I include -I kernel/sched -I $(KTYPES_INCLUDE) \
		verification/cbmc/sched_balance_harness.c verification/cbmc/balance_stubs.c \
		kernel/sched/sched_balance.c kernel/sched/sched_fair.c kernel/sched/sched_idle.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/spinlock_harness.c verification/cbmc/spinlock_stubs.c kernel/locking/spinlock.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/waitqueue_harness.c verification/cbmc/waitqueue_stubs.c kernel/locking/waitqueue.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/mutex_harness.c verification/cbmc/waitqueue_stubs.c kernel/locking/mutex.c
	$(CBMC) $(CBMC_FLAGS) $(CBMC_DEFS) -I include -I $(KTYPES_INCLUDE) \
		verification/cbmc/rt_mutex_harness.c verification/cbmc/rt_mutex_stubs.c kernel/locking/mutex_rt.c

verify-tla:
	@test -f "$(TLA2TOOLS_JAR)" || { echo "missing TLA2 tools: $(TLA2TOOLS_JAR)"; exit 1; }
	cd verification/tla && for m in Semaphore Completion RWLock SchedulerIRQ SchedulerLocks SchedulerCombined TaskLifecycle SchedulerClasses LoadBalance Spinlock WaitQueue Mutex RTMutex Timers TimerMigration; do \
		java -XX:+UseParallelGC -cp "$(TLA2TOOLS_JAR)" \
			tlc2.TLC -config "$$m.cfg" -metadir "/tmp/kt-tlc-$$m" "$$m.tla" || exit 1; \
	done

clean:
	rm -rf $(BUILD_ROOT)
