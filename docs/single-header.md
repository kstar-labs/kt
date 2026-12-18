# 单头发布（STB 风格）

运行时源码仍然是 `include/kt/` + `kernel/`，并依赖共享的 `ktypes.h`。单头
`kt.h` 是生成产物：

```sh
make single-header        # 生成 build/single-header/kt.h
make check-single-header  # 编译/链接生成的单头
```

生成器是 [tools/amalgamate.py](../tools/amalgamate.py)。它按公共头的 include
依赖做拓扑排序，合并公共声明，把私有头文件和 `kernel/**/*.c` 放到
`#ifdef KT_IMPLEMENTATION` 中，并去掉所有模块内部的 `#include`。`ktypes.h`
是允许的显式外部依赖，生成器会保留它的 `#include`；其他不在
`include/kt + kernel` 内的 include、公共头依赖私有头、或 include 环会直接失败，
避免静默生成一个依赖不明的文件。

生成文件顶部带有版本号和 LICENSE 文本，同时包含如下说明（实际使用方式）：

```c
/* 只能在一个翻译单元里实例化实现 */
#define KT_IMPLEMENTATION
#include "kt.h"

/* 其他翻译单元只包含声明 */
#include "kt.h"
```

## 约束

- **只有一个实现翻译单元。** 多个 TU 定义 `KT_IMPLEMENTATION` 会在链接时产生重复
  符号。
- **不能把实现改成每 TU 一份 `static`。** 任务池、每 CPU 状态、锁和时间状态必须
  是全局共享的一份；每个 TU 各有一份副本会破坏 SMP 调度。
- **所有 TU 使用相同的 `KT_CONFIG_*`。** 配置会影响结构体、容量、每 CPU 数组和
  可选宿主服务。`-D` 覆盖必须在所有包含 `kt.h` 的 TU 中保持一致。
- **需要 ktypes.h 在 include 搜索路径中。** 生成单头时 `ktypes.h` 的 include
  会被保留，`kt/types.h` 只把历史 `KT_*` 宏映射到 ktypes 宏。
- **host/port 仍然由宿主实现。** 单头包含 `kt_port_*`、`kt_port_time_*` 和
  `kt_host_*` 的声明；宿主仍需实现这些函数。日志/延迟观测按
  `KT_CONFIG_ENABLE_LOG` / `KT_CONFIG_ENABLE_LATENCY` 决定是否必需。
- **当前按 C11 使用。** 代码使用 C11 的指定初始化、`_Alignof` 等语法；没有承诺
  C++ 兼容。
- **不要在同一 TU 中混用旧的 `include/kt/*.h` 和生成的 `kt.h`。** 单头内部仍保留
  各公共头的 include guard；混用可能跳过需要的声明。

单头实现会被当成一个统一编译单元（unity build）：原来各 `.c` 的文件作用域
`static` 名称必须互不冲突。当前生成检查会通过编译发现这类冲突。

## 检查内容

`make check-single-header` 在临时目录中执行：

1. 一个 TU 定义 `KT_IMPLEMENTATION` 并包含生成的 `kt.h`；
2. 一个只包含声明的 TU 连续包含两次 `kt.h`，验证声明模式和 include guard；
3. 使用 [tests/minimal_host_stub.c](../tests/minimal_host_stub.c) 的最简
   host stub，以同样的配置编译；
4. 用 `-nostdlib` 链接，分别验证最小配置、开启日志/延迟/多 CPU 配置，以及
   内置 CPU port 配置。

`make test-review` 会自动运行 `make check-single-header`。
