# kt 同步原语实施计划：completion、semaphore、sleeping rwlock

状态：进行中（分支 `sync-primitives`）。  
目标：在不新增 host port、不改变调度器核心的前提下，为 kt 增加三个可复用同步原语，并使用测试先行的方式推进。

## 1. 范围与约束

### 目标

- `kt_completion`：一次性完成事件，支持单次完成、全部完成、超时和 `try_wait`；
- `kt_sem`：计数信号量，支持阻塞获取、非阻塞获取、超时获取和 IRQ 安全释放；
- `kt_rwlock`：可睡眠读写锁，多 reader 并发、单 writer 独占、writer 优先；
- 为三者提供语义测试和性能测试；
- 对 rwlock 先使用 mutex 作为基线测量性能，再实现 rwlock 并比较；
- 更新 kt 文档和版本，保持现有回归通过。

### 非目标

- PI semaphore / PI rwlock；
- spin rwlock；
- lockdep；
- rwlock 递归读、读锁升级、写锁降级；
- 动态内存分配；
- NMI 支持；
- 通用 timer callback；
- CPU 热插拔。

### 硬性约束

- 不新增 `kt_host_*` 或 `kt_port_*` 接口；
- host contract 保持 `kt-host-1`；
- 所有对象由调用者提供，kt 不做动态分配；
- 阻塞操作只能在普通任务上下文、`preempt_count == 0`、本地中断使能时调用；
- 唤醒操作只做记账和唤醒，永不调度，可在 IRQ 上下文调用；
- 原语内部锁顺序固定为：**原语内部 spinlock → CPU rq_lock**；
- 不新增调度器特性，不改变现有 fair/RT/idle 行为。

## 2. 公共 API 和语义

### 2.1 completion

```c
typedef struct kt_completion { ... } kt_completion_t;

void kt_completion_init(kt_completion_t *c);
void kt_completion_wait(kt_completion_t *c);
bool kt_completion_wait_timeout(kt_completion_t *c, uint32_t timeout_ticks);
bool kt_completion_try_wait(kt_completion_t *c);
void kt_completion_complete(kt_completion_t *c);
void kt_completion_complete_all(kt_completion_t *c);
bool kt_completion_done(kt_completion_t *c);
```

- `complete()` 递增完成计数并唤醒一个等待者；
- `wait()` 消费一个完成计数；没有完成时阻塞；
- `complete_all()` 设置持久完成状态并唤醒所有等待者；
- `wait_timeout()` 超时返回 false；
- `try_wait()` 不阻塞地消费；
- `done()` 只查询不消费；
- 只有确认没有等待者后才能重新 `init()`；
- `complete()`/`complete_all()` 可在 IRQ 上下文调用。

### 2.2 semaphore

```c
typedef struct kt_sem { ... } kt_sem_t;

void kt_sem_init(kt_sem_t *sem, uint32_t initial_count);
void kt_sem_down(kt_sem_t *sem);
bool kt_sem_trydown(kt_sem_t *sem);
bool kt_sem_down_timeout(kt_sem_t *sem, uint32_t timeout_ticks);
void kt_sem_up(kt_sem_t *sem);
```

- `count` 是权威状态；
- `down()` 在计数大于 0 时减一并返回，否则阻塞；
- `up()` 增加计数并唤醒一个有效等待者；
- 计数溢出视为编程错误，直接 panic；
- 等待者被唤醒后重新检查计数，不假设自己已经获得一个计数；
- 不保证严格 FIFO；需要所有权公平的场景使用 mutex/rt_mutex；
- `down()`/`down_timeout()` 只能在任务上下文调用，`up()` 可在 IRQ 上下文调用。

### 2.3 sleeping rwlock

```c
typedef struct kt_rwlock { ... } kt_rwlock_t;

void kt_rwlock_init(kt_rwlock_t *rw);
void kt_rwlock_read_lock(kt_rwlock_t *rw);
void kt_rwlock_read_unlock(kt_rwlock_t *rw);
void kt_rwlock_write_lock(kt_rwlock_t *rw);
void kt_rwlock_write_unlock(kt_rwlock_t *rw);
bool kt_rwlock_read_trylock(kt_rwlock_t *rw);
bool kt_rwlock_write_trylock(kt_rwlock_t *rw);
```

