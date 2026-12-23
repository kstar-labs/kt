#include "kt/host.h"
#include "kt/types.h"

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    (void)fmt;
    __CPROVER_assert(0, "kt_host_panic");
    for (;;) {
    }
}
