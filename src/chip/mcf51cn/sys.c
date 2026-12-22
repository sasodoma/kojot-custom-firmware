/* Clock, timebase, watchdog, reset and pin setup for the MCF51CN128. */
#include "chip.h"
#include "uart.h"
#include "board.h"
#include "sys.h"

uint32_t sys_hz = FEI_CPU_HZ;
uint32_t bus_hz = FEI_CPU_HZ / 2u;

/* ------------------------------------------------------------ watchdog */
/*
 * COP watchdog. It runs from reset (1 s on the 1 kHz LPO); the bootloader
 * writes SOPT1 once to pin that setting down, so the firmware only kicks
 * it. It stops while the CPU is halted over BDM. mdelay() kicks it, so
 * the slow switch bring-up is covered.
 */
void wdog_start(void)
{
    wdog_kick();
}

int wdog_running(void)
{
    return (SIM_SOPT1 & SOPT1_COPT_MASK) != 0;
}

void wdog_kick(void)
{
    SIM_SRS = 0x55;
    SIM_SRS = 0xAA;
}

/* -------------------------------------------------------------- clock */

static int wait_sc(uint8_t mask, uint8_t want)
{
    uint32_t n;
    for (n = 0; n < 400000u; n++) {
        if ((MCG_SC & mask) == want)
            return 0;
        if (!(n & 0xFFFu))
            wdog_kick();
    }
    return -1;
}

/* Back to FEI (internal reference, FLL), coming from FBE or PBE. */
static void clock_to_fei(void)
{
    MCG_C1 = MCGC1_CLKS_EXT | MCGC1_RDIV(XTAL_MCGC1_RDIV);  /* PBE -> FBE */
    MCG_C3 = MCGC3_DIV32 | MCGC3_VDIV(1);                    /* PLL off */
    MCG_C1 = MCGC1_CLKS_FLL | MCGC1_IREFS | MCGC1_IRCLKEN;   /* -> FEI */
    MCG_C2 = 0x40u;                                          /* reset value */
    (void)wait_sc(MCGSC_IREFST | MCGSC_CLKST_MASK, MCGSC_IREFST | MCGSC_CLKST_FLL);
}

/*
 * FEI -> FBE -> PBE -> PEE: 25 MHz crystal / 16 x 32 = 50 MHz CPU, 25 MHz
 * bus, the same sequence the stock firmware runs (stock 0xD0AE).
 */
static int clock_xtal(void)
{
    MC_PF1(3) |= 0x0Fu;             /* PTD4/PTD5 -> EXTAL/XTAL (stock 0xD080) */
    MCG_C2 = MCGC2_BDIV1 | MCGC2_RANGE | MCGC2_HGO | MCGC2_EREFS | MCGC2_ERCLKEN;
    if (wait_sc(MCGSC_OSCINIT, MCGSC_OSCINIT))
        return -1;
    MCG_C3 = MCGC3_DIV32 | MCGC3_VDIV(1);
    MCG_C1 = MCGC1_CLKS_EXT | MCGC1_RDIV(XTAL_MCGC1_RDIV);   /* FBE */
    if (wait_sc(MCGSC_IREFST | MCGSC_CLKST_MASK, MCGSC_CLKST_EXT))
        return -1;
    MCG_C3 = MCGC3_PLLS | MCGC3_VDIV(XTAL_MCGC3_VDIV);       /* PBE */
    if (wait_sc(MCGSC_PLLST, MCGSC_PLLST) || wait_sc(MCGSC_LOCK, MCGSC_LOCK))
        return -1;
    MCG_C1 = (uint8_t)(MCG_C1 & ~MCGC1_CLKS_MASK);           /* PEE */
    if (wait_sc(MCGSC_CLKST_MASK, MCGSC_CLKST_PLL))
        return -1;
    sys_hz = XTAL_CPU_HZ;
    bus_hz = XTAL_CPU_HZ / 2u;
    return 0;
}

/* Fallback without the crystal: FEI, DCO high range, as the stock
 * bootloader runs (about 48 MHz with the factory trim). */
static void clock_fei(void)
{
    const volatile uint8_t *nv;

    /* NV trim bytes at flash 0x3FE/0x3FF; hide the address from GCC's
     * bounds check (flash is at 0) */
    __asm__("" : "=a"(nv) : "0"(0x3FEu));
    if (nv[1] != 0xFFu) {
        MCG_TRM = nv[1];
        MCG_SC = (uint8_t)((MCG_SC & ~(MCGSC_FTRIM | MCGSC_LOLS)) | (nv[0] & MCGSC_FTRIM));
    }
    MCG_C2 = MCGC2_BDIV1;
    MCG_C4 = MCGC4_DRS_HIGH;
    (void)wait_sc(MCGSC_LOCK, MCGSC_LOCK);
    sys_hz = FEI_CPU_HZ;
    bus_hz = FEI_CPU_HZ / 2u;
}

/* -------------------------------------------------------------- timer */
/*
 * TPM1 runs free from the bus clock / 128 (5.12 us at 25 MHz) and wraps
 * every 335 ms; micros() extends it in software, so it must be called at
 * least that often (the main loop and every delay do).
 */
