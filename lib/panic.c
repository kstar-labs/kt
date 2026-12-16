#include "panic.h"

#include "arg.h"
#include "console.h"
#include "platform.h"

KT_NORETURN void panic(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    console_write("\nPANIC: ");
    console_vprintf(fmt, ap);
    console_write("\n");
    va_end(ap);

    platform_exit(PLATFORM_EXIT_FAIL);
}
