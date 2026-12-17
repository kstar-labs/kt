#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched_prio.h"
#include "string.h"
#include "kt/task.h"
#include "kt/time.h"
#include "kt/timer.h"
#include "kt/types.h"

/*
 * 针对纯辅助函数的单元级评审检查。这些检查在 BSP 上运行，
 * 无需先进行任何调度器/任务设置。
 */
struct ru_box {
    uint32_t guard_before;
    kt_list_node_t node;
    uint64_t payload[2];
    uint32_t guard_after;
};

static void ru_check_list(void)
{
    kt_list_t list;
    kt_list_node_t nodes[4];
    kt_list_node_t *node;

    kt_list_init(&list);
    if (!kt_list_is_empty(&list) || kt_list_count(&list) != 0 ||
        kt_list_first(&list) != NULL || kt_list_last(&list) != NULL)
        panic("review-units: empty list state wrong");
    for (uint32_t i = 0U; i < 4U; i++)
        kt_list_node_init(&nodes[i]);

    kt_list_insert_first(&list, &nodes[0]);
    kt_list_insert_last(&list, &nodes[1]);
    if (kt_list_count(&list) != 2 || kt_list_first(&list) != &nodes[0] ||
        kt_list_last(&list) != &nodes[1] ||
        kt_list_node_next(&nodes[0]) != &nodes[1] ||
        kt_list_node_pre(&nodes[1]) != &nodes[0] ||
        !kt_list_contains(&list, &nodes[0]) ||
        !kt_list_contains(&list, &nodes[1]))
        panic("review-units: initial list ordering wrong");

    kt_list_insert_before(&list, &nodes[0], &nodes[2]);
    kt_list_insert_before(&list, &nodes[1], &nodes[3]);
    if (kt_list_count(&list) != 4 || kt_list_first(&list) != &nodes[2] ||
        kt_list_last(&list) != &nodes[1] ||
        kt_list_node_next(&nodes[2]) != &nodes[0] ||
        kt_list_node_next(&nodes[0]) != &nodes[3] ||
        kt_list_node_next(&nodes[3]) != &nodes[1] ||
        kt_list_node_pre(&nodes[1]) != &nodes[3] ||
        kt_list_node_pre(&nodes[0]) != &nodes[2])
        panic("review-units: insert_before ordering wrong");

    kt_list_delete(&list, &nodes[3]);
    if (kt_list_count(&list) != 3 || nodes[3].pre != NULL ||
        nodes[3].next != NULL || kt_list_node_next(&nodes[0]) != &nodes[1] ||
        kt_list_node_pre(&nodes[1]) != &nodes[0])
        panic("review-units: middle delete wrong");

    node = kt_list_delete_first(&list);
    if (node != &nodes[2] || kt_list_first(&list) != &nodes[0] ||
        kt_list_count(&list) != 2)
        panic("review-units: delete_first wrong");
    node = kt_list_delete_first(&list);
    if (node != &nodes[0] || kt_list_first(&list) != &nodes[1] ||
        kt_list_last(&list) != &nodes[1] || kt_list_count(&list) != 1)
        panic("review-units: second delete_first wrong");
    node = kt_list_delete_first(&list);
    if (node != &nodes[1] || !kt_list_is_empty(&list) ||
        kt_list_first(&list) != NULL || kt_list_last(&list) != NULL)
        panic("review-units: final delete_first wrong");
    if (kt_list_delete_first(&list) != NULL)
        panic("review-units: empty delete_first returned node");
    console_write("TEST PASS: review-list-basic\n");
}

static void ru_check_list_single(void)
{
    kt_list_t list;
    kt_list_node_t node;

    kt_list_init(&list);
    kt_list_node_init(&node);
    kt_list_insert_first(&list, &node);
    if (kt_list_count(&list) != 1 || kt_list_first(&list) != &node ||
        kt_list_last(&list) != &node || !kt_list_contains(&list, &node) ||
        kt_list_node_pre(&node) != NULL || kt_list_node_next(&node) != NULL)
        panic("review-units: single-node insert state wrong");
    if (kt_list_delete(&list, &node) != &node || !kt_list_is_empty(&list) ||
        kt_list_first(&list) != NULL || kt_list_last(&list) != NULL ||
        node.pre != NULL || node.next != NULL)
        panic("review-units: single-node delete state wrong");
    kt_list_insert_last(&list, &node);
    if (kt_list_first(&list) != &node || kt_list_last(&list) != &node ||
        kt_list_delete_first(&list) != &node || kt_list_count(&list) != 0)
        panic("review-units: single-node last/delete_first wrong");
    console_write("TEST PASS: review-list-single\n");
}