- 多 reader 可并发持有；
- writer 独占；
- 有 writer 正在等待时，新 reader 阻塞（writer 优先）；
- 最后一个 reader 释放后若存在等待 writer，唤醒一个 writer；
- writer 释放后优先唤醒等待 writer，否则唤醒等待 reader；
- 不保证严格 FIFO；之后如需严格公平可另做 phase-fair 设计；
- 不支持递归读、读锁升级、写锁降级；
- 不支持 PI；
- 第一版不支持超时；
- 阻塞操作只能在任务上下文调用。

## 3. 测试先行策略

先提交测试，再提交实现。测试分三类：

1. **语义测试**：每个原语的行为、上下文约束和竞争条件；
2. **SMP 压力测试**：多任务、多 CPU 下的唤醒、超时和竞争；
3. **性能测试**：rwlock 的 mutex 基线和 rwlock 对比。

测试不会只验证“能编译”，还必须检查：

- 等待者确实阻塞并在正确条件下被唤醒；
- 超时和信号竞争不会丢失计数/唤醒；
- IRQ 中 `up()`/`complete()` 不调度但能唤醒任务；
- 释放路径只唤醒一个 writer 或一批 reader；
- SMP 下没有重复计数、丢失唤醒或错误互斥；
- 所有新增路径保持现有 kt selftest 通过。

### 3.1 rwlock mutex 基线性能测试

在实现 rwlock 之前，先使用现有 `kt_mutex` 实现相同临界区的基线：

- 4 个 reader 任务固定到 4 个 CPU；
- 每个任务执行相同次数的 read-only 临界区访问；
- 临界区内读取共享值、更新本地校验和，并调用 `kt_sched_yield()` 放大持有时间；
- 统计：

  - 总时间（ns）；
  - 每操作时间（ns/op）；
  - 总操作数（ops）；
  - 每个任务的校验和。

该测试作为 `mutex` 基线先运行并记录结果。实现 `kt_rwlock` 后添加相同负载的 rwlock 版本，使用相同任务数、CPU 数和迭代次数比较：

- read-only 负载应体现 reader 并行度差异；
- 混合负载另外测试 writer 进入后的互斥和唤醒行为。

不对性能结果做硬编码断言；性能对比用于观测和文档记录，功能正确性才通过/失败判定。QEMU/KVM 的噪声需要在比较时说明。

## 4. 推进步骤

### Phase 0：计划和测试骨架

- 保存本计划文档；
- 创建本分支；
- 添加测试头文件/测试文件骨架和测试命令；
- 先用 mutex 跑通 rwlock 基线性能测试并记录结果。

### Phase 1：completion

- 先写 completion 语义测试；
- 实现 `include/kt/completion.h` 和 `kernel/locking/completion.c`；
- 检查单核语义、超时、IRQ 完成和 SMP 竞争；
- 更新文档。

### Phase 2：semaphore

- 先写 semaphore 语义测试；
- 实现 `include/kt/sem.h` 和 `kernel/locking/sem.c`；
- 检查初始计数、阻塞/唤醒、超时、计数溢出和 SMP 竞争；
- 更新文档。

### Phase 3：rwlock

- 先写 rwlock 语义测试；
- 实现 `include/kt/rwlock.h` 和 `kernel/locking/rwlock.c`；
- 跑读者并发、writer 独占、writer 优先、最后 reader 唤醒 writer 等测试；
- 跑与 mutex 基线相同参数的 rwlock 性能测试并记录对比；
- 更新文档。

### Phase 4：集成、回归和发布

- 把新头文件加入 `include/kt/kt.h`；
- 把新实现加入单头生成和 `kpm/kt_impl.c` 的源列表；
- 添加 Makefile 测试入口和 selftest 分发；
- 运行：
  - 现有 kt 全量测试；
  - SMP 1 / 4 / 8 矩阵；
  - `check-release`；
  - `check-single-header`；
  - `check-core-portability`；
- 更新 README 能力表；
- 版本从 `0.1.0` 升到 `0.2.0`，host contract 保持 `kt-host-1`；
- 通过评审后更新标签/分支，再决定是否更新 mykernel 的 kt pin。

### Phase 5：测试加固

