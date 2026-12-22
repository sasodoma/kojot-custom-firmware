/*
 * MCF52258/MCF5225x register map (only what this firmware uses).
 * Addresses assume IPSBAR = 0x40000000 (reset default).
 * Sources: MCF52259 data sheet, Freescale MCF52259 headers (FreeRTOS demo),
 * Linux fec.h.
 */
#ifndef MCF52258_H
#define MCF52258_H

#include <stdint.h>

#define REG8(a)  (*(volatile uint8_t  *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG32(a) (*(volatile uint32_t *)(a))

#define IPSBAR          0x40000000u
#define FLASH_BASE      0x00000000u
#define FLASH_SIZE      (512u * 1024u)
#define FLASH_BACKDOOR  0x44000000u      /* IPSBAR + 0x04000000, for programming */
#define SRAM_BASE       0x20000000u
#define SRAM_SIZE       (64u * 1024u)

/* ---- System control module ---- */
#define SCM_RAMBAR      REG32(IPSBAR + 0x008)
#define SCM_CWCR        REG8 (IPSBAR + 0x011)
#define SCM_CWSR        REG8 (IPSBAR + 0x013)
#define SCM_PPMRC       REG8 (IPSBAR + 0x022)
#define SCM_RAMBAR_BDE  0x200u
#define SCM_PPMRC_ENABLE_ALL 0x40u

/* ---- Reset controller / chip configuration ---- */
#define RCM_RCR         REG8 (0x40110000)
#define RCM_RSR         REG8 (0x40110001)
#define CCM_RCON        REG16(0x40110008)
#define CCM_CIR         REG16(0x4011000A)
#define RCM_RCR_SOFTRST 0x80u

/* ---- Clock module ---- */
#define CLOCK_SYNCR     REG16(0x40120000)
#define CLOCK_SYNSR     REG8 (0x40120002)
#define CLOCK_CCHR      REG8 (0x40120008)
#define CLOCK_CCLR      REG8 (0x40120009)
#define CLOCK_OCHR      REG8 (0x4012000A)
#define CLOCK_OCLR      REG8 (0x4012000B)

#define SYNCR_PLLEN     0x0001u
#define SYNCR_PLLMODE   0x0002u
#define SYNCR_CLKSRC    0x0004u
#define SYNCR_RFD(x)    (((x) & 7u) << 8)
#define SYNCR_MFD(x)    (((x) & 7u) << 12)
#define SYNSR_LOCK      0x08u
#define SYNSR_OCOSC     0x40u
#define CCLR_OSCSEL0    0x01u
#define OCHR_OCOEN      0x80u

/* ---- Backup watchdog (one-time writable after power-on reset) ---- */
#define BWT_WCR         REG16(0x40140000)
#define BWT_WMR         REG16(0x40140002)
#define BWT_WCNTR       REG16(0x40140004)
#define BWT_WSR         REG16(0x40140006)
#define BWT_WCR_EN      0x0001u
#define BWT_WCR_DBG     0x0002u

/* ---- Programmable interrupt timers (clocked by fsys/2) ---- */
#define PIT_PCSR(n)     REG16(0x40150000u + 0x10000u * (n))
#define PIT_PMR(n)      REG16(0x40150002u + 0x10000u * (n))
#define PIT_PCNTR(n)    REG16(0x40150004u + 0x10000u * (n))
#define PCSR_EN         0x0001u
#define PCSR_RLD        0x0002u
#define PCSR_PIF        0x0004u
#define PCSR_OVW        0x0010u
#define PCSR_PRE(x)     (((x) & 0xFu) << 8)

/* ---- Flash module (CFM) ---- */
#define CFM_CFMMCR      REG16(0x401D0000)
#define CFM_CFMCLKD     REG8 (0x401D0002)
#define CFM_CFMSEC      REG32(0x401D0008)
#define CFM_CFMPROT     REG32(0x401D0010)
#define CFM_CFMSACC     REG32(0x401D0014)
#define CFM_CFMDACC     REG32(0x401D0018)
#define CFM_CFMUSTAT    REG8 (0x401D0020)
#define CFM_CFMCMD      REG8 (0x401D0024)
#define CFMCLKD_PRDIV8  0x40u
#define CFMCLKD_DIVLD   0x80u
#define CFMUSTAT_BLANK  0x04u
#define CFMUSTAT_ACCERR 0x10u
#define CFMUSTAT_PVIOL  0x20u
#define CFMUSTAT_CCIF   0x40u
#define CFMUSTAT_CBEIF  0x80u
#define CFMCMD_PROGRAM  0x20u
#define CFMCMD_PAGE_ERASE 0x40u

