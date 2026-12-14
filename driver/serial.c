#include "serial.h"

#include "arch/x86_64/io.h"
#include "types.h"

/* COM1 base port.  QEMU always provides it with -serial. */
#define COM1_PORT 0x3F8U

#define UART_THR 0U /* transmit holding register (DLAB=0) */
#define UART_IER 1U
#define UART_FCR 2U
#define UART_LCR 3U
#define UART_MCR 4U
#define UART_LSR 5U

#define UART_LCR_DLAB 0x80U
#define UART_LCR_8N1  0x03U
#define UART_FCR_14   0xC7U /* enable + clear RX/TX + 14-byte trigger */
#define UART_MCR_OP   0x0BU /* DTR + RTS + OUT2 */
#define UART_LSR_THRE 0x20U /* transmitter holding register empty */

static void serial_wait_tx_empty(void)
{
    while ((inb(COM1_PORT + UART_LSR) & UART_LSR_THRE) == 0)
        ;
}

static void serial_put_raw(char c)
{
    serial_wait_tx_empty();
    outb(COM1_PORT + UART_THR, (uint8_t)c);
}

void serial_init(void)
{
    outb(COM1_PORT + UART_IER, 0x00);              /* no UART interrupts */
    outb(COM1_PORT + UART_LCR, UART_LCR_DLAB);     /* DLAB=1 */
    outb(COM1_PORT + 0, 0x01);                     /* divisor 1: 115200 */
    outb(COM1_PORT + 1, 0x00);
    outb(COM1_PORT + UART_LCR, UART_LCR_8N1);      /* 8 data, no parity, 1 stop */
    outb(COM1_PORT + UART_FCR, UART_FCR_14);
    outb(COM1_PORT + UART_MCR, UART_MCR_OP);
}

void serial_putc(char c)
{
    if (c == '\n')
        serial_put_raw('\r');
    serial_put_raw(c);
}

void serial_write(const char *s)
{
    while (*s != '\0')
        serial_putc(*s++);
}
