#include "console.h"

#include "arg.h"
#include "serial.h"
#include "kt/spinlock.h"
#include "string.h"
#include "kt/host.h"
#include "kt/types.h"

/*
 * console 串行化：一次完整的输出调用持有全局 irqsave 自旋锁。
 * 下面的 raw 辅助函数不持锁，因此公共函数不会递归获取该锁。
 * 该锁不可重入。
 */
static kt_spinlock_t console_spinlock = KT_SPINLOCK_INIT;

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

    kt_spin_lock_irqsave(&console_spinlock, &flags);
    console_putc_raw(c);
    kt_spin_unlock_irqrestore(&console_spinlock, flags);
}

void console_write(const char *s)
{
    uint64_t flags;

    if (s == NULL)
        return;
    kt_spin_lock_irqsave(&console_spinlock, &flags);
    console_write_raw(s);
    kt_spin_unlock_irqrestore(&console_spinlock, flags);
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

        const char *modifier = p;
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

        if (*p == '\0') {
            /* 格式串在长度修饰符处结束；按字面打印，不能越过终止符继续扫描。 */
            console_putc_raw('%');
            for (const char *q = modifier; q < p; q++)
                console_putc_raw(*q);
            break;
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
         * 下面的 C 类型是由 printf 长度修饰符选出的 SysV x86_64
         * 变参 ABI 类型（int / long / long long / size_t）。它们
         * 不能与定宽 typedef 互换：va_arg 必须使用经默认提升后的
         * 精确参数类型。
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
            /* 不支持的转换：按字面打印出来以便可见。 */
            console_putc_raw('%');
            console_putc_raw(*p);
            break;
        }
    }
}

void console_vprintf(const char *fmt, va_list ap)
{
    uint64_t flags;

    kt_spin_lock_irqsave(&console_spinlock, &flags);
    console_vprintf_raw(fmt, ap);
    kt_spin_unlock_irqrestore(&console_spinlock, flags);
}

void console_printf(const char *fmt, ...)
{
    va_list ap;
    uint64_t flags;

    kt_spin_lock_irqsave(&console_spinlock, &flags);
    va_start(ap, fmt);
    console_vprintf_raw(fmt, ap);
    va_end(ap);
    kt_spin_unlock_irqrestore(&console_spinlock, flags);
}


#if KT_CONFIG_ENABLE_LOG
void kt_host_log(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    console_vprintf(fmt, ap);
    va_end(ap);
}
#endif
