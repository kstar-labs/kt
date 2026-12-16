#include "task_ext.h"

#include "panic.h"

static const struct task_ext_ops kthread_ops = {
    .name = "kthread",
};

void task_ext_init_kthread(struct kthread_ext *ext)
{
    if (ext == NULL)
        panic("task_ext_init_kthread: null extension");

    ext->base.domain = TASK_DOMAIN_KTHREAD;
    ext->base.ops = &kthread_ops;
    ext->base.flags = 0U;
}
