# logs

每个里程碑的原始串口测试日志快照。`build/` 下的日志会被 `make clean` 删掉，
这里的快照随对应阶段的 tag 一起保留。

- `phase1a-1-smp{1,2,4}.log`：阶段 1a-1 的 `boot-serial` selftest 输出。
