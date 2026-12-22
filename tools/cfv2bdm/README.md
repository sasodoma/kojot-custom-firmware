# Pico ColdFire BDM probe (MCF52258 switch)

A Raspberry Pi Pico turned into a ColdFire V2 BDM probe, plus a Python host tool
to halt the MCU, read/write memory and registers, dump the 512 KB flash, and
(experimental) erase and program it. It can also read the flash through
**EzPort**, the chip's SPI flash port, as a second independent backup path.

**Status:** dumping the stock flash and running firmware from RAM work on a
real F29. `host/test_mock.py` tests the host tool against a simulated target.

```
pico_cfv2bdm.uf2        ready-to-flash firmware
firmware/             Pico SDK source (PIO BDM engine, USB CDC protocol)
host/cfv2bdm.py         host tool (Python 3, pyserial)
host/test_mock.py     offline test with a simulated probe + MCU
```

## 1. Flash the Pico

Hold BOOTSEL, plug the Pico into USB, copy `pico_cfv2bdm.uf2` onto the RPI-RP2
drive. It re-enumerates as a USB serial port ("Pico ColdFire BDM").

## 2. Wiring

Power the switch from its own supply. Connect **GND to GND** and do **not**
connect the Pico's 3V3 to the board. Both sides are 3.3 V logic. Put a 100 Ω
series resistor in DSCLK, DSI and DSO if you can, and keep wires under 15 cm.

| Pico GPIO (pin) | Signal      | MCF52258 144-LQFP pin | Needed for |
|-----------------|-------------|-----------------------|------------|
| GND (3, 8, 13)  | GND         | any VSS               | always |
| GP2 (4)         | DSCLK       | 39                    | BDM |
| GP3 (5)         | DSI         | 40                    | BDM |
| GP4 (6)         | DSO         | 41                    | BDM |
| GP5 (7)         | BKPT (o.d.) | 38                    | BDM |
| GP6 (9)         | RSTI (o.d.) | 141                   | BDM + EzPort |
| GP7 (10)        | ALLPST      | 42                    | optional (halt indicator) |
| GP8 (11)        | RSTO        | 142                   | optional |
| GP9 (12)        | PSTCLK      | 43                    | optional, measures CPU clock for flash programming |
| GP16 (21)       | EZPQ        | 25 (QSPI_DIN)         | EzPort |
| GP17 (22)       | EZPCS       | 10 (RCON)             | EzPort |
| GP18 (24)       | EZPCK       | 26 (QSPI_CLK)         | EzPort |
| GP19 (25)       | EZPD        | 24 (QSPI_DOUT)        | EzPort |

BKPT and RSTI are driven open-drain (pulled low or released), so they are safe
even if the board has its own pull-ups or a reset supervisor.

**JTAG_EN (pin 44) must be low** for BDM. It has an internal pull-down, so it is
fine unless the board pulls it up.

### Edge connector on this board (mapped by Sašo)

The 9 gold fingers are double-sided: T = top side, B = bottom side, numbered
1-9 from the same end on both sides.

| Finger | Signal  | Pico          | Notes |
|--------|---------|---------------|-------|
| T1     | GND     | GND (pin 3)   | required |
| B1     | VCC     | not connected | probably 3.3 V (unverified): measure it, never tie it to the Pico's 3V3 |
| T2     | RSTI    | GP6 (pin 9)   | |
| B2     | BKPT    | GP5 (pin 7)   | |
| B5     | DSCLK   | GP2 (pin 4)   | 100 Ω series |
| T6     | DSI     | GP3 (pin 5)   | 100 Ω series |
| B6     | DSO     | GP4 (pin 6)   | 100 Ω series |
| T5     | PSTCLK  | GP9 (pin 12)  | optional: clock measuring for flash programming |
| T3     | EZPCS   | GP17 (pin 22) | EzPort, optional |
| B3     | EZPCK   | GP18 (pin 24) | EzPort, optional |
| B4     | EZPD    | GP19 (pin 25) | EzPort, optional |
| T4     | EZPQ    | GP16 (pin 21) | EzPort, optional |
| B8/T8/B7/T7 | PST0-3 | not used  | trace port, not needed |
| B9 / T9 | UART0 TX / RX | USB-serial adapter | console for the test firmware (3.3 V levels) |