static void ru_check_list_parent(void)
{
    struct ru_box box;

    memset(&box, 0, sizeof(box));
    if (kt_list_node_parent(NULL, struct ru_box, node) != NULL)
        panic("review-units: parent(NULL) is not NULL");
    if (kt_list_node_parent(&box.node, struct ru_box, node) != &box)
        panic("review-units: list_node_parent failed");
    if (kt_parent_addr(&box.node, struct ru_box, node) != (uintptr_t)&box)
        panic("review-units: parent_addr failed");
    console_write("TEST PASS: review-list-parent\n");
}

static void ru_check_empty_strings(void)
{
    if (strlen("") != 0U || strcmp("", "") != 0 ||
        strcmp("", "a") >= 0 || strcmp("a", "") <= 0)
        panic("review-units: empty string compare wrong");
    if (!str_contains("", "") || !str_contains("abc", "") ||
        str_contains("", "a"))
        panic("review-units: empty substring cases wrong");
    if (memcmp("", "", 0U) != 0U)
        panic("review-units: zero-length memcmp wrong");
    console_write("TEST PASS: review-string-empty\n");
}

static void ru_check_timer_tick(void)
{
    if (kt_timer_tick_reached(100U, 200U) ||
        !kt_timer_tick_reached(200U, 200U) ||
        !kt_timer_tick_reached(201U, 200U))
        panic("review-units: non-wrapping deadline compare wrong");
    if (!kt_timer_tick_reached(0x00000010U, 0xFFFFFFF0U) ||
        kt_timer_tick_reached(0xFFFFFF00U, 0x00000100U) ||
        !kt_timer_tick_reached(0xFFFFFFF0U, 0xFFFFFFF0U))
        panic("review-units: wrapping deadline compare wrong");
    console_write("TEST PASS: review-timer-tick-wrap\n");
}

static void ru_check_atomic_wrap(void)
{
    uint32_t value = 0XFFFFFFFEU;
    uint32_t old = kt_atomic_fetch_add_u32(&value, 5U);

    if (old != 0XFFFFFFFEU || value != 3U)
        panic("review-units: fetch_add wrap wrong old=%x value=%x", old,
              value);
    old = kt_atomic_exchange_u32(&value, 0X80000000U);
    if (old != 3U || value != 0X80000000U)
        panic("review-units: exchange wrap wrong");
    console_write("TEST PASS: review-atomic-wrap\n");
}

static void ru_check_string_edges(void)
{
    if (strcmp("\x80", "\x7f") <= 0 ||
        strcmp("\x7f", "\x80") >= 0)
        panic("review-units: signed char comparison wrong");
    if (memcmp("\x80", "\x7f", 1U) <= 0 ||
        memcmp("\x7f", "\x80", 1U) >= 0)
        panic("review-units: memcmp unsigned order wrong");
    if (!str_contains("aaaaa", "aaa") ||
        str_contains("aaa", "aaaa") ||
        str_contains("abc", "abd"))
        panic("review-units: overlapping substring cases wrong");
    console_write("TEST PASS: review-string-signed-edge\n");
}

static void ru_check_memory_guards(void)
{
    struct ru_box box;
    uint8_t bytes[16];
    uint8_t src[8];

    memset(&box, 0, sizeof(box));
    box.guard_before = 0xDEADBEEFU;
    box.guard_after = 0xCAFEBABEU;
    memset(&box.payload, 0x5A, sizeof(box.payload));
    if (box.guard_before != 0xDEADBEEFU ||
        box.guard_after != 0xCAFEBABEU ||
        box.payload[0] != 0x5A5A5A5A5A5A5A5AULL ||
        box.payload[1] != 0x5A5A5A5A5A5A5A5AULL)
        panic("review-units: memset crossed guards");
    memset(bytes, 0x11, sizeof(bytes));
    memset(src, 0x22, sizeof(src));
    memcpy(bytes + 2, src, sizeof(src));
    if (bytes[0] != 0x11U || bytes[1] != 0x11U ||
        bytes[2] != 0x22U || bytes[9] != 0x22U ||
        bytes[10] != 0x11U || bytes[15] != 0x11U)
        panic("review-units: memcpy boundary wrong");
    console_write("TEST PASS: review-memory-guards\n");
}