static uint16_t tpm_last;
static uint32_t us_now, us_rem, bus_mhz;

static uint16_t tpm_read(void)
{
    uint8_t h = TPM1_CNTH;          /* reading the high byte latches the low byte */
    uint8_t l = TPM1_CNTL;
    return (uint16_t)((h << 8) | l);
}

static void timer_init(void)
{
    TPM1_SC = 0;
    TPM1_MODH = 0;                  /* MOD = 0: free running 0..0xFFFF */
    TPM1_MODL = 0;
    TPM1_CNTH = 0;                  /* any write clears the counter */
    TPM1_SC = TPMSC_CLKS_BUS | TPMSC_PS128;
    bus_mhz = bus_hz / 1000000u;
    if (!bus_mhz)
        bus_mhz = 1;
    tpm_last = tpm_read();
    STATUS->dtim_cal = bus_hz / 128u;
}

uint32_t micros(void)
{
    uint16_t now = tpm_read();
    uint32_t cycles = (uint32_t)(uint16_t)(now - tpm_last) * 128u + us_rem;

    uart_rx_poll();                 /* keep the 1-byte SCI from overrunning */
    tpm_last = now;
    us_now += cycles / bus_mhz;
    us_rem = cycles % bus_mhz;
    return us_now;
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

/*
 * There is no software reset bit on this chip. With CPUCR cleared, a
 * privilege violation resets the MCU (SRS shows ILOP): drop to user mode,
 * then try to write the SR. If that somehow does not reset, the COP
 * watchdog does within a second.
 */
void sys_reset(void)
{
    __asm__ volatile (
        "move.w #0x2700,%%sr\n\t"
        "moveq #0,%%d0\n\t"
        ".word 0x4E7B, 0x0802\n\t"      /* movec d0,CPUCR: faults reset the MCU */
        "move.w #0x0700,%%sr\n\t"       /* user mode */
        "move.w #0x2700,%%sr\n\t"       /* privileged: violation -> reset */
        ::: "d0");
    for (;;)
        ;
}

void sys_init(void)
{
    SIM_SCGC1 = 0xFF;                       /* clock all peripherals */
    SIM_SCGC2 = 0xFF;
    SIM_SCGC3 = 0xFF;
    SIM_SCGC4 = 0x1F;
    if (clock_xtal() == 0) {
        STATUS->pll_xtal = 1;
    } else {
        clock_to_fei();
        clock_fei();
    }
    timer_init();
    ms_last_us = micros();
}

const char *chip_reset_cause(uint8_t srs)
{
    if (srs & SRS_POR)  return "power-on";
    if (srs & SRS_PIN)  return "external RESET";
    if (srs & SRS_COP)  return "watchdog";
    if (srs & SRS_ILOP) return "software (or illegal opcode)";
    if (srs & SRS_ILAD) return "illegal address";
    if (srs & SRS_LOC)  return "loss of clock";
    if (srs & SRS_LVD)  return "low voltage";
    return "debugger";
}

/* --------------------------------------------------------------- pins */
/*
 * FEC pin mux as the stock firmware sets it (stock 0xD1BA): PTA0-A7 and
 * PTB0, B3-B7, PTC0 to the FEC (ALT1). PTB1, PTB2, PTC1, PTC2 (MII_RX_ER,
 * TX_ER, COL, CRS) stay GPIO: the board uses them for resets and the
 * MDIO mux. PTC3 (RESET) is never touched.
 */
void chip_fec_pins(void)
{
    MC_PF1(0) = 0x55;                       /* A7-A4 */
    MC_PF2(0) = 0x55;                       /* A3-A0 (A2 MDC, A1 MDIO) */
    MC_PF1(1) = 0x55;                       /* B7-B4 */
    MC_PF2(1) = (uint8_t)((MC_PF2(1) & 0x3Cu) | 0x41u);   /* B3, B0 */
    MC_PF2(2) = (uint8_t)((MC_PF2(2) & 0xFCu) | 0x01u);   /* C0 */
    PTDS_(0) |= 0x06u;                      /* stock drive strength settings */
    PTDS_(1) |= 0xF4u;
    PTDS_(2) |= 0x01u;
    /* Input filters are ON for every pin after reset (PTxIFE = 0xFF) and
     * swallow the 25 MHz MII clocks and data: the FEC then sees nothing at
     * all. Stock (0xD212) leaves them only on MDIO/MDC and the slow GPIOs. */
    PTIFE_(0) = 0x06u;                      /* A1 MDIO, A2 MDC */
    PTIFE_(1) = 0xF4u;                      /* stock value; B0/B3 clocks unfiltered */
    /* PTA0 (ALT1 above) = PHYCLK: the stock firmware feeds the 25 MHz
     * oscillator out on it (SOPT3 = 1, stock 0xD0A2); off by default. */
    SIM_SOPT3 = SOPT3_PCS_OSCOUT;
}

void chip_mdio_pins(void)
{
    /* PTA2 -> MII_MDC, PTA1 -> MII_MDIO (ALT1) */
    MC_PF2(0) = (uint8_t)((MC_PF2(0) & ~0x3Cu) | 0x14u);
}
