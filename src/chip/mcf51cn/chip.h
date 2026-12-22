/*
 * Chip layer interface for the MCF51CN128 (ColdFire V1), used by the
 * shared code: register access, watchdog kick, reset cause, pin setup.
 */
#ifndef CHIP_H
#define CHIP_H

#include <stdint.h>
#include "mcf51cn.h"

#define CHIP_NAME       "MCF51CN128"

/* COP watchdog kick, usable before sys_init (bootloader, CRC loops) */
#define CHIP_KICK()     do { SIM_SRS = 0x55; SIM_SRS = 0xAA; } while (0)

/* The FEC sits on the CPU clock side (MCGOUT); counting MDC from it gives
 * 2.5 MHz at 50 MHz, and only a slower MDC if the FEC turns out to run
 * from the bus clock instead. */
#define FEC_CLOCK_HZ    sys_hz

/* SRS; SDID: 0x?C2F for the MCF51CN128 (top nibble = revision) */
static inline uint8_t  chip_reset_status(void) { return SIM_SRS; }
static inline uint16_t chip_id(void)
{
    return (uint16_t)((SIM_SDIDH << 8) | SIM_SDIDL);
}

/* Bootloader, first thing after reset: arm the COP watchdog. SOPT1 is
 * write-once after every reset and the COP already runs from reset with
 * the same 1 s timeout; the write just pins the setting down. */
static inline void chip_boot_init(void)
{
    SIM_SOPT1 = SOPT1_KOJOT;
    CHIP_KICK();
}

const char *chip_reset_cause(uint8_t srs);
void chip_fec_pins(void);       /* MII data/control pins to the FEC */
void chip_mdio_pins(void);      /* MDC/MDIO pins to the FEC */

#endif