- completion/semaphore 多等待者、多完成计数；
- 参考宿主软件中断 trap 上下文中的 `up()`、`complete()`、`complete_all()`、
  `trydown()`、`try_wait()`；
- unpinned/timed waiter 在阻塞期间迁移；
- timeout 与 signal 交错压力测试（成功数 + 残留计数 == 信号数）；
- rwlock 多 reader/multi-writer 并发压力与互斥不变量；
- rwlock 混合读写性能（3 reader + 1 writer）；
- 把新增测试纳入 `test-review` 的 `test-sync-primitives` 聚合入口。

## 5. 验收标准

- 三个原语 API 和语义与本文一致；
- 新增测试全部通过；
- 现有 kt selftest 全部通过；
- SMP 压力测试通过；
- completion/semaphore 的 IRQ 唤醒路径通过；
- rwlock 的读写互斥、reader 并发和 writer 优先测试通过；
- mutex 基线数据和 rwlock 对比数据已记录；
- 单头、release、portability 检查通过；
- 多等待者、IRQ 上下文、迁移、rwlock 压力和混合读写性能测试通过；
- 没有新增 host port，没有改变 `kt-host-1`。

## 6. 当前状态记录

- 计划已创建；
- mutex 基线测试已完成；
- completion、semaphore、sleeping rwlock 已完成并通过语义测试；
- mutex vs rwlock 的 read-only 性能对比已完成；
- 现有 kt 回归、SMP 1/4/8 boot matrix 和发布边界检查已通过；
- 新增多等待者、IRQ 上下文、迁移、rwlock 压力和混合读写性能测试通过；
- 版本已更新到 0.2.0，host contract 保持 `kt-host-1`；
- 分支待评审，尚未合并到 main 或打 tag。

### 2026-12-23 mutex 基线

环境：QEMU x86_64，KVM，SMP=4，4 个 pinned reader，每个执行 5000 次
read-only 临界区访问，临界区内执行一次 `kt_sched_yield()`，共 20000 次操作。

连续 5 次运行：

| run | elapsed_ms | ns/op | ops/s |
|---|---:|---:|---:|
| 1 | 38.877 | 1943 | 514447 |
| 2 | 33.474 | 1673 | 597475 |
| 3 | 53.169 | 2658 | 376159 |
| 4 | 38.187 | 1909 | 523741 |
| 5 | 54.617 | 2730 | 366185 |

中位数约为 38.9 ms、1.94 us/op、0.51 M ops/s；范围约 33.5–54.6 ms。
KVM/QEMU 抖动明显，因此后续 rwlock 比较必须使用相同 SMP、任务数、迭代数、
临界区和测量方法，并采用相同次数重复运行，不把单次结果作为机制性结论。

### Phase 1 completion 记录

- 2026-12-23：先提交测试 `805ba04 test: add completion semantics selftest`；
- 随后提交实现 `94dd0ca feat: add completion primitive`；
- `make SMP=4 test-completion` 通过，覆盖计数累积、单次唤醒、`complete_all`、
  超时和跨 CPU 唤醒；
- 尚未单独验证真实的 IRQ 上下文中的 `complete()`，但实现路径只使用
  `kt_spin_lock_irqsave()` 和 `kt_task_unblock()`，没有调度或阻塞调用。

### Phase 2 semaphore 记录

- 2026-12-23：先提交测试 `cbbc402 test: add semaphore semantics selftest`；
- 随后提交实现 `b2a8358 feat: add semaphore primitive`；
- `make SMP=4 test-sem` 通过，覆盖计数、trydown、阻塞/唤醒、超时、计数消费
  和跨 CPU 唤醒；
- 等待顺序不保证 FIFO；真实 IRQ 上下文中的 `up()` 未单独跑运行时用例，代码
  路径只使用 IRQ-safe 的 spinlock 和 `kt_task_unblock()`。

### Phase 3 rwlock 记录

- 2026-12-23：先提交测试 `bce9bad test: add sleeping rwlock semantics selftest`；
- 随后提交实现 `a558f7a feat: add sleeping rwlock`；
- `make SMP=4 test-rwlock` 通过，覆盖 trylock、四个 reader 同时持锁、
  writer 优先、最后一个 reader 交接 writer、writer 释放后唤醒 reader；
