#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "kt/sched_class.h"
#include "kt/task.h"
#include "kt/types.h"

static struct kt_cpu cpu;
static struct kt_task fair_a;
static struct kt_task fair_b;
static struct kt_task rt_fifo;
static struct kt_task rt_rr;
static struct kt_task idle_task;

/*
 * CBMC harness for the fair, RT and idle scheduler-class implementations.
 * It checks queue insertion/pick ordering, fair vruntime accounting, RT
 * priority selection and RR slice expiry. The core scheduler/context switch
 * are outside this harness.
 */
int main(void)
{
    uint32_t p;
    uint32_t w;

    cpu.cpu_index = 0U;
    cpu.current = NULL;
    cpu.idle_task = &idle_task;
    kt_list_init(&cpu.runq);
    kt_list_init(&cpu.sleepq);
    for (p = 0U; p < KT_SCHED_RT_PRIO_LEVELS; p++)
        kt_list_init(&cpu.rt_queue[p]);
    for (w = 0U; w < KT_ARRAY_SIZE(cpu.rt_bitmap); w++)
        cpu.rt_bitmap[w] = 0U;

    fair_a.id = 1U;
    fair_a.state = KT_TASK_STATE_READY;
    fair_a.sched.class = &kt_sched_class_fair;
    fair_a.sched.on_rq = false;
    fair_a.sched.policy = KT_TASK_SCHED_NORMAL;
    fair_a.sched.weight = 1024U;
    fair_a.sched.vruntime = 10U;
    fair_a.cpu.affinity = 0U;

    fair_b.id = 2U;
    fair_b.state = KT_TASK_STATE_READY;
    fair_b.sched.class = &kt_sched_class_fair;
    fair_b.sched.on_rq = false;
    fair_b.sched.policy = KT_TASK_SCHED_NORMAL;
    fair_b.sched.weight = 1024U;
    fair_b.sched.vruntime = 5U;
    fair_b.cpu.affinity = 0U;

    rt_fifo.id = 3U;
    rt_fifo.state = KT_TASK_STATE_READY;
    rt_fifo.sched.class = &kt_sched_class_rt;
    rt_fifo.sched.on_rq = false;
    rt_fifo.sched.policy = KT_TASK_SCHED_FIFO;
    rt_fifo.sched.rt_priority = 10U;
    rt_fifo.cpu.affinity = 0U;

    rt_rr.id = 4U;
    rt_rr.state = KT_TASK_STATE_READY;
    rt_rr.sched.class = &kt_sched_class_rt;
    rt_rr.sched.on_rq = false;
    rt_rr.sched.policy = KT_TASK_SCHED_RR;
    rt_rr.sched.rt_priority = 20U;
    rt_rr.sched.rt_slice = 2U;
    rt_rr.cpu.affinity = 0U;

    idle_task.id = 5U;
    idle_task.state = KT_TASK_STATE_RUNNING;
    idle_task.sched.class = &kt_sched_class_idle;

    kt_sched_class_fair.enqueue(&cpu, &fair_b);
    kt_sched_class_fair.enqueue(&cpu, &fair_a);
    __CPROVER_assert(fair_b.sched.on_rq && fair_a.sched.on_rq,
                     "fair enqueue marks both tasks on_rq");
    __CPROVER_assert(kt_sched_class_fair.pick_next(&cpu) == &fair_b,
                     "fair pick_next selects least vruntime");
    __CPROVER_assert(!fair_b.sched.on_rq, "fair pick removes selected task");
    __CPROVER_assert(fair_a.sched.on_rq, "fair pick retains other task");

    fair_a.state = KT_TASK_STATE_RUNNING;
    fair_a.sched.weight = 1024U;
    fair_a.sched.vruntime = 0U;
    __CPROVER_assert(kt_sched_class_fair.tick(&cpu, &fair_a),
                     "fair tick requests resched");
    __CPROVER_assert(fair_a.sched.vruntime == 1024U,
                     "weight 1024 advances vruntime by 1024");
    fair_a.sched.weight = 2048U;
    fair_a.sched.vruntime = 0U;
    __CPROVER_assert(kt_sched_class_fair.tick(&cpu, &fair_a),
                     "fair tick with weight 2048 requests resched");
    __CPROVER_assert(fair_a.sched.vruntime == 512U,
                     "weight 2048 advances vruntime by 512");

    kt_sched_class_rt.enqueue(&cpu, &rt_fifo);
    kt_sched_class_rt.enqueue(&cpu, &rt_rr);
    __CPROVER_assert(rt_fifo.sched.on_rq && rt_rr.sched.on_rq,
                     "RT enqueue marks both tasks on_rq");
    __CPROVER_assert(kt_sched_class_rt.pick_next(&cpu) == &rt_rr,
                     "RT pick_next selects higher priority");
    __CPROVER_assert(!rt_rr.sched.on_rq, "RT pick removes selected task");
    __CPROVER_assert(rt_fifo.sched.on_rq, "RT pick retains lower priority task");

    rt_rr.state = KT_TASK_STATE_RUNNING;
    __CPROVER_assert(!kt_sched_class_rt.tick(&cpu, &rt_rr),
                     "RR tick does not expire with slice remaining");
    __CPROVER_assert(rt_rr.sched.rt_slice == 1U,
                     "RR tick decrements slice from two");
    __CPROVER_assert(kt_sched_class_rt.tick(&cpu, &rt_rr),
                     "RR tick expires at zero slice");
    __CPROVER_assert(rt_rr.sched.rt_slice == 0U,
                     "RR tick leaves zero slice");

    __CPROVER_assert(kt_sched_class_idle.pick_next(&cpu) == &idle_task,
                     "idle pick_next returns cpu idle task");
    __CPROVER_assert(kt_sched_class_idle.tick(&cpu, &idle_task),
                     "idle tick requests resched");

    return 0;
}
