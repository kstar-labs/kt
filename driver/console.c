#include "console.h"

#include "arg.h"
#include "serial.h"
#include "spinlock.h"
#include "string.h"
#include "types.h"

/*
 * Console serialization: one complete output call holds a global irqsave
 * spinlock.  The raw helpers below do not take the lock, so public functions
 * never recurse into it.  The lock is not reentrant.
 */
static spinlock_t console_spinlock = SPINLOCK_INIT;

void console_init(void)
{
    serial_init();
}

static void console_putc_raw(char c)
{
    serial_putc(c);
}

static void console_write_raw(const char *s)
{
    if (s != NULL)
        serial_write(s);
}

void console_putc(char c)
{
    uint64_t flags;

    spin_lock_irqsave(&console_spinlock, &flags);
    console_putc_raw(c);
    spin_unlock_irqrestore(&console_spinlock, flags);
}

void console_write(const char *s)
{
    uint64_t flags;

    if (s == NULL)
        return;
    spin_lock_irqsave(&console_spinlock, &flags);
    console_write_raw(s);
    spin_unlock_irqrestore(&console_spinlock, flags);
}

static void print_unsigned(uint64_t value, uint32_t base, bool upper)
{
    static const char lower_digits[] = "0123456789abcdef";
    static const char upper_digits[] = "0123456789ABCDEF";
    const char *digits = upper ? upper_digits : lower_digits;
    char buf[32];
    size_t len = 0;

    if (value == 0) {
        console_putc_raw('0');
        return;
    }

    while (value != 0) {
        buf[len++] = digits[value % base];
        value /= base;
    }
    while (len > 0)
        console_putc_raw(buf[--len]);
}

static void print_signed(int64_t value)
{
    uint64_t magnitude;

    if (value < 0) {
        console_putc_raw('-');
        magnitude = (uint64_t)0 - (uint64_t)value;
    } else {
        magnitude = (uint64_t)value;
    }
    print_unsigned(magnitude, 10, false);
}

enum length_modifier {
    LEN_INT,
    LEN_LONG,
    LEN_LLONG,
    LEN_SIZE,
};

static void console_vprintf_raw(const char *fmt, va_list ap)
{
    for (const char *p = fmt; *p != '\0'; p++) {
        enum length_modifier length = LEN_INT;

        if (*p != '%') {
            console_putc_raw(*p);
            continue;
        }

        p++;
        if (*p == '\0')
            break;

        if (*p == 'l') {
            p++;
            length = LEN_LONG;
            if (*p == 'l') {
                p++;
                length = LEN_LLONG;
            }
        } else if (*p == 'z') {
            p++;
            length = LEN_SIZE;
        }

        switch (*p) {
        case '%':
            console_putc_raw('%');
            break;
        case 'c': {
            int c = va_arg(ap, int);
            console_putc_raw((char)c);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            console_write_raw(s != NULL ? s : "(null)");
            break;
        }
        case 'p': {
            void *ptr = va_arg(ap, void *);
            console_write_raw("0x");
            print_unsigned((uint64_t)(uintptr_t)ptr, 16, false);
            break;
        }
        /*
         * The C types below are the SysV x86_64 variadic ABI types selected
         * by the printf length modifier (int / long / long long / size_t).
         * They are not interchangeable with fixed-width typedefs: va_arg
         * must use the exact promoted argument type.
         */
        case 'd': {
            int64_t value;

            if (length == LEN_LONG)
                value = (int64_t)va_arg(ap, long);
            else if (length == LEN_LLONG)
                value = (int64_t)va_arg(ap, long long);
            else if (length == LEN_SIZE)
                value = (int64_t)va_arg(ap, intptr_t);
            else
                value = (int64_t)va_arg(ap, int);
            print_signed(value);
            break;
        }
        case 'u':
        case 'x': {
            uint64_t value;

            if (length == LEN_LONG)
                value = (uint64_t)va_arg(ap, unsigned long);
            else if (length == LEN_LLONG)
                value = (uint64_t)va_arg(ap, unsigned long long);
            else if (length == LEN_SIZE)
                value = (uint64_t)va_arg(ap, size_t);
            else
                value = (uint64_t)va_arg(ap, unsigned int);
            print_unsigned(value, *p == 'x' ? 16 : 10, false);
            break;
        }
        default:
            /* Unsupported conversion: print it literally so it is visible. */
            console_putc_raw('%');
            console_putc_raw(*p);
            break;
        }
    }
}

void console_vprintf(const char *fmt, va_list ap)
{
    uint64_t flags;

    spin_lock_irqsave(&console_spinlock, &flags);
    console_vprintf_raw(fmt, ap);
    spin_unlock_irqrestore(&console_spinlock, flags);
}

void console_printf(const char *fmt, ...)
{
    va_list ap;
    uint64_t flags;

    spin_lock_irqsave(&console_spinlock, &flags);
    va_start(ap, fmt);
    console_vprintf_raw(fmt, ap);
    va_end(ap);
    spin_unlock_irqrestore(&console_spinlock, flags);
}