ALLPST and RSTO are not on the connector. Leave GP7/GP8 unconnected; the tool
does not need them. Minimum BDM set: T1, T2, B2, B5, T6, B6.

## 3. Host tool setup

```
python3 -m venv .venv
. .venv/bin/activate          # Windows: .venv\Scripts\activate
pip install pyserial
python host/cfv2bdm.py info     # probe version + pin levels
```

The port is auto-detected; pass `--port COM5` or `--port /dev/ttyACM0` if needed.

## 4. First backup (do this before anything else)

```
python host/cfv2bdm.py info            # RSTI and BKPT should read 1, DSO usually 1
python host/cfv2bdm.py connect         # reset into halt, link test, chip ID, flash security
python host/cfv2bdm.py flashinfo       # security/protection regs + config field at 0x400
python host/cfv2bdm.py dump stock.bin  # reads all 512 KB twice and compares the passes
python host/cfv2bdm.py verify stock.bin
```

`connect` writes two patterns into D0 and reads them back, so a bad link fails
loudly instead of producing a garbage dump. The default BDM clock is 250 kHz
(about 20 s per pass). DSCLK must stay below fsys/5. Once things work you can try
`--speed 1000000`.

Optional second backup through EzPort (resets the MCU into EzPort mode, then
back to normal):

```
python host/cfv2bdm.py ez-status
python host/cfv2bdm.py ez-dump stock-ezport.bin
```

The two files should be identical. Keep copies off the PC.

**If the flash reports SECURED**, the dump will not be valid. BDM and EzPort
reads are blocked, and the only way in is a mass erase through JTAG "lockout
recovery" (needs JTAG_EN high). That path is not implemented here, and it
destroys the stock firmware.

## 5. Other commands

```
run-ram image.bin [--addr 0x20000000] [--pc 0x20000400] [--sp ..] [--vbr ..]
                              # reset+halt, load into SRAM, verify, set VBR/SP/PC, go.
                              # Flash is untouched; a reset brings back the stock firmware.
halt | go | step | reset [--halt] | regs
read 0x20000000 256 [--size 1|2|4]
write 0x20000000 deadbeef [--size 4]
clock                         # measure fsys on PSTCLK (GP9), up to ~60 MHz
pins [--bkpt 0|1] [--rsti 0|1]
raw 2180 0000 0000            # raw 17-bit packets, for debugging
```

## 6. Flash programming (experimental)

```
python host/cfv2bdm.py program new.bin --yes [--fsys-khz 8000]
python host/cfv2bdm.py erase --yes
```

`program` resets into halt, sets CFMCLKD for a 150-200 kHz flash clock, mass
erases, programs through the flash backdoor (IPSBAR+0x04000000) and verifies.
It needs the CPU clock after reset: wire PSTCLK to GP9, or pass `--fsys-khz`.
It refuses images that would secure the flash (0x4AC8 in the CFMSEC field at
0x414) unless you pass `--allow-secure`. **Never program without a verified
backup.**

## Assumptions to check on the first real run

These come from the MCF52259 data sheet, the ColdFire debug architecture and
the open-source USBDM sources. They were not verified on silicon:

- BDM bit timing: DSI is set while DSCLK is low and DSO is sampled late in the
  low phase (6 PIO cycles after the falling edge).
- CSR bits: HALT=25, BKPT=24, SSM=4. Control registers: PC 0x80F, SR 0x80E,
  FLASHBAR 0xC04, RAMBAR 0xC05.
- CFM: registers at 0x401D0000, backdoor at 0x44000000, CFMCLKD input = fsys/2.
- EzPort opcodes: RDSR 0x05, READ 0x03; status bit 7 = flash secured.

If `connect` fails, try `--speed 50000`, check `info` pin levels, and try
`raw 0000 0000 0000`. A live target answers `S0000` (not ready) or ` FFFF`
(command complete), never all 1s or all 0s.