- 性能对比提交 `ebb2c1d test: compare mutex and rwlock performance`；
- `make SMP=4 test-rwlock-bench` 通过。

### mutex vs rwlock 同负载对比

参数与 mutex 基线一致：SMP=4、4 个 pinned reader、每个 5000 次、read-only
临界区、每次临界区内一次 `kt_sched_yield()`。每次运行先跑 mutex，再跑 rwlock。

| run | mutex_ms | rwlock_ms | speedup |
|---|---:|---:|---:|
| 1 | 51.059 | 6.802 | 7.50x |
| 2 | 49.869 | 7.083 | 7.04x |
| 3 | 50.325 | 5.210 | 9.65x |
| 4 | 48.559 | 7.201 | 6.74x |
| 5 | 48.888 | 7.225 | 6.76x |

中位数约为 mutex 49.9 ms、rwlock 7.08 ms、约 **7.04x**；范围 6.74x–9.65x。
该结果只代表 read-only 负载；混合读写负载尚未做性能测量。KVM 抖动明显，
应以同一次运行中的 mutex/rwlock 比值和中位数为主，不把单次绝对时间当作
机制性结论。

### Phase 4 回归记录

- `make test-review` 通过（覆盖现有调度、锁、时间、生命周期审查测试）；
- `make test-matrix TEST_SMP_MATRIX="1 4 8"` 通过；
- 新增测试验证：
  - `make SMP=4 test-completion` 通过；
  - `make SMP=4 test-sem` 通过；
  - `make SMP=4 test-rwlock` 通过；
  - `make SMP=4 test-rwlock-bench` 通过；
- `check-release`、`check-single-header`、`check-core-portability`、`check-link`
  全部通过；
- 当前剩余风险：真实 IRQ 上下文中的 `up()/complete()/complete_all()` 未做独立
  运行时注入测试；rwlock 的 writer 优先是基本协议验证，未做长时间公平性压力测试；
  性能对比只覆盖 read-only 负载。

### Phase 5 测试加固记录

- 新增测试：
  - `test-sync-multi`：4 个 completion waiter / 4 个 sem waiter 的多计数；
  - `test-sync-irq`：用参考宿主软件中断向量 0x81 进入 trap 上下文，验证
    completion complete/complete_all、semaphore up、try_wait/trydown；
  - `test-sync-migration`：unpinned timed 等待者在阻塞期间迁移后仍能正确唤醒/超时；
  - `test-sync-timeout-race`：completion/semaphore 的 timeout 与 signal 交错，
    验证“成功次数 + 残留计数 == 信号次数”；
  - `test-rwlock-stress`：4 reader + 2 writer、unpinned、互斥不变量；
  - `test-rwlock-mixed-bench`：3 reader + 1 writer 的 mutex/rwlock 性能对比；
- `test-rwlock` 增加 `read_trylock()` 不得越过等待 writer 的检查；
- 修复测试 dispatcher 的 `rwlock-stress` 前缀匹配问题（不是库本身问题）；
- 参考宿主增加 test-only 软件中断向量 `0x81`（`trap_test_irq_install/trigger`），
  不改变 kt 公共 API；
- `make test-sync-primitives` 已加入 `test-review` 聚合回归。

新增混合读写 5 次运行中位数：

| 项目 | 中位数 |
|---|---:|
| mutex | 约 39.3 ms |
| rwlock | 约 14.1 ms |
| speedup | 约 2.87x |

read-only 对比仍使用之前的 5 次结果（约 7.04x）。混合负载下 writer 优先和
有限 writer 迭代会影响 reader 并发收益，因此不能把 read-only 比值直接套用到
writer-heavy 场景。

最终验证：

- `make test-sync-primitives` 通过（10 个测试目标）；
- `make test-review` 通过（已包含 `test-sync-primitives`）；
- `make test-matrix TEST_SMP_MATRIX="1 4 8"` 通过；
- `test-sync-timeout-race` 和 `test-rwlock-stress` 各重复运行 3 次通过；
- `test-rwlock-stress SMP=8` 通过；
- `check-release`、`check-single-header`、`check-core-portability`、`check-link`
  通过。

后续每完成一个阶段，在此追加测量结果、提交和剩余风险。
