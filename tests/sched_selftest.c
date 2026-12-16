#include "selftest.h"

#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

#define SCHED_TEST_TASKS  4U
#define SCHED_TEST_ROUNDS 5U
#define SCHED_TEST_TOTAL  (SCHED_TEST_TASKS * SCHED_TEST_ROUNDS)

struct sched_test_ctx {
    struct kt_task *workers[SCHED_TEST_TASKS];
    uint32_t runs[SCHED_TEST_TASKS];
    uint32_t total;
};

struct sched_worker_arg {
    struct sched_test_ctx *test;
    uint32_t index;
    struct kt_task *task;
};

struct list_test_item {
    uint32_t value;
    kt_list_node_t node;
};

static struct sched_test_ctx sched_ctx;
static struct sched_worker_arg sched_args[SCHED_TEST_TASKS];

static void verify_list_library(void)
{
    struct list_test_item a, b, c, d, e;
    kt_list_t list;
    kt_list_node_t *node;

    a.value = 1U;
    b.value = 2U;
    c.value = 3U;
    d.value = 4U;
    e.value = 5U;
    kt_list_node_init(&a.node);
    kt_list_node_init(&b.node);
    kt_list_node_init(&c.node);
    kt_list_node_init(&d.node);
    kt_list_node_init(&e.node);

    if (a.node.pre != NULL || a.node.next != NULL)
        panic("list test: node_init failed");

    kt_list_init(&list);
    if (!kt_list_is_empty(&list) || kt_list_count(&list) != 0 ||
        kt_list_first(&list) != NULL || kt_list_last(&list) != NULL)
        panic("list test: empty list state is wrong");

    kt_list_insert_first(&list, &a.node);
    kt_list_insert_last(&list, &b.node);
    kt_list_insert_first(&list, &c.node);
    kt_list_insert_before(&list, &b.node, &d.node);
    if (kt_list_count(&list) != 4 || kt_list_first(&list) != &c.node ||
        kt_list_last(&list) != &b.node)
        panic("list test: insert operations produced the wrong order");
    if (kt_list_node_next(&c.node) != &a.node ||
        kt_list_node_pre(&a.node) != &c.node ||
        kt_list_node_next(&a.node) != &d.node ||
        kt_list_node_pre(&d.node) != &a.node ||
        kt_list_node_next(&d.node) != &b.node ||
        kt_list_node_pre(&b.node) != &d.node)
        panic("list test: links are wrong");
    if (kt_list_node_parent(&c.node, struct list_test_item, node) != &c ||
        kt_list_node_parent(&a.node, struct list_test_item, node) != &a ||
        kt_list_node_parent(&d.node, struct list_test_item, node) != &d ||
        kt_list_node_parent(&b.node, struct list_test_item, node) != &b)
        panic("list test: list_node_parent failed");
    if (kt_list_node_parent(NULL, struct list_test_item, node) != NULL)
        panic("list test: list_node_parent(NULL) failed");
    if (!kt_list_contains(&list, &a.node) || !kt_list_contains(&list, &b.node) ||
        !kt_list_contains(&list, &c.node) || !kt_list_contains(&list, &d.node) ||
        kt_list_contains(&list, &e.node))
        panic("list test: list_contains failed");

    kt_list_insert_before(&list, NULL, &e.node);
    if (kt_list_count(&list) != 5 || kt_list_last(&list) != &e.node ||
        kt_list_node_next(&b.node) != &e.node ||
        kt_list_node_pre(&e.node) != &b.node)
        panic("list test: insert_before(NULL) failed");

    kt_list_delete(&list, &a.node);
    if (kt_list_count(&list) != 4 || kt_list_node_next(&c.node) != &d.node ||
        kt_list_node_pre(&d.node) != &c.node || a.node.pre != NULL ||
        a.node.next != NULL)
        panic("list test: middle delete failed");

    kt_list_delete(&list, &c.node);
    if (kt_list_count(&list) != 3 || kt_list_first(&list) != &d.node ||
        d.node.pre != NULL)
        panic("list test: first delete failed");

    kt_list_delete(&list, &e.node);
    if (kt_list_count(&list) != 2 || kt_list_last(&list) != &b.node ||
        b.node.next != NULL)
        panic("list test: last delete failed");

    node = kt_list_delete_first(&list);
    if (node != &d.node || kt_list_count(&list) != 1 ||
        kt_list_first(&list) != &b.node || b.node.pre != NULL)
        panic("list test: delete_first(d) failed");

    node = kt_list_delete_first(&list);
    if (node != &b.node || kt_list_count(&list) != 0 ||
        !kt_list_is_empty(&list) || kt_list_first(&list) != NULL ||
        kt_list_last(&list) != NULL)
        panic("list test: delete_first(b) failed");

    if (kt_list_delete_first(&list) != NULL)
        panic("list test: delete_first on empty list returned a node");

    kt_list_insert_before(&list, NULL, &e.node);
    if (kt_list_count(&list) != 1 || kt_list_first(&list) != &e.node ||
        kt_list_last(&list) != &e.node || kt_list_node_pre(&e.node) != NULL ||
        kt_list_node_next(&e.node) != NULL)
        panic("list test: insert_before(NULL) into empty list failed");
    if (kt_list_delete_first(&list) != &e.node)
        panic("list test: final delete_first failed");

    console_write("TEST PASS: list\n");
}

