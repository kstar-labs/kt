#include "string.h"

void *memset(void *dst, int value, size_t count)
{
    uint8_t *p = dst;

    while (count-- > 0)
        *p++ = (uint8_t)value;

    return dst;
}

void *memcpy(void *dst, const void *src, size_t count)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    while (count-- > 0)
        *d++ = *s++;

    return dst;
}

int memcmp(const void *lhs, const void *rhs, size_t count)
{
    const uint8_t *a = lhs;
    const uint8_t *b = rhs;

    while (count-- > 0) {
        if (*a != *b)
            return (int)*a - (int)*b;
        a++;
        b++;
    }
    return 0;
}

size_t strlen(const char *s)
{
    const char *p = s;

    while (*p != '\0')
        p++;
    return (size_t)(p - s);
}

int strcmp(const char *lhs, const char *rhs)
{
    while (*lhs != '\0' && *lhs == *rhs) {
        lhs++;
        rhs++;
    }
    return (int)(uint8_t)*lhs - (int)(uint8_t)*rhs;
}

bool str_contains(const char *haystack, const char *needle)
{
    if (*needle == '\0')
        return true;

    for (; *haystack != '\0'; haystack++) {
        size_t i = 0;

        while (needle[i] != '\0' && haystack[i] == needle[i])
            i++;
        if (needle[i] == '\0')
            return true;
    }
    return false;
}
