/*
 * Innbox F28: same PCB as the F29, but an MCF51CN128 (ColdFire V1, 48-pin
 * QFN, 128 KB flash, 24 KB RAM) and no VoIP parts. Pins and clocks come
 * from the stock firmware.
 */
#ifndef BOARD_F28_H
#define BOARD_F28_H

#define BOARD_NAME          "F28"
#define CHIP_MCF51CN
#define BOARD_ID            0x46323800u  /* "F28\0" in image headers */

/* 25 MHz crystal -> PLL: 25 / 16 * 32 = 50 MHz CPU, 25 MHz bus, as stock.
 * If the crystal or PLL does not start we stay on the internal reference
 * (FEI, about 48 MHz like the stock bootloader). */
#define XTAL_HZ             25000000u
#define XTAL_MCGC1_RDIV     4            /* /16 -> 1.5625 MHz PLL reference */
#define XTAL_MCGC3_VDIV     8            /* x32 -> 50 MHz MCGOUT */
#define XTAL_CPU_HZ         50000000u
#define FEI_CPU_HZ          48000000u    /* FEI, DCO high range: fallback only, +-few % */

/* Console: SCI1 on PTD0/PTD1 (QFN 33/34) = edge fingers B9 (TX) / T9 (RX). */
#define CONSOLE_BAUD        115200u

/* Per-unit data in flash: the stock bootloader keeps the MAC at 0x3E0,
 * followed by version words (0x0004 0x0004 0x0002); 0x3FE/0x3FF hold the
 * oscillator trim values. tools/put-unit-data.py copies 0x3E0-0x3FF from
 * the stock backup; the bootloader image leaves that range erased. */
#define UNIT_DATA_ADDR      0x000003E0u
#define UNIT_DATA_START     0x3E0u
#define UNIT_DATA_END       0x400u

/* Flash layout (see fwimg.h): 1 KB sectors.
 *   0x00000-0x00FFF  bootloader (vectors, unit data, flash config 0x400)
 *   0x01000-0x0FFFF  slot A (60 KB)
 *   0x10000-0x1EFFF  slot B (60 KB)
 *   0x1F000-0x1FFFF  configuration (two 1 KB slots) */
#define FW_FLASH_SIZE       0x20000u
#define FLASH_PAGE          0x400u
#define BOOT_SIZE           0x1000u
#define SLOT_SIZE           0xF000u
#define SLOT_A_BASE         0x01000u
#define SLOT_B_BASE         0x10000u
#define BOARD_NVECTORS      128          /* V1 core: 64 + up to 64 peripheral vectors */

#define CFG_SLOT0_ADDR      0x0001F000u
#define CFG_SLOT1_ADDR      0x0001F800u
#define CFG_SLOT_MAX        1024u

/* RAM (0x800000-0x805FFF): vectors 0x800000, data/bss, stack below
 * 0x805F00, status block 0x805F00, boot info 0x805FE0. */
#define BOOTINFO_ADDR       0x00805FE0u

/* 24 KB of RAM: fewer buffers than the F29 (6 RX, 2 TX, 6 web
 * connections), leaving the same ~8 KB for the stack */
#define BOARD_FEC_NRX       4
#define BOARD_FEC_NTX       1
#define BOARD_TCP_NCONN     3
#define BOARD_TCP_BUF       1792       /* the status page with every counter at its longest */
#define BOARD_NVLANS        16

/* MDIO: FEC MDC/MDIO on PTA2/PTA1, both AR8328s behind the same muxes as
 * on the F29, selected by PTC1 (QFN 22): low = chip 0, high = chip 1. */
#define MDIO_MDC_HZ         2500000u
#define FIBER_PHY_ADDR      7
#define FIBER_PHY_BUS       0
/* AR8328 chip 0 PORT0_PAD_CTRL for the MCU link: MII PHY mode, RX clock inverted (stock F28 0x95BE; the F29 value gives FEC rx 0) */
#define BOARD_CPU_PAD0 0x00000500u

#define PIN_MDIO_SEL        "PC1"

/* Reset lines, active low (stock: 10 ms low, then 3 s / 500 ms wait) */
#define PIN_RST_CHIP0       "PB2"
#define PIN_RST_CHIP1       "PC5"
#define PIN_RST_FIBER       "PC2"
#define SW_RESET_LOW_MS     100
#define SW_RESET_WAIT_MS    3000
#define FIBER_RESET_LOW_MS  100
#define FIBER_RESET_WAIT_MS 500

/* I2C of the SFP footprint (SFP pins 4 and 5), measured on a real board.
 * The stock firmware drives PTC7 low; that has no visible effect. */
#define PIN_SFP_SDA         "PC7"      /* QFN 32 */
#define PIN_SFP_SCL         "PC6"      /* QFN 31 */

/* LEDs, low = on; both seen on a real unit. */
#define PIN_STATUS_LED      "PE4"
#define PIN_PORT_LEDS       "PE5"      /* all port LEDs together */

/* Static pin states the stock firmware sets: PTB1 low (purpose unknown) */
#define BOARD_PINS_LOW      { "PB1", "PE4", "PE5" }   /* stock 0x3510, 0x4A94 */

/* Default management IP (same as the F29 build) */
#define DEFAULT_IP          { 192, 168, 1, 215 }
#define DEFAULT_MASK        { 255, 255, 255, 0 }
#define DEFAULT_GW          { 192, 168, 1, 1 }

#endif
