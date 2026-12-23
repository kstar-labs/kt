#ifndef KT_KT_H
#define KT_KT_H

/*
 * kt 公共头聚合入口。
 *
 * 只想使用整个模块的宿主可以包含这个头；需要最小依赖的宿主仍可按功能
 * 包含具体头文件（例如只包含 kt/task.h 与 kt/sched.h）。
 */
#include "kt/config.h"
#include "kt/version.h"
#include "kt/types.h"
#include "kt/atomic.h"
#include "kt/list.h"
#include "kt/spinlock.h"
#include "kt/preempt.h"
#include "kt/mutex.h"
#include "kt/rt_mutex.h"
#include "kt/waitqueue.h"
#include "kt/completion.h"
#include "kt/sem.h"
#include "kt/rwlock.h"
#include "kt/kernel_cpu.h"
#include "kt/cpu_port.h"
#include "kt/kernel_port.h"
#include "kt/sched_prio.h"
#include "kt/sched_class.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/task_ext.h"
#include "kt/time.h"
#include "kt/time_port.h"
#include "kt/timer.h"
#include "kt/hrtimer.h"
#include "kt/host.h"

#endif /* KT_KT_H */
