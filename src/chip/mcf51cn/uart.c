/* Polled console on SCI1: PTD0 = TXD1, PTD1 = RXD1 (edge fingers B9 / T9). */
#include "chip.h"
#include "board.h"
#include "sys.h"
#include "uart.h"

/* Baud = clock / (16 * SBR). Unlike every other peripheral, the SCIs run
 * from the full CPU clock (MCGOUT), not the bus clock (RM 1.2: "all
 * peripherals except the SCIs operate at half" the core speed; the stock
 * firmware's SCI setup also passes 50 MHz). 50 MHz: SBR 27 = 115741 baud
 * (+0.5 %). Hardware-confirmed 2026-12-19: with the bus clock the console
 * ran at twice the baud rate. */
void uart_init(uint32_t baud)
{
    uint32_t sbr = (sys_hz + baud * 8u) / (baud * 16u);   /* rounded */

    if (sbr < 1) sbr = 1;
    if (sbr > 0x1FFF) sbr = 0x1FFF;
    MC_PF2(3) = (uint8_t)((MC_PF2(3) & ~0x0Fu) | 0x0Au);  /* PTD1/PTD0 -> RXD1/TXD1 */
    SCI1_C2 = 0;
    SCI1_BDH = (uint8_t)(sbr >> 8);
    SCI1_BDL = (uint8_t)sbr;                /* BDL write latches the new rate */
    SCI1_C1 = 0;                            /* 8N1 */
    SCI1_C3 = 0;
    SCI1_C2 = SCIC2_TE | SCIC2_RE;
}

void uart_putc(char c)
{
    uint32_t start;

    if (c == '\n')
        uart_putc('\r');
    /* never hang on a wedged UART: give up after 2 ms */
    start = micros();
    while (!(SCI1_S1 & SCIS1_TDRE))
        if ((uint32_t)(micros() - start) > 2000u)
            return;
    SCI1_D = (uint8_t)c;
}

/* SCI1 has a single receive buffer, and an AR8328 register access over
 * MDIO takes longer than one character at 115200, so pasted text lost all
 * but its first character. micros() is called from every wait loop and
 * drains the SCI into this ring, so reception keeps up while the
 * firmware busy-waits. */
static volatile uint8_t rx_ring[64];
static volatile uint8_t rx_head, rx_tail;

void uart_rx_poll(void)
{
    uint8_t s = SCI1_S1;

    if (s & SCIS1_ERR) {
        (void)SCI1_D;                       /* S1 then D read clears the flags */
        return;
    }
    if (s & SCIS1_RDRF) {
        uint8_t c = SCI1_D;
        uint8_t n = (uint8_t)((rx_head + 1u) % sizeof(rx_ring));
        if (n != rx_tail) {
            rx_ring[rx_head] = c;
            rx_head = n;
        }
    }
}

int uart_getc_nb(void)
{
    int c;

    uart_rx_poll();
    if (rx_head == rx_tail)
        return -1;
    c = rx_ring[rx_tail];
    rx_tail = (uint8_t)((rx_tail + 1u) % sizeof(rx_ring));
    return c;
}
