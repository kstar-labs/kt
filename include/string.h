#ifndef TASK_LAB_STRING_H
#define TASK_LAB_STRING_H

#include "kt/types.h"

void *memset(void *dst, int value, size_t count);
void *memcpy(void *dst, const void *src, size_t count);
int memcmp(const void *lhs, const void *rhs, size_t count);

size_t strlen(const char *s);
int strcmp(const char *lhs, const char *rhs);

/* 子串检测。当 `needle` 出现在 `haystack` 中时返回 true。 */
bool str_contains(const char *haystack, const char *needle);

#endif /* TASK_LAB_STRING_H */
