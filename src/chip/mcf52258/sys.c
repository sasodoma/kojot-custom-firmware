/* Clock, timebase, watchdog, reset and pin setup for the MCF52258. */
#include "chip.h"
#include "board.h"
#include "sys.h"

uint32_t sys_hz = OCO_CLOCK_HZ;
uint32_t bus_hz = OCO_CLOCK_HZ / 2u;

static void busy_loop(uint32_t n)
{
    while (n--)
        __asm__ volatile ("nop");
}

/* ------------------------------------------------------------ watchdog */
/*
 * Backup watchdog timer (BWT). It resets the chip when it runs out,
 * unlike the core watchdog the stock firmware used in interrupt mode.
 * Its registers are write-once after power-on reset, so once armed it
 * stays armed until the power is cycled. mdelay() kicks it, so the slow
 * switch bring-up is covered. DBG is left clear, so the counter stops
 * while the CPU is halted over BDM. The RAM test build never arms it:
 * the stock firmware in flash would not feed it after the next reset.
 */
static int wdog_on;

void wdog_start(void)
{
    BWT_WMR = BWT_MODULUS;
    BWT_WCR = BWT_WCR_EN;
    wdog_on = (BWT_WCR & BWT_WCR_EN) != 0;
    wdog_kick();
}

int wdog_running(void)
{
    return (BWT_WCR & BWT_WCR_EN) != 0;
}

void wdog_kick(void)
{
    BWT_WSR = 0x5555;
    BWT_WSR = 0xAAAA;
}

/* -------------------------------------------------------------- clock */

/* 80 MHz from the 25 MHz crystal, exactly as the stock firmware does it. */
static int clock_xtal(void)
{
    uint32_t t;

    CLOCK_SYNCR &= (uint16_t)~SYNCR_CLKSRC;
    CLOCK_OCLR = XTAL_OCLR;
    busy_loop(20000);                       /* let the crystal start */
    CLOCK_CCHR = XTAL_CCHR;
    CLOCK_SYNCR = XTAL_SYNCR;
    for (t = 0; t < 2000000; t++)
        if (CLOCK_SYNSR & SYNSR_LOCK)
            break;
    if (!(CLOCK_SYNSR & SYNSR_LOCK))
        return -1;
    CLOCK_CCLR = 0;
    CLOCK_SYNCR |= SYNCR_CLKSRC;
    sys_hz = XTAL_CLOCK_HZ;
    return 0;
}

/* Fallback: internal 8 MHz oscillator -> 48 MHz (proven by the test fw). */
static void clock_oco(void)
{
    uint32_t t;

    CLOCK_SYNCR &= (uint16_t)~(SYNCR_CLKSRC | SYNCR_PLLEN);
    CLOCK_OCHR = OCHR_OCOEN;
    busy_loop(1000);
    CLOCK_CCLR = CCLR_OSCSEL0;
    busy_loop(1000);
    sys_hz = OCO_CLOCK_HZ;
    if (!(CLOCK_SYNSR & SYNSR_OCOSC))
        return;                             /* unknown source: no PLL */
    CLOCK_CCHR = 0;
    CLOCK_SYNCR = SYNCR_MFD(OCO_PLL_MFD) | SYNCR_RFD(0) | SYNCR_PLLMODE;
    CLOCK_SYNCR |= SYNCR_PLLEN;
    for (t = 0; t < 2000000; t++)
        if (CLOCK_SYNSR & SYNSR_LOCK)
            break;
    if (CLOCK_SYNSR & SYNSR_LOCK) {
        CLOCK_SYNCR |= SYNCR_CLKSRC;
        sys_hz = OCO_PLL_HZ;
    } else {
        CLOCK_SYNCR &= (uint16_t)~SYNCR_PLLEN;
    }
}

/* -------------------------------------------------------------- timer */
/*
 * DMA timer 0 runs free at 1 MHz. Whether its input is fsys or fsys/2 is
 * not documented anywhere we have, so it is calibrated against PIT1,
 * which the stock firmware shows runs at fsys/2.
 */
static void dtim_start(uint32_t in_hz)
{
    uint32_t ps = in_hz / 1000000u;

    if (ps < 1) ps = 1;
    if (ps > 256) ps = 256;
    DTIM0_DTMR = DTMR_RST;
    DTIM0_DTMR = 0;
    DTIM0_DTXMR = 0;
    DTIM0_DTRR = 0xFFFFFFFFu;
    DTIM0_DTCN = 0;
    DTIM0_DTMR = (uint16_t)(DTMR_PS(ps - 1) | DTMR_CLK_DIV1 | DTMR_RST);
}

