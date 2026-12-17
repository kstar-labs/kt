#include "selftest.h"

#include "console.h"
#include "cpu.h"
#include "kt/atomic.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/task_ext.h"
#include "kt/timer.h"
#include "kt/types.h"
#include "kt/waitqueue.h"
#include "panic.h"
#include "platform.h"

/*
 * P1 验收：外部任务存储池、任务创建回收、以及调用方提供的执行域扩展。
 *
 * 使用两个由测试静态提供的任务槽，验证：
 *   - kt_task_storage_configure() 提供的 task/ext/stack 数组真正被使用；
 *   - 运行时开始后不能再次更换存储；
 *   - 外部池满时创建返回 NULL，join 后槽位恢复；
 *   - kt_task_create_with_ext() 挂接的 ext 会在退出/回收时收到 detach/release；
 *   - 任务槽位复用时 generation 递增，旧句柄不会作用到新任务。
 */
#define API_TASK_SLOTS  2U
#define API_TASK_STACK  16384U

static struct kt_task api_task_pool[API_TASK_SLOTS] KT_ALIGNED(16);
static struct kt_kthread_ext api_ext_pool[API_TASK_SLOTS] KT_ALIGNED(16);
static uint8_t api_task_stacks[API_TASK_SLOTS][API_TASK_STACK] KT_ALIGNED(16);

static kt_wait_queue_t api_wake_wq;
static volatile uint32_t api_go;

struct api_mock_ext {
    struct kt_task_ext base;
    uint32_t detach_count;
    uint32_t release_count;
};

static struct api_mock_ext api_mock;

static bool api_go_ready(void *arg)
{
    (void)arg;
    return api_go != 0U;
}

static void api_set_go(void *arg)
{
    (void)arg;
    api_go = 1U;
}

static void api_park_entry(void *arg)
{
    (void)arg;
    if (!kt_wait_queue_wait(&api_wake_wq, api_go_ready, NULL, 0U))
        panic("review-api: park wait returned false");
    kt_task_exit(0);
}

static void api_mock_entry(void *arg)
{
    (void)arg;
    kt_task_exit(0);
}

static void api_mock_detach(struct kt_task *task)
{
    if (task == NULL || task->ext != &api_mock.base)
        panic("review-api: mock detach on wrong task");
    kt_atomic_fetch_add_u32(&api_mock.detach_count, 1U);
}

static void api_mock_release(struct kt_task_ext *ext)
{
    if (ext != &api_mock.base)
        panic("review-api: mock release on wrong extension");
    kt_atomic_fetch_add_u32(&api_mock.release_count, 1U);
}

static const struct kt_task_ext_ops api_mock_ops = {
    .name = "review-api-ext",
    .detach = api_mock_detach,
    .release = api_mock_release,
};

static struct kt_task *api_create_kthread(void (*entry)(void *), const char *name)
{
    struct kt_task_attr attr = {
        .cpu = 0U,
        .pinned = true,
        .policy = KT_TASK_SCHED_FIFO,
        .rt_priority = 80U,
    };

    return kt_task_create_kthread(entry, NULL, &attr, name);
}

static void api_join_ok(struct kt_task *task, const char *what)
{
    int status = -1;

    if (!kt_task_join(task, &status) || status != 0)
        panic("review-api: join %s failed", what);
}

