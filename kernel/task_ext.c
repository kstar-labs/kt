#include "kt/task_ext.h"
#include "kt/host.h"


static const struct kt_task_ext_ops kthread_ops = {
    .name = "kthread",
};

void kt_task_ext_init_kthread(struct kt_kthread_ext *ext)
{
    if (ext == NULL)
        kt_host_panic("task_ext_init_kthread: null extension");

    ext->base.domain = KT_TASK_DOMAIN_KTHREAD;
    ext->base.ops = &kthread_ops;
    ext->base.flags = 0U;
}
