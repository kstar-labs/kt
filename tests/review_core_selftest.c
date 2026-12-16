#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "kt/preempt.h"
#include "kt/sched.h"
#include "kt/sched_prio.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "trap.h"
#include "kt/types.h"
#include "string.h"

/*
 * 补充审查覆盖：此前只被间接涉及的基础辅助功能，包括字符串/内存原语、
 * 原子操作、嵌套 preempt_count、重复的 trap 进入/返回，以及 printf 的
 * 各类格式转换。
 */
struct rc_ctx {
    struct kt_task *controller;
};

static struct rc_ctx rc;

static void rc_check_strings(void)
{
    if (strlen("") != 0U || strlen("abc") != 3U)
        panic("review-core: strlen wrong");
    if (strcmp("abc", "abc") != 0 || strcmp("abc", "abd") >= 0 ||
        strcmp("abd", "abc") <= 0)
        panic("review-core: strcmp ordering wrong");
    if (!str_contains("abcabc", "bca") ||
        !str_contains("abc", "") ||
        !str_contains("", "") ||
        !str_contains("aaaa", "aa"))
        panic("review-core: str_contains true case failed");
    if (str_contains("abc", "abcd") || str_contains("", "a") ||
        str_contains("abc", "abd") || str_contains("aaaa", "aaaab"))
        panic("review-core: str_contains false case failed");
    console_write("TEST PASS: review-string-basic\n");
}

static void rc_check_memory(void)
{
    uint8_t buf[16];
    uint8_t copy[16];

    memset(buf, 0xA5, sizeof(buf));
    for (uint32_t i = 0U; i < sizeof(buf); i++) {
        if (buf[i] != 0xA5U)
            panic("review-core: memset byte %u wrong", i);
    }
    memcpy(copy, buf, sizeof(copy));
    if (memcmp(copy, buf, sizeof(buf)) != 0)
        panic("review-core: memcpy/memcmp equal failed");
    copy[7] = 0xFFU;
    if (memcmp(copy, buf, sizeof(buf)) <= 0 ||
        memcmp(buf, copy, sizeof(buf)) >= 0)
        panic("review-core: memcmp direction wrong");
    if (memcmp(buf, buf, 0U) != 0)
        panic("review-core: memcmp zero count wrong");
    console_write("TEST PASS: review-string-memory\n");
}

static void rc_check_atomic(void)
{
    uint32_t value = 0U;
    uint32_t old;

    kt_atomic_store_release_u32(&value, 100U);
    if (kt_atomic_load_acquire_u32(&value) != 100U)
        panic("review-core: atomic store/load failed");
    old = kt_atomic_fetch_add_u32(&value, 23U);
    if (old != 100U || value != 123U)
        panic("review-core: atomic fetch_add old=%u value=%u", old, value);
    old = kt_atomic_exchange_u32(&value, 7U);
    if (old != 123U || value != 7U)
        panic("review-core: atomic exchange old=%u value=%u", old, value);
    console_write("TEST PASS: review-atomic-basic\n");
}

static void rc_check_preempt(void)
{
    struct kt_task *cur = kt_sched_current();

    if (cur == NULL || cur->preempt_count != 0U || !kt_preemptible())
        panic("review-core: bad initial preempt state");
    kt_preempt_disable();
    kt_preempt_disable();
    if (cur->preempt_count != 2U || kt_preemptible())
        panic("review-core: nested preempt_disable wrong count=%u",
              cur->preempt_count);
    kt_preempt_enable();
    if (cur->preempt_count != 1U || kt_preemptible())
        panic("review-core: first preempt_enable wrong count=%u",
              cur->preempt_count);
    kt_preempt_enable();
    if (cur->preempt_count != 0U || !kt_preemptible())
        panic("review-core: final preempt_enable wrong count=%u",
              cur->preempt_count);
    console_write("TEST PASS: review-preempt-nested\n");
}

static void rc_check_trap(void)
{
    uint32_t before = kt_atomic_load_acquire_u32(&host_this_cpu()->breakpoint_count);

    trap_breakpoint_test();
    trap_breakpoint_test();
    if (kt_atomic_load_acquire_u32(&host_this_cpu()->breakpoint_count) != before + 2U)
        panic("review-core: breakpoint count did not advance by 2");
    console_write("TEST PASS: review-trap-breakpoint\n");
}

static void rc_check_console(void)
{
    console_printf("rvfmt: d=%d u=%u x=%x ll=%lld ld=%ld zu=%zu s=%s c=%c pct=%%\n",
                   -123, 4000000000U, 0xCAFEU, -9000000000LL,
                   -123456789L, (size_t)42U, "hello", 'Z');
    {
        /* 通过变量传递，避免编译器对故意构造的错误格式串做编译期检查。 */
        char tail_l[] = "rvfmt-tail-l: %l";
        char tail_z[] = "rvfmt-tail-z: %z";

        console_printf(tail_l, 0);
        console_write("\n");
        console_printf(tail_z, 0);
        console_write("\n");
    }
    console_write("TEST PASS: review-console-format\n");
}

static void rc_controller_entry(void *arg)
{
    struct rc_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-core: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (kt_sched_current() != ctx->controller)
        panic("review-core: controller pointer mismatch");

    rc_check_strings();
    rc_check_memory();
    rc_check_atomic();
    rc_check_preempt();
    rc_check_trap();
    rc_check_console();
    console_write("TEST PASS: review-core\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_review_core(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("review-core selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("review-core selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-core: timer/IF setup is wrong");

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   rc_controller_entry, &rc,
                                   "rc-controller");
    if (controller == NULL)
        panic("review-core: task pool exhausted");
    rc.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