static void verify_round_robin(struct sched_worker_arg *worker)
{
    struct sched_test_ctx *ctx = worker->test;
    struct kt_cpu *cpu = this_cpu();
    kt_list_node_t *node;
    struct kt_task *task;
    uint32_t i;
    uint32_t queued = 0U;

    if (arch_irq_enabled())
        panic("sched test: interrupts enabled at completion");
    if (!lapic_timer_masked())
        panic("sched test: LAPIC timer became unmasked");
    if (cpu->current != worker->task || kt_sched_current() != worker->task)
        panic("sched test: current task mismatch");
    if (cpu->idle_task != &kt_task_boot)
        panic("sched test: idle task pointer changed");
    if (kt_task_boot.state != KT_TASK_STATE_READY ||
        kt_list_contains(&cpu->runq, &kt_task_boot.links.run))
        panic("sched test: boot/idle task state is wrong");
    if (kt_list_count(&cpu->runq) != (int32_t)(SCHED_TEST_TASKS - 1U))
        panic("sched test: runq count=%d, expected %u",
              kt_list_count(&cpu->runq), SCHED_TEST_TASKS - 1U);
    if (ctx->total != SCHED_TEST_TOTAL)
        panic("sched test: total=%u, expected %u",
              ctx->total, SCHED_TEST_TOTAL);

    if (!kt_task_check_canary(&kt_task_boot))
        panic("sched test: boot/idle stack canary corrupted");

    for (i = 0U; i < SCHED_TEST_TASKS; i++) {
        task = ctx->workers[i];
        if (task == NULL)
            panic("sched test: worker %u is missing", i);
        if (ctx->runs[i] != SCHED_TEST_ROUNDS)
            panic("sched test: worker %u ran %u times, expected %u",
                  i, ctx->runs[i], SCHED_TEST_ROUNDS);
        if (task == worker->task) {
            if (task->state != KT_TASK_STATE_RUNNING ||
                kt_list_contains(&cpu->runq, &task->links.run))
                panic("sched test: current worker %u state is wrong", i);
        } else {
            if (task->state != KT_TASK_STATE_READY ||
                !kt_list_contains(&cpu->runq, &task->links.run))
                panic("sched test: worker %u is not queued", i);
        }
        if (!kt_task_check_canary(task))
            panic("sched test: worker %u stack canary corrupted", i);
    }

    for (node = kt_list_first(&cpu->runq); node != NULL;
         node = kt_list_node_next(node)) {
        queued++;
        if (queued > SCHED_TEST_TASKS)
            panic("sched test: run queue is cyclic or too long");
        task = kt_list_node_parent(node, struct kt_task, links.run);
        if (task == worker->task || task == &kt_task_boot)
            panic("sched test: current/idle task is on the run queue");
        if (task->state != KT_TASK_STATE_READY)
            panic("sched test: queued task %u has a bad state", task->id);
    }
    if (queued != SCHED_TEST_TASKS - 1U)
        panic("sched test: run queue has %u tasks, expected %u",
              queued, SCHED_TEST_TASKS - 1U);
}

