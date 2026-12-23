# Scheduler / IRQ TLA+ model（下一阶段）

当前只建立结构和属性清单，尚未提交模型。建议先做 2 CPU、3 任务的模型，再扩大。

## 计划状态变量

- 每个 CPU 的 `current`、`runq`、`need_resched`、`rq_lock`、`irq_depth`；
- 每个任务的状态（NEW/READY/RUNNING/BLOCKED/DEAD）、所在 CPU、队列成员关系；
- timer tick / hrtimer 抽象和可注入的 IRQ 动作；
- 迁移/亲和性、blocking wait 和 wake 事件。

## 计划动作

- enqueue / dequeue / schedule；
- tick、timer IRQ、resched IPI、trap 返回；
- block / unblock / timeout；
- 任务迁移和 idle pull；
- IRQ 进入/退出和 preempt_count 变化。

## 计划安全性质

- 每个 CPU 只有一个 current，且 current 为 RUNNING；
- READY 任务在 runqueue，BLOCKED 任务不在 runqueue；
- 无重复入队、无丢失唤醒、无非法迁移；
- `rq_lock` 保护共享状态，IRQ 交错不破坏 current/状态；
- 空闲任务不在普通 runqueue；
- IRQ 上下文不会进入阻塞路径。

Liveness、公平性和 timer deadline 可以先作为后续独立性质。