/* ---- UARTs ---- */
#define UART_BASE(n)    (IPSBAR + 0x200u + 0x40u * (n))
#define UART_UMR(n)     REG8 (UART_BASE(n) + 0x00)
#define UART_USR(n)     REG8 (UART_BASE(n) + 0x04)
#define UART_UCSR(n)    REG8 (UART_BASE(n) + 0x04)
#define UART_UCR(n)     REG8 (UART_BASE(n) + 0x08)
#define UART_URB(n)     REG8 (UART_BASE(n) + 0x0C)
#define UART_UTB(n)     REG8 (UART_BASE(n) + 0x0C)
#define UART_UIMR(n)    REG8 (UART_BASE(n) + 0x14)
#define UART_UBG1(n)    REG8 (UART_BASE(n) + 0x18)
#define UART_UBG2(n)    REG8 (UART_BASE(n) + 0x1C)

#define UCR_RX_EN       0x01u
#define UCR_TX_EN       0x04u
#define UCR_RESET_MR    0x10u
#define UCR_RESET_RX    0x20u
#define UCR_RESET_TX    0x30u
#define UCR_RESET_ERR   0x40u
#define UMR1_PM_NONE    0x10u
#define UMR1_BC_8       0x03u
#define UMR2_SB_1       0x07u
#define UCSR_SYSCLK     0xDDu
#define USR_RXRDY       0x01u
#define USR_TXRDY       0x04u
#define USR_TXEMP       0x08u
#define USR_ERRMASK     0xF0u

/* ---- DMA timer 0 (free-running microsecond counter) ---- */
#define DTIM0_DTMR      REG16(0x40000400)
#define DTIM0_DTXMR     REG8 (0x40000402)
#define DTIM0_DTRR      REG32(0x40000404)
#define DTIM0_DTCN      REG32(0x4000040C)
#define DTMR_RST        0x0001u
#define DTMR_CLK_DIV1   0x0002u
#define DTMR_PS(x)      (((x) & 0xFFu) << 8)

/* ---- FEC: registers in src/fecregs.h ---- */
#define FEC_BASE        0x40001000u

/* ---- GPIO ---- */
#define GPIO_BASE       0x40100000u
#define GPIO_PORT(off)  REG8(GPIO_BASE + 0x00 + (off))
#define GPIO_DDR(off)   REG8(GPIO_BASE + 0x18 + (off))
#define GPIO_SET(off)   REG8(GPIO_BASE + 0x30 + (off))
#define GPIO_CLR(off)   REG8(GPIO_BASE + 0x48 + (off))

#define GPIO_PTIPAR     REG8 (0x40100064)
#define GPIO_PTJPAR     REG8 (0x40100066)
#define GPIO_PNQPAR     REG16(0x40100068)
#define GPIO_PUAPAR     REG8 (0x40100071)
#define GPIO_PUBPAR     REG8 (0x40100072)
#define GPIO_PUCPAR     REG8 (0x40100073)

#define PNQPAR_IRQ3_MASK      0x00C0u
#define PNQPAR_IRQ3_FEC_MDIO  0x0080u
#define PNQPAR_IRQ5_MASK      0x0C00u
#define PNQPAR_IRQ5_FEC_MDC   0x0800u

/*
 * Put the clock module back to its power-on state: internal 8 MHz
 * oscillator, PLL and crystal oscillator off. A soft or watchdog reset does
 * not do this by itself, and the chip did not come back from a soft reset
 * made while running from the PLL. The stock firmware runs this exact
 * sequence before its soft reset (stock 0x49F72).
 */
static inline void clock_revert(void)
{
    volatile unsigned n;

    CLOCK_OCHR = OCHR_OCOEN;                /* internal oscillator on */
    CLOCK_CCLR = CCLR_OSCSEL0;              /* PLL reference = internal oscillator */
    CLOCK_OCLR &= 0x7Fu;                    /* crystal oscillator off */
    CLOCK_SYNCR &= (uint16_t)~(SYNCR_CLKSRC | SYNCR_PLLEN);
    for (n = 0; n < 15000u; n++)
        ;
}

#endif
