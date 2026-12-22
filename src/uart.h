#ifndef UART_H
#define UART_H

#include <stdint.h>

/* chip layer (src/chip/<chip>/uart.c): the console UART */
void uart_init(uint32_t baud);
void uart_putc(char c);
int  uart_getc_nb(void);
void uart_rx_poll(void);        /* MCF51CN: drain SCI1 into a ring (called from micros) */

/* console.c */
void uart_puts(const char *s);
void printf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#define printf printf_

#endif