static void timer_init(void)
{
    uint32_t d0, d1, ticks, dt, n;

    /* Assume fsys first, then measure 16384 PIT ticks at fsys/2/16. */
    dtim_start(sys_hz);
    PIT_PCSR(1) = 0;
    PIT_PMR(1) = 0xFFFF;
    PIT_PCSR(1) = (uint16_t)(PCSR_PRE(4) | PCSR_OVW | PCSR_EN);
    /* bounded waits: if the PIT never moves, keep the fsys assumption */
    for (n = 0; n < 2000000u && PIT_PCNTR(1) < 0xF000; n++)   /* fresh reload */
        ;
    for (n = 0; n < 2000000u && PIT_PCNTR(1) > 0xF000; n++)
        ;
    d0 = DTIM0_DTCN;
    for (n = 0; n < 2000000u && PIT_PCNTR(1) > 0xB000; n++)
        ;
    d1 = DTIM0_DTCN;
    PIT_PCSR(1) = 0;
    ticks = 0x4000;                         /* 0xF000 - 0xB000 */
    /* expected microseconds for those ticks */
    dt = (ticks * 32u) / (sys_hz / 1000000u);
    if ((d1 - d0) < dt * 3u / 4u) {
        /* DTIM runs at half the assumed rate: its input is fsys/2 */
        dtim_start(sys_hz / 2u);
        STATUS->dtim_cal = sys_hz / 2u;
    } else {
        STATUS->dtim_cal = sys_hz;
    }
}

uint32_t micros(void)
{
    return DTIM0_DTCN;
}

static uint32_t ms_last_us, ms_count, ms_frac;
static uint32_t up_ms;              /* 0..999, part of the current second */
static uint64_t up_s;

uint32_t millis(void)
{
    uint32_t now = micros(), ms;
    ms_frac += now - ms_last_us;
    ms_last_us = now;
    ms = ms_frac / 1000u;
    ms_frac %= 1000u;
    ms_count += ms;
    up_ms += ms;
    if (up_ms >= 1000u) {
        up_s += up_ms / 1000u;
        up_ms %= 1000u;
    }
    return ms_count;
}

uint64_t uptime_s(void)
{
    (void)millis();
    return up_s;
}

void udelay(uint32_t us)
{
    uint32_t start = micros();
    while ((uint32_t)(micros() - start) < us)
        ;
}

void mdelay(uint32_t ms)
{
    while (ms--) {
        udelay(1000);
        wdog_kick();
        (void)millis();
    }
}

void sys_reset(void)
{
    __asm__ volatile ("move.w #0x2700,%sr");
    clock_revert();
    RCM_RCR = RCM_RCR_SOFTRST;
    for (;;)
        ;
}

void sys_init(void)
{
    SCM_CWCR = 0;                           /* core watchdog off */
    SCM_PPMRC = SCM_PPMRC_ENABLE_ALL;       /* clock all peripherals */
    SCM_RAMBAR = SRAM_BASE | SCM_RAMBAR_BDE;/* FEC DMA needs the SRAM back door */
    clock_revert();                         /* known starting point after any reset */
    if (clock_xtal() == 0)
        STATUS->pll_xtal = 1;
    else
        clock_oco();
    bus_hz = sys_hz / 2u;
    timer_init();
    ms_last_us = micros();
}

const char *chip_reset_cause(uint8_t rsr)
{
    if (rsr & 0x08) return "power-on";
    if (rsr & 0x04) return "external RSTI";
    if (rsr & 0x80) return "watchdog";
    if (rsr & 0x10) return "core watchdog";
    if (rsr & 0x20) return "software";
    if (rsr & 0x01) return "PLL loss of lock";
    if (rsr & 0x02) return "loss of clock";
    if (rsr & 0x40) return "low voltage";
    return "unknown";
}

void chip_fec_pins(void)
{
    /* MII pins: TI2-7 and TJ0-6 to FEC (as stock). TI0/TI1 stay GPIO. */
    GPIO_PTIPAR = 0xFC;
    GPIO_PTJPAR = 0x7F;
}

void chip_mdio_pins(void)
{
    /* PNQ5 -> FEC_MDC (pin 128), PNQ3 -> FEC_MDIO (pin 129) */
    GPIO_PNQPAR = (uint16_t)((GPIO_PNQPAR & ~(PNQPAR_IRQ3_MASK | PNQPAR_IRQ5_MASK))
                             | PNQPAR_IRQ3_FEC_MDIO | PNQPAR_IRQ5_FEC_MDC);
}
