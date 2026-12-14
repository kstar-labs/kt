#ifndef TASK_LAB_TYPES_H
#define TASK_LAB_TYPES_H

/*
 * The only official integer type set for first-party code.
 * Widths come from the compiler so they stay correct if the target changes.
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

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define NORETURN __attribute__((noreturn))
#define USED __attribute__((used))
#define PACKED __attribute__((packed))
#define ALIGNED(n) __attribute__((aligned(n)))

#define offsetof(type, member) __builtin_offsetof(type, member)

#endif /* TASK_LAB_TYPES_H */
