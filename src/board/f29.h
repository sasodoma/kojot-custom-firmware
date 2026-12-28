/*
 * Innbox F29 / "Kojot V2" (MCF52258 + 2x AR8328, VoIP parts fitted).
 * The values come from the stock firmware, see docs/hardware.md.
 */
#ifndef BOARD_F29_H
#define BOARD_F29_H

#define BOARD_NAME          "F29"
#define CHIP_MCF52258
#define BOARD_ID            0x46323900u  /* "F29\0" in image headers */

/* 25 MHz crystal, /5 pre-divider, MFD=6 (x16): 80 MHz, as the stock
 * firmware runs. If that PLL does not lock we fall back to the internal
 * 8 MHz oscillator -> 48 MHz (what the test firmware ran on). */
#define XTAL_CCHR           4
#define XTAL_SYNCR          0x6043u      /* stock value: MFD=6 RFD=0 PLLMODE PLLEN */
#define XTAL_OCLR           0xF0u        /* stock value */
#define XTAL_CLOCK_HZ       80000000u
#define OCO_PLL_MFD         1            /* 8 MHz * 2 * (1+2) = 48 MHz */
#define OCO_PLL_HZ          48000000u
#define OCO_CLOCK_HZ        8000000u

/* Console: UART0, pins 16/17 = edge fingers B9 (TX) / T9 (RX). */
#define CONSOLE_UART        0
#define CONSOLE_BAUD        115200u

/* Per-unit data in flash (inside the old bootloader sector). */
#define UNIT_DATA_ADDR      0x00000420u  /* MAC[6], btldr ver, HW ver */
#define UNIT_DATA_START     0x418u       /* range tools/put-unit-data.py copies */
#define UNIT_DATA_END       0x440u

/* Flash layout (see fwimg.h) */
#define FW_FLASH_SIZE       0x80000u
#define FLASH_PAGE          0x1000u      /* erase unit (stock fw uses 4 KB too) */
#define BOOT_SIZE           0x4000u
#define SLOT_SIZE           0x20000u
#define SLOT_A_BASE         0x04000u
#define SLOT_B_BASE         0x24000u
#define BOARD_NVECTORS      256

/* SRAM addresses shared by bootloader and firmware (survive soft resets) */
#define BOOTINFO_ADDR       0x2000FFE0u

/* Persistent configuration: two 8 KB-apart slots near the end of flash
 * (stock firmware leaves 0x79000-0x7FFFF unused). Each slot is erased as
 * one flash page, so a slot holds at most 2 KB whatever the page size. */
#define CFG_SLOT0_ADDR      0x0007C000u
#define CFG_SLOT1_ADDR      0x0007E000u
#define CFG_SLOT_MAX        2048u

/* MDIO: FEC MDC/MDIO pins 128/129, both AR8328s behind SN74LVC1G3157
 * muxes selected by PUC3 (pin 97): low = chip 0, high = chip 1.
 * The fiber PHY (AR803x-like) answers at address 7 with UC3 low. */
#define MDIO_MDC_HZ         2500000u
#define FIBER_PHY_ADDR      7
#define FIBER_PHY_BUS       0

/* AR8328 chip 0 PORT0_PAD_CTRL for the MCU link: MII PHY mode, TX clock inverted (stock F29) */
#define BOARD_CPU_PAD0 0x00000600u

#define PIN_MDIO_SEL        "UC3"

/* Reset lines, active low: TA0 = chip 0, TA1 = chip 1, TA3 = fiber PHY. */
#define PIN_RST_CHIP0       "TA0"
#define PIN_RST_CHIP1       "TA1"
#define PIN_RST_FIBER       "TA3"
#define SW_RESET_LOW_MS     100
#define SW_RESET_WAIT_MS    3000
#define FIBER_RESET_LOW_MS  100
#define FIBER_RESET_WAIT_MS 500

/* I2C of the SFP footprint (SFP pins 4 and 5), measured on a real board */
#define PIN_SFP_SDA         "AS1"      /* LQFP 29 */
#define PIN_SFP_SCL         "AS0"      /* LQFP 28 */

/* LEDs, low = on. TC0 (PWM channel 0 in the stock firmware) is the status
 * LED, seen on a real unit. TC1 (PWM channel 2) is taken to switch the port
 * LEDs like PE5 does on the F28, not checked. */
#define PIN_STATUS_LED      "TC0"
#define PIN_PORT_LEDS       "TC1"

/* Static pin states the stock firmware sets and we keep, purpose unknown */
#define BOARD_PINS_LOW      { "TA2", "TC0", "TC1", "TI0" }
#define BOARD_PINS_HIGH     { "TI1" }

/* Default management IP (same as the stock firmware's default). */
#define DEFAULT_IP          { 192, 168, 1, 215 }
#define DEFAULT_MASK        { 255, 255, 255, 0 }
#define DEFAULT_GW          { 192, 168, 1, 1 }

/* Backup watchdog: the counter runs at (clock / 4096). With the bus clock
 * (40 MHz) this modulus gives ~3 s, with the 8 MHz oscillator ~15 s.
 * Either is fine: the main loop kicks it every few milliseconds. */
#define BWT_MODULUS         29000u

#endif
