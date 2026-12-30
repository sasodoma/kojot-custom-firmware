# Hardware

Both models use the same board ("Borea Kojot V2"). The F28 has a smaller processor
and leaves the VoIP parts out. The facts here come from the boards themselves, the
chip datasheets and the stock firmware.

![The F29 board](img/f29-board.jpg)

| | Innbox F28 | Innbox F29 |
|---|---|---|
| MCU | MCF51CN128 (ColdFire V1, 48-pin QFN) | MCF52258AG80 (ColdFire V2, 144-pin LQFP) |
| Flash / RAM in the MCU | 128 KB / 24 KB | 512 KB / 64 KB |
| CPU clock (25 MHz crystal) | 50 MHz | 80 MHz |
| External RAM | none | 1 MB ISSI SRAM (used by the stock VoIP code) |
| External flash | SPI flash, stock images and settings | the same |
| Switch chips | 2x Atheros AR8328-AK1A | 2x Atheros AR8328-AK1A |
| Fiber | 1.25G single-mode module, Atheros PHY | the same |
| VoIP | not fitted | Lantiq VINETIC, 2 phone ports |

Kojot does not use the external RAM, the SPI flash or the VoIP parts.

## Ports

"Chip 0" and "chip 1" are the two AR8328s, as the firmware counts them.

| Port | Connected to |
|---|---|
| LAN1-LAN4 | chip 1, ports 1-4 |
| LAN5-LAN8 | chip 0, ports 1-4 |
| Fiber | PHY (AR8033) at MDIO address 7, then RGMII to chip 1, port 0 |
| MCU | MII, 100 Mbit/s full duplex, to chip 0, port 0 |
| Link between the chips | RGMII, 1 Gbit/s, port 5 to port 5 |
| Port 6 of both chips | set up by the stock firmware, apparently unused |

Traffic between LAN1-4 or the fiber and LAN5-8 shares the 1 Gbit/s link between
the chips.

Both AR8328s answer at the same MDIO addresses. Two SN74LVC1G3157 analog switches
connect the MCU's MDIO bus to one chip at a time, chosen by one GPIO pin (low =
chip 0, high = chip 1). The fiber PHY is on the chip 0 side.

The board has an unused SFP footprint on the same PHY; see
[Fitting an SFP cage](sfp.md).

## MCU pins

| Function | F28 | F29 |
|---|---|---|
| MDIO select | PTC1 | PUC3 (pin 97) |
| Switch chip resets (active low) | PTB2, PTC5 | TA0, TA1 (pins 93, 94) |
| Fiber PHY reset (active low) | PTC2 | TA3 (pin 58) |
| Console UART | SCI1 | UART0 |
| SFP pin 4, SDA (MOD_DEF2) | PTC7 (pin 32) | PAS1 (pin 29) |
| SFP pin 5, SCL (MOD_DEF1) | PTC6 (pin 31) | PAS0 (pin 28) |

After releasing the switch resets, the stock firmware waits 3 seconds before it
talks to the chips.

On the F28, two things are easy to miss: the MCF51CN128 has input filters on
every pin after reset, which swallow the 25 MHz MII clocks (set `PTAIFE` = 0x06 and
`PTBIFE` = 0xF4), and PTE4 and PTE5 must be low for the LEDs to work.

LEDs, low = on:

| | F28 | F29 |
|---|---|---|
| Status LED | PTE4 | TC0 (PWM channel 0 in the stock firmware) |
| All port LEDs | PTE5 | probably TC1 (PWM channel 2), not checked |

These were tried on real switches, except TC1. The stock F28
firmware also drives PTC7 low, which has no visible effect. The
switch chips drive the single port LEDs and can turn them off too (`LED_CTRL0`-`3`);
Kojot does both.

## Edge connector

The gold fingers in the corner of the board carry the debug port and the serial
console. Finger 1 is the one at the corner of the board, away from the fiber
module. T is the component side and B the other side. Signals are 3.3 V.

| Finger | F28 | F29 |
|---|---|---|
| T1 | GND | GND |
| T2 | RESET | RSTI |
| T3 | | EZPCS |
| T4 | | EZPQ |
| T5 | | PSTCLK |
| T6 | | DSI |
| T7 / T8 | | PST3 / PST1 |
| T9 | console RX | console RX |
| B1 | VDD (don't connect) | VCC, not verified (don't connect) |
| B2 | BKGD | BKPT |
| B3 | | EZPCK |
| B4 | | EZPD |
| B5 | | DSCLK |
| B6 | | DSO |
| B7 / B8 | | PST2 / PST0 |
| B9 | console TX | console TX |

The console runs at 115200 baud, 8N1. How to wire a probe is in
[tools/cfv1bdm](../tools/cfv1bdm/README.md) (F28) and
[tools/cfv2bdm](../tools/cfv2bdm/README.md) (F29).

## Unit data

Each unit's MAC address (00:D0:50:..., Iskratel) is in the MCU's internal flash:
at 0x3E0 on the F28 and at 0x420 on the F29. The F28 also keeps its oscillator
trim at 0x3FE and 0x3FF. Every Kojot install method keeps these.
