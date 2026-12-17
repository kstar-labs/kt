#ifndef KT_TYPES_H
#define KT_TYPES_H

#include "kt/config.h"

/*
 * 第一方代码唯一的官方整数类型集合。
 * 宽度来自编译器，因此目标平台变化时仍能保持正确。
 */
typedef __UINT8_TYPE__ uint8_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;

typedef __INT8_TYPE__ int8_t;
typedef __INT16_TYPE__ int16_t;
typedef __INT32_TYPE__ int32_t;
typedef __INT64_TYPE__ int64_t;

typedef __SIZE_TYPE__ size_t;
typedef __UINTPTR_TYPE__ uintptr_t;
typedef __INTPTR_TYPE__ intptr_t;

typedef _Bool bool;

#ifndef __cplusplus
#define true 1
#define false 0
#endif

#define NULL ((void *)0)

#define KT_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define KT_NORETURN __attribute__((noreturn))
#define KT_USED __attribute__((used))
#define KT_PACKED __attribute__((packed))
#define KT_ALIGNED(n) __attribute__((aligned(n)))
#define KT_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#define offsetof(type, member) __builtin_offsetof(type, member)

#endif /* KT_TYPES_H */
