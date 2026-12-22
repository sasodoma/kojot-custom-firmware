# Pico ColdFire V1 BDM probe (MCF51CN128, Innbox F28)

A separate Raspberry Pi Pico firmware and host tool for the **F28** board.
The F28 uses an MCF51CN128 (ColdFire V1, 48-pin QFN). Its debug port is a
**single wire, BKGD**, the same electrical protocol as HCS08/S08 parts. It is
not compatible with the F29's DSCLK/DSI/DSO port, which is why this is a
separate firmware. The F29 probe (`tools/cfv2bdm/`) is unchanged.

**Status:** dumping works on real hardware (Sašo, 2026-12-19: 128 KB flash +
RAM read back twice, identical). **Flash programming** (`flash`, added in
1.1) worked on a real F28 the same day (Kojot 0.11.0, 45 KB in about 4 s).

```
pico_cfv1bdm.uf2      ready-to-flash firmware
firmware/             Pico SDK source (PIO bit engine, USB CDC protocol)
host/cfv1bdm.py       host tool (Python 3, pyserial)
host/test_mock.py     offline test with a simulated probe + MCF51CN128
host/test_stub.py     runs the RAM flash routine in an emulated ColdFire (needs unicorn)
```

Version 1.1 (2026-12-19): new `flash` command (host tool only), and the
`--soft` reset into halt also sets CSR2.BFHBR, as the reference manual asks.
Re-flash `pico_cfv1bdm.uf2` for the second; `flash` works with 1.0 too.

Version 1.2 (2026-12-19, host tool only, no Pico re-flash needed): SYNC is
repeated until two readings agree within 2 %, and a failed link check
re-measures the clock up to 4 times instead of giving up. `flash` measures the
bus clock with CLKSW=1, then switches back to the ~8 MHz alternate BDC clock
for all transfers. This fixes the first-try failures seen on hardware
(SDID 0x1C27, D0 0x255A1234, "target did not ACK" right after the MAC line).

## 1. Flash the Pico

Hold BOOTSEL, plug the Pico in, copy `pico_cfv1bdm.uf2` to the RPI-RP2 drive.
It enumerates as "Pico ColdFire V1 BDM". To go back to the F29, flash
`tools/cfv2bdm/pico_cfv2bdm.uf2` again. `cfv1bdm.py` checks which firmware the probe runs and tells you if it's the wrong one.

## 2. Wiring (edge connector mapped by Sašo, 2026-12-19)

The same harness as the F29 works. Only three wires matter:

| Finger | F28 signal | MCF51CN128 48-QFN pin | Pico | Notes |
|--------|-----------|-----------------------|------|-------|
| T1 | GND | 2, 14, 26, 38, pad | GND (pin 3) | required |
| B2 | **BKGD/MS** | 41 | **GP5** (pin 7) | required, the debug wire |
| T2 | **RESET** | 24 | **GP6** (pin 9) | strongly recommended |
| B9 / T9 | TXD1 / RXD1 (SCI1) | 33 / 34 | USB-serial adapter | console, 3.3 V |
| B1 | VDD | 1, 13, 25, 37 | not connected | never tie to the Pico's 3V3 |

All other fingers are unused on the F28. Leave the DSCLK/DSI/DSO/EzPort wires
unplugged, or at least leave them alone: the V1 firmware does not touch GP2-4 or GP16-19.

Power the switch from its own supply. BKGD and RESET are driven open drain
(pulled low or released) with short active-high speed-up pulses, as the BDM
protocol requires. If the wire is long (over about 15 cm) or reads fail, add a
**4.7 kΩ pull-up from BKGD to the board's 3.3 V** (finger B1 once you've confirmed
it's 3.3 V).

If you wire BKGD/RESET to other Pico pins, pass `--bkgd-pin N --reset-pin M`.

## 3. Host tool

```
python -m venv .venv
.venv\Scripts\activate          # Linux: . .venv/bin/activate
pip install pyserial
python host/cfv1bdm.py info     # BKGD=1 RESET=1 expected with the board powered
```

## 4. Dump the F28 flash (do this first)