static void api_controller_entry(void *arg)
{
    struct kt_task_attr attr = {
        .cpu = 0U,
        .pinned = true,
        .policy = KT_TASK_SCHED_NORMAL,
        .rt_priority = 0U,
    };
    struct kt_task *park;
    struct kt_task *extra;
    struct kt_task_handle park_handle;
    struct kt_task_handle ext_handle;
    struct kt_task_handle fair_handle;
    struct kt_task_handle self_handle;
    struct kt_task_attr fair_attr = {
        .cpu = 0U,
        .pinned = true,
        .policy = KT_TASK_SCHED_NORMAL,
        .rt_priority = 0U,
    };
    int handle_status = -1;

    (void)arg;

    /*
     * 控制器 + park 占满两个外部槽位；第三个创建必须失败。
     * controller 是 RT 任务，在它主动阻塞前 park 还不会运行。
     */
    park = api_create_kthread(api_park_entry, "api-park");
    if (park == NULL)
        panic("review-api: park allocation failed");
    if (!kt_task_handle_from_task(park, &park_handle))
        panic("review-api: park handle conversion failed");
    if (!kt_task_handle_from_current(&self_handle) ||
        !kt_task_handle_is_valid(self_handle))
        panic("review-api: current task handle invalid");
    if (kt_task_handle_join(self_handle, &handle_status))
        panic("review-api: self handle join succeeded");
    kt_sched_enqueue(park);

    extra = kt_task_create_on(0U, api_mock_entry, NULL, "api-overflow");
    if (extra != NULL)
        panic("review-api: external storage beyond capacity succeeded");

    kt_wait_queue_signal_all(&api_wake_wq, api_set_go, NULL);
    api_join_ok(park, "park task");
    if (kt_task_handle_is_valid(park_handle))
        panic("review-api: stale park handle still valid after join");
    if (kt_task_handle_join(park_handle, &handle_status))
        panic("review-api: stale park handle joined after join");

    /* 槽位回收后，用同一个外部槽位挂接调用方提供的执行域扩展。 */
    api_mock.base.domain = KT_TASK_DOMAIN_KTHREAD;
    api_mock.base.ops = &api_mock_ops;
    api_mock.base.flags = 0U;
    api_mock.detach_count = 0U;
    api_mock.release_count = 0U;

    if (!kt_task_create_handle(&attr, api_mock_entry, NULL, &api_mock.base,
                               "api-ext", &ext_handle))
        panic("review-api: handle with_ext allocation failed");
    if (park_handle.slot != ext_handle.slot)
        panic("review-api: external slot was not reused as expected");
    if (park_handle.generation == ext_handle.generation)
        panic("review-api: generation did not advance on slot reuse");
    if (kt_task_handle_is_valid(park_handle))
        panic("review-api: stale park handle valid after slot reuse");
    if (kt_task_handle_join(park_handle, &handle_status))
        panic("review-api: stale park handle joined after slot reuse");
    if (kt_task_handle_set_affinity(park_handle, 0U) ||
        kt_task_handle_enqueue(park_handle))
        panic("review-api: stale handle operation succeeded");

    if (!kt_task_handle_enqueue(ext_handle))
        panic("review-api: handle enqueue failed");
    if (!kt_task_handle_join(ext_handle, &handle_status) || handle_status != 0)
        panic("review-api: handle join failed");
    if (kt_task_handle_is_valid(ext_handle))
        panic("review-api: joined handle still valid");

    /* 有效句柄上的 weight/affinity/enqueue/join 也必须走通。 */
    if (!kt_task_create_handle(&fair_attr, api_mock_entry, NULL, NULL,
                               "api-handle-fair", &fair_handle))
        panic("review-api: fair handle task creation failed");
    if (!kt_task_handle_set_weight(fair_handle, 2048U))
        panic("review-api: handle set_weight failed");
    if (!kt_task_handle_set_affinity(fair_handle, 0U))
        panic("review-api: handle set_affinity failed");
    if (!kt_task_handle_enqueue(fair_handle))
        panic("review-api: fair handle enqueue failed");
    if (!kt_task_handle_join(fair_handle, &handle_status) ||
        handle_status != 0)
        panic("review-api: fair handle join failed");
    if (kt_task_handle_is_valid(fair_handle))
        panic("review-api: fair handle still valid after join");

    if (kt_atomic_load_acquire_u32(&api_mock.detach_count) != 1U ||
        kt_atomic_load_acquire_u32(&api_mock.release_count) != 1U)
        panic("review-api: custom extension callbacks missing (detach=%u release=%u)",
              kt_atomic_load_acquire_u32(&api_mock.detach_count),
              kt_atomic_load_acquire_u32(&api_mock.release_count));

    console_write("TEST PASS: review-api-storage\n");
    console_write("TEST PASS: review-api-handles\n");
    console_write("TEST PASS: review-api-ext\n");
    console_write("TEST PASS: review-api\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_review_api(void)
{
    struct kt_task_storage storage;
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("review-api selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("review-api selftest requires a quiescent setup");

    storage.tasks = api_task_pool;
    storage.kthread_exts = api_ext_pool;
    storage.stacks = &api_task_stacks[0][0];
    storage.task_count = API_TASK_SLOTS;
    storage.stack_size = API_TASK_STACK;

    struct kt_task_storage bad_storage = storage;
    bad_storage.stacks = &api_task_stacks[0][1]; /* intentionally misaligned */
    if (kt_task_storage_configure(&bad_storage))
        panic("review-api: misaligned storage accepted");

    if (!kt_task_storage_configure(&storage))
        panic("review-api: storage configure failed");

    kt_wait_queue_init(&api_wake_wq);
    api_go = 0U;

    kt_task_init_boot();

    /* 进入运行时后存储池必须固定。 */
    if (kt_task_storage_configure(&storage))
        panic("review-api: storage reconfigured after boot init");

    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    controller = api_create_kthread(api_controller_entry, "api-controller");
    if (controller == NULL)
        panic("review-api: controller allocation failed");
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