static void ru_check_sched_helpers(void)
{
    struct kt_task task;

    memset(&task, 0, sizeof(task));
    task.sched.policy = KT_TASK_SCHED_NORMAL;
    task.pi.priority = 0U;
    if (kt_task_sched_is_rt(&task))
        panic("review-units: NORMAL pi0 classified RT");
    task.pi.priority = 1U;
    if (!kt_task_sched_is_rt(&task))
        panic("review-units: NORMAL pi1 not classified RT");
    task.sched.policy = KT_TASK_SCHED_FIFO;
    task.pi.priority = 0U;
    if (!kt_task_sched_is_rt(&task))
        panic("review-units: FIFO not classified RT");
    task.sched.policy = KT_TASK_SCHED_RR;
    if (!kt_task_sched_is_rt(&task))
        panic("review-units: RR not classified RT");
    console_write("TEST PASS: review-sched-classify\n");

    memset(&task, 0, sizeof(task));
    task.sched.policy = KT_TASK_SCHED_NORMAL;
    if (kt_task_effective_rt_prio_with_pi(&task, 0U) != 0U ||
        kt_task_effective_rt_prio_with_pi(&task, 50U) != 50U)
        panic("review-units: NORMAL effective priority wrong");
    task.sched.policy = KT_TASK_SCHED_FIFO;
    task.sched.rt_priority = 80U;
    if (kt_task_effective_rt_prio_with_pi(&task, 0U) != 80U ||
        kt_task_effective_rt_prio_with_pi(&task, 40U) != 80U ||
        kt_task_effective_rt_prio_with_pi(&task, 90U) != 90U)
        panic("review-units: FIFO effective priority wrong");
    task.sched.rt_priority = 0U;
    if (kt_task_effective_rt_prio_with_pi(&task, 0U) != 1U)
        panic("review-units: low FIFO priority clamp wrong");
    task.sched.rt_priority = 250U;
    if (kt_task_effective_rt_prio_with_pi(&task, 0U) != 99U)
        panic("review-units: high FIFO priority clamp wrong");
    console_write("TEST PASS: review-sched-priority\n");

    memset(&task, 0, sizeof(task));
    task.sched.policy = KT_TASK_SCHED_RR;
    task.sched.rt_priority = 50U;
    task.pi.priority = 0U;
    if (!kt_task_rt_is_rr_effective(&task))
        panic("review-units: RR pi0 should stay RR");
    task.pi.priority = 50U;
    if (!kt_task_rt_is_rr_effective(&task))
        panic("review-units: RR pi50 should stay RR");
    task.pi.priority = 51U;
    if (kt_task_rt_is_rr_effective(&task))
        panic("review-units: RR pi51 should become FIFO");
    task.sched.policy = KT_TASK_SCHED_FIFO;
    task.pi.priority = 0U;
    if (kt_task_rt_is_rr_effective(&task))
        panic("review-units: FIFO classified RR");
    console_write("TEST PASS: review-sched-rr-effective\n");
}

static void ru_check_time_edges(void)
{
    uint64_t hz = kt_time_counter_frequency();
    uint64_t values[] = {
        1ULL, 999999999ULL, 1000000000ULL, 1000000001ULL,
        0xFFFFFFFFULL
    };

    if (!kt_time_highres_available() || hz == 0U)
        panic("review-units: timebase unavailable");
    if (kt_time_counter_to_ns(0U) != 0U || kt_time_ns_to_counter(0U) != 0U ||
        kt_time_counter_to_ns(hz) != 1000000000ULL ||
        kt_time_ns_to_counter(1000000000ULL) != hz)
        panic("review-units: time conversion anchors wrong");
    for (uint32_t i = 0U; i < KT_ARRAY_SIZE(values); i++) {
        uint64_t ns = values[i];
        uint64_t tsc = kt_time_ns_to_counter(ns);
        uint64_t back = kt_time_counter_to_ns(tsc);

        if (back > ns || ns - back > 2ULL)
            panic("review-units: time edge %llu -> %llu",
                  (unsigned long long)ns, (unsigned long long)back);
    }
    console_write("TEST PASS: review-time-edge\n");
}

KT_NORETURN void selftest_review_units(void)
{
    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("review-units selftest requires SMP=1");
    if (this_cpu() != &kt_cpus[0])
        panic("review-units selftest must run on the BSP");

    ru_check_list();
    ru_check_list_single();
    ru_check_list_parent();
    ru_check_empty_strings();
    ru_check_timer_tick();
    ru_check_atomic_wrap();
    ru_check_string_edges();
    ru_check_memory_guards();
    ru_check_sched_helpers();
    ru_check_time_edges();
    console_write("TEST PASS: review-units\n");
    platform_exit(PLATFORM_EXIT_PASS);
}
