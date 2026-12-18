#ifndef KT_TYPES_H
#define KT_TYPES_H

#include "kt/config.h"
#include "ktypes.h"

/*
 * kt 的公共类型定义现在由 ktypes 提供。保留 KT_* 名称是为了兼容现有
 * kt 使用者；新增代码应优先直接使用 ktypes 的类型和宏。
 */
#define KT_ARRAY_SIZE(a) ARRAY_SIZE(a)
#define KT_NORETURN NORETURN
#define KT_USED UNUSED
#define KT_PACKED PACKED
#define KT_ALIGNED(n) ALIGNED(n)
#define KT_STATIC_ASSERT(cond, msg) STATIC_ASSERT(cond, msg)

#endif /* KT_TYPES_H */
