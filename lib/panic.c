#include "panic.h"

#include "arg.h"
#include "console.h"
#include "platform.h"
#include "kt/host.h"

static KT_NORETURN void panic_v(const char *fmt, va_list ap)
{
    console_write("\nPANIC: ");
    console_vprintf(fmt, ap);
    console_write("\n");
    platform_exit(PLATFORM_EXIT_FAIL);
}

KT_NORETURN void panic(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    panic_v(fmt, ap);
    va_end(ap);
}

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    panic_v(fmt, ap);
    va_end(ap);
}