```
python host/cfv1bdm.py connect               # reset into halt, SYNC, chip ID, security, link test
python host/cfv1bdm.py dump f28-stock.bin    # 128 KB, read twice and compared
python host/cfv1bdm.py verify f28-stock.bin
python host/cfv1bdm.py dump f28-ram.bin --ram   # optional: 24 KB RAM snapshot
```

`connect` should print something like:

```
SYNC: target BDC clock 8.000 MHz
XCSR=0x81 (HALTED, ENBDM=1, CLKSW=0, SECURED=0), ACK on
SDID=0x?C2F (MCF51CN128, rev ?), SRS=0x..
Link check OK
```

There is no clock setting. The probe measures the target's BDC clock with
SYNC and times every bit from that.

### If connect fails

- **"BKGD reads LOW"**: board not powered, wrong finger, or a short.
- **"BKGD idles high but nobody answers"**: check GND. If the stock firmware
  repurposed the BKGD pin as GPIO, use a power-on reset into BDM:
  `python host/cfv1bdm.py connect --por 10`, then switch the switch off and on
  within those 10 seconds. This holds BKGD low through power-up, so the chip
  starts halted no matter what the firmware does.
- **No RESET wire / RESET stuck**: `connect --soft` resets through BDM
  (CSR2.BDFR) instead, or use `--por`.
- **"XCSR reads 0xFF"** or a failed link check: shorten the wires, add the
  4.7 kΩ pull-up, and retry.
- **SECURED**: flash reads are blocked. The only way in is a mass erase, which
  destroys the stock firmware. The tool will not do that.

## 5. Other commands

```
sync | status                 # non-intrusive: BDC clock, XCSR/CSR2/CSR3
halt | go | regs
reset [--halt] [--soft]
read 0xFF8100 16 --size 1     # 24-bit addresses: flash 0x000000, RAM 0x800000, I/O 0xFF8000
write 0x800000 deadbeef
run-ram image.bin [--addr 0x800000] [--pc 0x800400] [--sp ..] [--vbr ..]
pins [--bkgd 0|1] [--reset 0|1]   # 0 = drive low, 1 = release
raw 2d --rx 1                 # raw BDM bytes (here: READ_XCSR)
```

## 6. Program the flash (install Kojot)

```
python cfv1bdm.py flash kojot-f28-flash.bin          # [--soft | --por SEC] [--no-run]
```

What it does, in order:

1. Reset into halt, check the chip and that it is not secured. It refuses an
   image whose flash configuration byte (0x40F) would secure the chip.
2. Read this unit's MAC and oscillator trim (0x3E0-0x3FF). If the image has
   nothing there (the normal case for `kojot-f28-flash.bin`), they are copied
   into the image, so the unit keeps its MAC. With no MAC in either place it
   stops (`--force` overrides). Make the dump first anyway: it is the only way
   back to the stock firmware.
3. Measure the bus clock (BDC clock with CLKSW set) and set the flash clock
   divider to 150-200 kHz.
4. Load a 72-byte flash routine into RAM, erase all 128 sectors, program the
   image 16 KB at a time, read everything back and compare.
5. Reset and run. The firmware's console is on fingers B9/T9, 115200 8N1.

Takes a few seconds. If anything fails halfway, the chip is not bricked:
BDM still works with an erased flash, so just run `flash` again (or program
the stock dump back the same way).

## Assumptions to check on the first real run

These come from the MCF51CN128 data sheet and the open-source USBDM sources.
None of them has been verified on silicon yet:

- BKGD timing as HCS08: host '1' = 4 cycles low, '0' = 13 cycles low, target
  samples at cycle 10. Reads: 4-cycle host pulse, sample at cycle 10. ACK = 16-cycle low pulse.
- Commands: READ_XCSR 0x2D, WRITE_CSR2 0x0E, READ_MEM 0x30/0x34/0x38 + 24-bit
  address, DUMP_MEM 0x32+sz, READ_Rn 0x60+n, READ_CREG 0xE0+n (PC=15, SR=14).
- XCSR bits: 0x80 halted, 0x04 CLKSW, 0x02 SEC (read) / mass ERASE (write!),
  0x01 ENBDM. The probe refuses any XCSR write with bit 1 set.
- SDID at 0xFF8106 reads 0x?C2F.