static void sched_worker_entry(void *arg)
{
    struct sched_worker_arg *worker = arg;
    struct sched_test_ctx *ctx = worker->test;

    /* 阶段 3 没有定时器：其协作式任务保持 IF=0。 */
    arch_irq_disable();

    for (;;) {
        ctx->runs[worker->index]++;
        ctx->total++;

        if (ctx->total == SCHED_TEST_TOTAL) {
            verify_round_robin(worker);
            console_printf("sched: tasks=%u rounds=%u\n",
                           SCHED_TEST_TASKS, SCHED_TEST_ROUNDS);
            console_write("TEST PASS: sched-no-timer\n");
            console_write("TEST PASS: sched-round-robin\n");
            console_write("TEST PASS: sched\n");
            platform_exit(PLATFORM_EXIT_PASS);
        }

        kt_sched_yield();
    }
}

KT_NORETURN void selftest_phase3(void)
{
    static const char *const names[SCHED_TEST_TASKS] = {
        "worker-0", "worker-1", "worker-2", "worker-3"
    };
    uint32_t i;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("sched selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("sched selftest requires interrupts disabled");
    if (!lapic_timer_masked())
        panic("sched selftest: LAPIC timer must be masked");

    verify_list_library();

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);

    if (kt_sched_current() != &kt_task_boot || this_cpu()->idle_task != &kt_task_boot)
        panic("sched selftest: boot task is not current/idle");
    if (!kt_list_is_empty(&this_cpu()->runq))
        panic("sched selftest: run queue is not empty");

    /*
     * 没有可运行任务：调度器必须让 idle 任务继续作为 current，
     * 并直接返回，不做上下文切换。
     */
    kt_sched_schedule();
    if (kt_sched_current() != &kt_task_boot)
        panic("sched selftest: scheduler left idle with an empty queue");
    if (kt_task_boot.state != KT_TASK_STATE_RUNNING)
        panic("sched selftest: idle task is not RUNNING");
    if (arch_irq_enabled())
        panic("sched selftest: scheduler enabled interrupts");

    console_write("TEST PASS: sched-idle\n");

    sched_ctx.total = 0U;
    for (i = 0U; i < SCHED_TEST_TASKS; i++) {
        sched_ctx.workers[i] = NULL;
        sched_ctx.runs[i] = 0U;
        sched_args[i].test = &sched_ctx;
        sched_args[i].index = i;
        sched_args[i].task = NULL;
    }

    for (i = 0U; i < SCHED_TEST_TASKS; i++) {
        struct kt_task *task = kt_task_create(sched_worker_entry, &sched_args[i],
                                        names[i]);

        if (task == NULL)
            panic("sched selftest: task pool exhausted");
        sched_ctx.workers[i] = task;
        sched_args[i].task = task;
        kt_sched_enqueue(task);
    }

    if (kt_list_count(&this_cpu()->runq) != (int32_t)SCHED_TEST_TASKS)
        panic("sched selftest: run queue has %d tasks, expected %u",
              kt_list_count(&this_cpu()->runq), SCHED_TEST_TASKS);
    if (arch_irq_enabled())
        panic("sched selftest: enqueue enabled interrupts");

    /*
     * boot/idle 任务是当前任务。调度切走时必须启动 worker-0；
     * 各 worker 完成测试后从任务上下文退出 QEMU。
     */
    kt_sched_schedule();
    panic("sched selftest: control returned to idle without workers");
}
