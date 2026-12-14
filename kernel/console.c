#include "console.h"

#include "arg.h"
#include "serial.h"
#include "string.h"
#include "types.h"

void console_init(void)
{
    serial_init();
}

void console_putc(char c)
{
    serial_putc(c);
}

void console_write(const char *s)
{
    if (s == NULL)
        return;
    serial_write(s);
}

static void print_unsigned(uint64_t value, uint32_t base, bool upper)
{
    static const char lower_digits[] = "0123456789abcdef";
    static const char upper_digits[] = "0123456789ABCDEF";
    const char *digits = upper ? upper_digits : lower_digits;
    char buf[32];
    size_t len = 0;

    if (value == 0) {
        console_putc('0');
        return;
    }

    while (value != 0) {
        buf[len++] = digits[value % base];
        value /= base;
    }
    while (len > 0)
        console_putc(buf[--len]);
}

static void print_signed(int64_t value)
{
    uint64_t magnitude;

    if (value < 0) {
        console_putc('-');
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

void console_vprintf(const char *fmt, va_list ap)
{
    for (const char *p = fmt; *p != '\0'; p++) {
        enum length_modifier length = LEN_INT;

        if (*p != '%') {
            console_putc(*p);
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
            console_putc('%');
            break;
        case 'c': {
            int c = va_arg(ap, int);
            console_putc((char)c);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            console_write(s != NULL ? s : "(null)");
            break;
        }
        case 'p': {
            void *ptr = va_arg(ap, void *);
            console_write("0x");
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
            console_putc('%');
            console_putc(*p);
            break;
        }
    }
}

void console_printf(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    console_vprintf(fmt, ap);
    va_end(ap);
}
