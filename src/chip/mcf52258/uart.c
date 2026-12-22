/* Polled UART console. */
#include "chip.h"
#include "board.h"
#include "sys.h"
#include "uart.h"

#define CON CONSOLE_UART

void uart_init(uint32_t baud)
{
    uint32_t div = (sys_hz + baud * 16u) / (baud * 32u);   /* rounded */

    GPIO_PUAPAR = (uint8_t)((GPIO_PUAPAR & ~0x0Fu) | 0x05u); /* UTXD0/URXD0 */
    UART_UCR(CON) = UCR_RESET_TX;
    UART_UCR(CON) = UCR_RESET_RX;
    UART_UCR(CON) = UCR_RESET_ERR;
    UART_UCR(CON) = UCR_RESET_MR;
    UART_UMR(CON) = UMR1_PM_NONE | UMR1_BC_8;
    UART_UMR(CON) = UMR2_SB_1;
    UART_UCSR(CON) = UCSR_SYSCLK;
    UART_UIMR(CON) = 0;
    UART_UBG1(CON) = (uint8_t)(div >> 8);
    UART_UBG2(CON) = (uint8_t)div;
    UART_UCR(CON) = UCR_TX_EN | UCR_RX_EN;
}

void uart_putc(char c)
{
    uint32_t start;

    if (c == '\n')
        uart_putc('\r');
    /* never hang on a wedged UART: give up after 2 ms */
    start = micros();
    while (!(UART_USR(CON) & USR_TXRDY))
        if ((uint32_t)(micros() - start) > 2000u)
            return;
    UART_UTB(CON) = (uint8_t)c;
}

int uart_getc_nb(void)
{
    uint8_t sr = UART_USR(CON);

    if (sr & USR_ERRMASK & ~0x80u)
        UART_UCR(CON) = UCR_RESET_ERR;
    if (!(sr & USR_RXRDY))
        return -1;
    return UART_URB(CON);
}
