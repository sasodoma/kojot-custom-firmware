/*
 * Chip layer interface for the MCF52258 (ColdFire V2), used by the shared
 * code: register access, watchdog kick, reset cause, pin setup.
 */
#ifndef CHIP_H
#define CHIP_H

#include <stdint.h>
#include "mcf52258.h"

#define CHIP_NAME       "MCF52258"

/* raw backup watchdog kick, usable before sys_init (bootloader, CRC loops) */
#define CHIP_KICK()     do { BWT_WSR = 0x5555; BWT_WSR = 0xAAAA; } while (0)

/* the FEC MDC divider counts the system clock */
#define FEC_CLOCK_HZ    sys_hz

static inline uint8_t  chip_reset_status(void) { return RCM_RSR; }
static inline uint16_t chip_id(void)           { return CCM_CIR; }

/* bootloader, first thing after reset */
static inline void chip_boot_init(void) { clock_revert(); }

const char *chip_reset_cause(uint8_t rsr);
void chip_fec_pins(void);       /* MII data/control pins to the FEC */
void chip_mdio_pins(void);      /* MDC/MDIO pins to the FEC */

#endif
