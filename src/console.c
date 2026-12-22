/* Console output on top of the chip's polled UART. */
#include <stdarg.h>
#include "fmt.h"
#include "uart.h"

void uart_puts(const char *s)
{
    while (*s)
        uart_putc(*s++);
}

static void uart_sink(void *ctx, char c)
{
    (void)ctx;
    uart_putc(c);
}

void printf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vformat(uart_sink, 0, fmt, ap);
    va_end(ap);
}
