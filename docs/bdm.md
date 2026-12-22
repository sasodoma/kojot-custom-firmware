# Installing and debugging over BDM

This is the wired way in: a Raspberry Pi Pico on the edge connector talks to
the MCU's debug port. You need it to keep a copy of the stock firmware, to go
back to stock, or to rescue a switch that no longer starts. For a normal
install use the network ([README](../README.md)), which needs no wiring.

Wiring and probe setup: [tools/cfv2bdm](../tools/cfv2bdm/README.md) for the F29,
[tools/cfv1bdm](../tools/cfv1bdm/README.md) for the F28. The two boards need different
probe firmware. **Dump the stock flash of every unit first**: it is the only
way back, and it holds that unit's MAC address.

## Innbox F29

Run these from the `tools/cfv2bdm` folder.

### RAM test (stock flash untouched, power cycle returns to stock)

```
python host/cfv2bdm.py connect
python host/cfv2bdm.py run-ram ../../build/f29/kojot-f29-ram.bin
```

Watch the console, then plug a PC into LAN1-8, set 192.168.1.x/24 and open
http://192.168.1.215/ (after about 35 s without a DHCP server). In the RAM build:

- The watchdog is **not** armed (after the next reset the stock firmware runs
  and would not feed it).
- **Save** does not write flash. `save force` on the console does, into
  0x7C000-0x7FFFF, which the stock image fills with unused zeros.
- Firmware update is off; the flash backup download works (it returns the
  stock flash).

### Flash install over BDM (replaces stock, including its bootloader)

`build/f29/kojot-f29-flash.bin` is the bootloader plus the firmware in slot A. Add
the unit's MAC from its stock backup, then program (mass erase + program):

```
python ../put-unit-data.py stock.bin ../../build/f29/kojot-f29-flash.bin kojot-mac.bin
python host/cfv2bdm.py program kojot-mac.bin --yes
```

Then **power cycle** (the backup watchdog can only be armed after a
power-on reset; `info` shows "watchdog on"). Going back to stock is
`python host/cfv2bdm.py program stock.bin --yes`; each unit needs its own backup
for its MAC.

## Innbox F28

From the `tools/cfv1bdm` folder, with the V1 probe on the edge fingers
(dump the stock flash first, see its README):

```
python host/cfv1bdm.py flash ../../build/f28/kojot-f28-flash.bin
```

The probe tool keeps the unit's MAC and trim from the chip, erases the whole
flash, programs, verifies and starts the firmware. Back to stock:
`python host/cfv1bdm.py flash f28-stock.bin`. After that, updates go through
the web UI with `build/f28/kojot-f28-update.kfw`, and the update and fallback
test (below) works the same with the `kojot-f28-*` files.

There is no RAM test image for the F28: the code does not fit next to its
data in 24 KB.

## Before closing the case: test update and fallback

Written for the F29, with the BDM wiring and console still attached (the F28
uses `cfv1bdm.py` and the `kojot-f28-*` files):

1. On the console: `reboot` must come back by itself, and `wdtest` must
   come back within a few seconds ("reset cause: watchdog" or similar).
   If either freezes: `python host/cfv2bdm.py halt`, `python host/cfv2bdm.py regs`,
   `python host/cfv2bdm.py read 0x2000FF00 0x40`, `python host/cfv2bdm.py read 0x2000FFE0 0x10`,
   `python host/cfv2bdm.py read 0x40120000 0x10 --size 1` and send the output.
2. Open the web UI, System tab: "<version>, slot A". Download a flash backup
   and keep it with stock.bin.
3. Install `build/f29/kojot-f29-update.kfw`. The page should come back by itself
   with "running from slot B and has been kept". `info` on the console:
   slot B, confirmed, slot A holds the same version.
4. Fallback: install `build/f29/kojot-f29-test-noconfirm.kfw` (goes to slot A, since
   B is running). This test build never confirms itself and restarts after
   60 s. Expect three starts of "<version>-noconf" about a minute apart, then
   the switch is back on the normal build from slot B, and the console says slot A was
   marked bad.
5. Install `kojot-f29-update.kfw` once more so both slots hold a good firmware.

If all of that works, the wiring can come off.

## Status block (over BDM)

On the F28 it is at 0x805F00 (`python host/cfv1bdm.py read 0x805F00 0x40`). On the F29
at 0x2000FF00, magic `KOJT`: `python host/cfv2bdm.py halt`, then
`python host/cfv2bdm.py read 0x2000FF00 0x38`.
Offsets: 0x04 version, 0x08 main loop counter (should keep rising),
0x0C clock in Hz (80000000 expected), 0x10 reset cause (RSR), 0x11 1 = 80 MHz
from crystal / 0 = 48 MHz fallback, 0x14/0x18 AR8328 reg 0 of chip 0/1,
0x1C IP, 0x20 uptime s, 0x24/0x28 FEC RX/TX frames, 0x2C/0x30 last CPU
exception vector and PC, 0x34 measured timer clock.

## Hardware checklist

The settings come from the stock firmware and the datasheets. Not every item
has been checked on a real board yet, so go through them after bigger changes:

1. Clock: 80 MHz from the 25 MHz crystal (as stock). If it doesn't lock it
   falls back to 48 MHz from the internal oscillator (status 0x11 = 0). The
   console must be readable at 115200 either way.
2. `ports`: link and speed on LAN1-8 match what is plugged in.
3. Ping the switch (DHCP address, or 192.168.1.215; FEC + MII to chip 0 port 0). If nothing answers,
   `sw r 0 0x7c` (CPU port status) and `info` (RX/TX frame counts) help.
4. Traffic between LAN1-4 and LAN5-8 (crosses the port 5 trunk).
5. A VLAN test: put two ports in VLAN 10 untagged, check they only see each
   other; then tagged on a third port with a VLAN-aware PC.
6. Fiber link in auto mode (1000BASE-X expected for the 1.25G module).
7. Save, power cycle, config still there (flash erase/program from RAM).
8. Watchdog: `mw 0x40140000 0` should do nothing (write-once); a stuck loop
   can be faked with BDM halt + resume after ~5 s; the RSR byte in the
   status block shows the reset cause.
9. Storm limit and CPU limit: the AR8328 rate units are taken from the
   datasheet; check with a broadcast flood that the limit roughly holds.
10. Port LEDs: left at the AR8328 defaults, which may differ from stock.
