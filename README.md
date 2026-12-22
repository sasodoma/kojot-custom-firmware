# Kojot switch firmware 0.12.0

Replacement firmware for the Iskratel "Borea Kojot V2" boards, built from
one source tree for two models:

| `make BOARD=...` | Model | MCU | Output |
|---|---|---|---|
| `f29` (default) | Innbox F29 | MCF52258 (ColdFire V2, 512 KB flash, 64 KB RAM) | `build/f29/` |
| `f28` | Innbox F28 | MCF51CN128 (ColdFire V1, 128 KB flash, 24 KB RAM) | `build/f28/` |

Both have the same PCB with 2x AR8328. The firmware keeps the switching
features of the stock firmware, drops VoIP, and replaces the old management
with a small web UI. Everything below is written for the F29 unless it says
otherwise; the F28 differences are in "Innbox F28" further down.

**Status:** 0.9.0 ran from RAM on the board (clock, both switch chips,
LAN link, web UI OK). 0.10.0 adds a bootloader, two firmware slots, web
firmware update with automatic fallback, and a flash backup download;
those have only been tested on a PC so far (see "PC tests"). On the board,
0.10.0 wrote an update fine but froze on the restart (soft reset while
running from the PLL); 0.10.1 switches the clocks back to the power-on
state before resetting and in the bootloader, as the stock firmware does.
0.10.1 passed `reboot` and `wdtest` on the board. 0.10.2 fixes a slot that
had just failed its trial being refused again after a new upload (its
trial counter in SRAM was not reset); Sašo confirmed update and fallback on
the board. 0.11.0 splits the code into shared parts and a chip layer and
adds the F28 build; for the F29 nothing changes in behaviour (the
bootloader is byte for byte the same as in 0.10.2), but image files now
carry a board id so an F28 file is refused by an F29 and the other way round.
0.11.1 (F28 only change): console baud rate fixed (the SCI runs from the CPU
clock); first F28 install over BDM worked on 2026-12-19, switch chips and
port links came up, but the FEC received nothing.
0.11.2 (F28 only change): CPU port clock edge as in stock F28 (chip 0
PORT0_PAD_CTRL 0x500 instead of the F29's 0x600), did not fix FEC rx 0 or the dark LEDs on hardware.
0.11.3 (F28 only change): PTE4, PTE5 and PTC7 driven low at boot as stock F28
does (stock 0x4A94): port and status LEDs work on hardware, FEC still rx 0.
0.11.4 (F28 only change): PTA0 PHYCLK outputs the 25 MHz oscillator
(SOPT3 = 1) and PTD4/PTD5 are muxed to EXTAL/XTAL, both as stock F28 does.
Hardware: still nothing on the MII (switch sent ~180 frames to the CPU port,
FEC got none; the switch got nothing from the FEC).
0.11.5: console keeps up with pasted text on the F28 (SCI drained into a
ring from every wait loop); debug commands `fecloop` (FEC internal
loopback, both boards) and `miiprobe` (F28: samples the MII pins).
0.11.6 (F28): the real FEC fix. The MCF51CN128 turns the input filter on
for every pin at reset (PTxIFE = 0xFF), which filters out the 25 MHz MII
clocks; stock writes PTAIFE = 0x06, PTBIFE = 0xF4. Found by comparing a
live BDM register snapshot of stock with Kojot.
0.12.0: DHCP is on by default and 192.168.1.215 is the fallback, taken only
if nobody else uses it; a DHCP server that refuses requests can no longer
cause a fast retry loop. Tested on a PC only so far.

## What it does

- 8 copper ports (LAN1-8) + fiber uplink, the two AR8328s joined by the
  port 5 trunk (always tagged, carries every VLAN).
- 802.1Q VLANs: up to 16, each port untagged in one VLAN (its PVID) and
  tagged in any others. Default: everything untagged in VLAN 1.
- Per port: enable/disable, speed (auto, 10/100 half/full, 1000 full),
  flow control, a name; link/speed and RX/TX byte, error and broadcast
  counters on the Status tab.
- Fiber: auto (tries 1000BASE-X and 100BASE-FX in turn every 5 s until a
  link comes up, as stock did), or fixed 1000 / 100.
- Broadcast/multicast/unknown-unicast storm limit per port (off by default).
- Fixes for the stock failures:
  - Backup watchdog that really resets the chip (~3 s). Stock used the core
    watchdog in interrupt mode and fed it from the tick interrupt, so a hung
    main loop never recovered.
  - The MCU port is a normal VLAN member in the management VLAN only, with
    no Atheros header and no "bypass lookup" frames, which is the most likely
    cause of the stock flooding. Traffic into the CPU is rate limited
    (20 Mbit/s) and the CPU's own transmit is capped in software.
  - FEC transmit hang or bus error resets the FEC instead of locking up.

## Web UI

The address comes from DHCP (hostname `kojot-switch`). If no server answers,
after about 35 s it is `http://192.168.1.215/` (mask /24, gateway 192.168.1.1).
Login **admin / admin**. Tabs: Status, Ports, VLANs, System. Changes are applied
at once but are only kept after **Save** (the page says when something is
unsaved). System tab: hostname, password, DHCP or static IP, management
VLAN, fiber mode, storm limit, reboot, clear counters, defaults (defaults
keeps the current IP and password, so you don't lock yourself out), and
the Firmware box (below).

DHCP is on by default. After 30 s without a lease the switch probes the
fallback address (three ARP probes) and takes it only if nobody answers;
otherwise it stays without an address and tries again after 60-76 s. If
another user of the address shows up later, it gives the address up. So of
several switches in one network without DHCP only one has a web page: give it
another address and the next one appears. While on the fallback address the
switch keeps asking for a lease (every 30 s, faster after a cable is plugged
in) and moves to it when it gets one. None of this applies to a static
address set with DHCP off. Settings saved by an older
version are kept, so a unit saved with a static address stays on it.

Only one request per TCP connection, 6 connections at a time (3 in the
RAM build). Requests that change things need the `X-Kojot: 1` header,
which the page sends, so a link on another site can't change the switch.

## Serial console

UART0 on the edge fingers (B9 = TX, T9 = RX, T1 = GND), 115200 8N1.
`help` lists the commands:

```
info                        firmware, clock, IP, counters
ports | vlans | vtu         port status, VLAN config, switch VLAN table
ip dhcp | ip <a.b.c.d> <mask> [gw]   set management IP (applied, not saved)
mgmt <vid>                  management VLAN
passwd [pw]                 web password (empty = no login)
save [force] | defaults | reboot
sw r <chip> <reg> | sw w <chip> <reg> <val>     AR8328 registers
mii r <bus> <phy> <reg> | mii w <bus> <phy> <reg> <val>
md <addr> [len] | mw <addr> <val>  memory (32-bit)
gpio                        GPIO dump
```

If you lose the web login: `passwd newpw`, `save` on the console.

## Status block (over BDM)

At 0x2000FF00, magic `KOJT`: `python host/cfv2bdm.py halt`, then
`python host/cfv2bdm.py read 0x2000FF00 0x38`.
Offsets: 0x04 version, 0x08 main loop counter (should keep rising),
0x0C clock in Hz (80000000 expected), 0x10 reset cause (RSR), 0x11 1 = 80 MHz
from crystal / 0 = 48 MHz fallback, 0x14/0x18 AR8328 reg 0 of chip 0/1,
0x1C IP, 0x20 uptime s, 0x24/0x28 FEC RX/TX frames, 0x2C/0x30 last CPU
exception vector and PC, 0x34 measured timer clock.

## Firmware box (System tab)

- **Download flash backup**: the whole 512 KB internal flash
  (`kojot-flash-<mac>.bin`): bootloader, both firmware slots, the unit MAC
  and the saved settings, including the web password. It can be written
  back with `cfv2bdm.py program` if the case is ever opened again. In the
  RAM build it is simply the stock flash.
- **Install update**: choose `kojot-update.kfw` and click Install. The file
  holds the firmware linked for both slots; the switch writes the copy for
  the slot it is *not* running from, checks its CRC in flash, and only then
  makes it the newest slot and restarts. The running firmware is never
  touched, so a bad or interrupted upload changes nothing (the page says
  so).
- After the restart the new firmware is **on trial**. Opening the web UI
  with the password confirms it (the page does that by itself after an
  update, it keeps polling until the switch is back). If the new firmware
  crashes, hangs (watchdog), or nobody opens the page within 5 minutes, it
  restarts; after 3 such starts the bootloader goes back to the previous
  firmware, which then marks the failed slot bad. Worst case that takes
  about 15 minutes. A power cycle during the trial counts from 0 again.
- The console `info` shows which slot runs, whether it is confirmed, and
  what the other slot holds.

### Flash layout

| Range | Contents |
|---|---|
| 0x00000-0x03FFF | bootloader (only ever written over BDM); 0x400 flash config (unsecured), 0x418-0x43F unit data / MAC |
| 0x04000-0x23FFF | firmware slot A |
| 0x24000-0x43FFF | firmware slot B |
| 0x7C000-0x7FFFF | saved settings (two copies) |

Each slot starts with a 64-byte header (magic, length, CRC-32, sequence
number, version), then the vector table and code; the last 16 bytes of a
slot hold the "confirmed" and "bad" marks. The bootloader starts the valid
slot with the highest sequence number unless it has used up its trial
starts. Details: `src/fwimg.h`, `src/bootsel.c`, `src/fwupdate.c`.

## Running it

From the `tools/cfv2bdm` folder, with the Pico on the edge fingers.

### 1. RAM test (stock flash untouched, power cycle returns to stock)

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

### 2. Flash install over BDM (replaces stock, including its bootloader)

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

### 2b. Network install from the stock firmware (no BDM, no wiring)

The easy way, for both boards, is the script in "Installing with
kojot-flash.py" below. This is what it does, by hand:

`build/f29/kojot-f29-0.12.0.img` installs Kojot through the stock firmware's own
TFTP upgrade, over a LAN cable. It worked on a real F29 on 2026-12-22
(started by the script, over SNMP); on a PC the real stock bootloader was run
on it in an emulator (see "PC tests").

1. PC on 192.168.1.x (not .215), cable in any LAN port, TFTP server
   (e.g. Tftpd64 on Windows, allow it through the firewall) serving
   `kojot-f29-0.12.0.img`. `ping 192.168.1.215` must answer.
2. `telnet 192.168.1.215` (the stock telnet shell has no login), then:

   ```
   system set firmware 192.168.1.10/kojot-f29-0.12.0.img
   system upgrade
   ```

   (your PC's IP instead of .10). Keep the name: the stock firmware wants
   `.img` and compares the text after the first `-` (here `f29-0.12.0`) with
   its own version, which must differ.
3. The switch downloads 194 KB, the telnet session drops a few seconds
   later (restart), the stock bootloader copies the image into flash, the
   installer writes Kojot, and the switch restarts again. About 10-20 s.
   Do not cut the power during this time.
4. Kojot comes up on its DHCP address, or at http://192.168.1.215/ after
   about 35 s without a DHCP server (admin / admin), with the unit's
   own MAC. **Power cycle once** so the backup watchdog gets armed, log in
   once (that confirms the firmware), and check System and Status.

What happens inside: the stock upgrade format lets the image choose the
flash address, and the stock bootloader does not check it. The image puts a
small installer at 0x2000 (where the stock bootloader jumps) and Kojot
(`kojot-flash.bin`) at 0x24040. The installer runs from SRAM, checks the
Kojot image (CRC-32), writes slot A, erases the old stock code and config
pages, then replaces the stock bootloader page with the Kojot bootloader
(keeping 0x418-0x43F, MAC etc.), erases its own copy and restarts.

Power cuts: harmless before the bootloader page is rewritten (the stock
bootloader and installer are still there and start over) and after it.
The one unsafe moment is the ~0.1 s in which page 0 is erased and
reprogrammed; a cut exactly then needs the BDM probe. If the image turns
out damaged in flash, the installer has the stock bootloader copy it from
the SPI flash again (3 tries), then stops (BDM needed). Progress is printed
on UART0 if anything is listening.

Built by `make` (`inst/`, `src/chip/mcf52258/inst.ld`, `tools/mkstockimg.py`). The format
of the stock upgrade file is described in `tools/mkstockimg.py`.

### 2c. Installing with kojot-flash.py (F28 and F29)

`tools/kojot-flash.py` does the network install from a stock switch by itself.
It needs Python 3.8 or newer and nothing else. Put it in one folder with
`kojot-f28-0.12.0.img` and `kojot-f29-0.12.0.img` (GitHub Actions packs the
three as `kojot-flasher`) and run:

```
python kojot-flash.py              (Linux: sudo python3 kojot-flash.py)
```

It asks which address of the PC to use and whether to run a DHCP server there,
then finds the switch or asks for its address, shows model, stock version and
MAC, and flashes after you type `yes`. Model, version and MAC are read over
SNMP (`1.3.6.1.4.1.1332.1.1.6`: `.1.1.0`, `.1.2.0`, `.2.5.0`, the same in both
stock firmwares); the upgrade is the pair of OIDs under "F28 network install",
which the F29 has at `.6.4` instead of `.4.4`. Afterwards it waits for
Kojot and logs in once, which confirms the firmware. An F29 then still needs
one power cycle to arm its watchdog.

- Windows Firewall asks about Python the first time: allow it, for public
  networks too, or the switch cannot fetch the image.
- With a direct cable give the PC a fixed address (192.168.1.10, mask
  255.255.255.0). A stock switch without DHCP is at 192.168.1.215.
- The DHCP server is only for a direct cable. It stays off if another server
  answers, stops if one shows up, and answers only Iskratel MACs (00:d0:50)
  unless started with `--dhcp-any`.
- It refuses stock versions other than 2.1.2-0.1 (F28) and 2.2.1b1-0.1 (F29),
  which the installers were made for.
- `--help` lists options to skip the questions.

Status: installed Kojot on a real F28 and a real F29 on 2026-12-22. The stock
SNMP agent answers a set without repeating the value, so the script reads it
back. `test/flashtest.py` runs it against a simulated switch.

### 3. Before closing the case: test update and fallback

With the BDM wiring and console still attached:

1. On the console: `reboot` must come back by itself, and `wdtest` must
   come back within a few seconds ("reset cause: watchdog" or similar).
   If either freezes: `python host/cfv2bdm.py halt`, `python host/cfv2bdm.py regs`,
   `python host/cfv2bdm.py read 0x2000FF00 0x40`, `python host/cfv2bdm.py read 0x2000FFE0 0x10`,
   `python host/cfv2bdm.py read 0x40120000 0x10 --size 1` and send the output.
2. Open the web UI, System tab: "0.12.0, slot A". Download a flash backup
   and keep it with stock.bin.
3. Install `build/f29/kojot-f29-update.kfw`. The page should come back by itself
   with "running from slot B and has been kept". `info` on the console:
   slot B, confirmed, slot A holds 0.12.0.
4. Fallback: install `build/f29/kojot-f29-test-noconfirm.kfw` (goes to slot A, since
   B is running). This test build never confirms itself and restarts after
   60 s. Expect three starts of "0.12.0-noconf" about a minute apart, then
   the switch is back on 0.12.0 from slot B, and the console says slot A was
   marked bad.
5. Install `kojot-update.kfw` once more so both slots hold a good firmware.

If all of that works, the wiring can come off.

## Innbox F28

Same PCB, MCF51CN128 instead of the MCF52258, no VoIP parts. Pins and clock
come from the stock F28 firmware:

- Clock: 25 MHz crystal, PLL to 50 MHz CPU / 25 MHz bus (as stock). Without
  the crystal it runs on the internal reference at about 48 MHz.
- Console: SCI1 on fingers B9 (TX) / T9 (RX), 115200 8N1. The SCIs are the
  one peripheral clocked from the full 50 MHz CPU clock rather than the
  25 MHz bus (0.11.0 got this wrong and sent at 230400).
- MDIO mux PTC1, switch resets PTB2 + PTC5, fiber PHY reset PTC2, PTB1 low.
  GPIO names on the console are `PA0`..`PE5` (`gpio` shows the ports).
- Watchdog: the COP, 1 s, armed by the bootloader on every start (so the
  F28 needs no power cycle to arm it). `reboot` resets through an illegal
  instruction; the reset cause then reads "software (or illegal opcode)".
- RAM is 24 KB, so the F28 build keeps 4 receive buffers, 1 transmit buffer
  and 3 web connections (F29: 6, 2, 6). The web UI is the same.
- No RAM test image (the code does not fit next to its data in 24 KB).
  Install over BDM with the F28 probe, or over the network from the stock
  firmware (below).

F28 flash layout (1 KB sectors):

| Range | Contents |
|---|---|
| 0x00000-0x00FFF | bootloader; 0x3E0-0x3FF unit data (MAC at 0x3E0, oscillator trim 0x3FE/0x3FF), 0x400-0x40F flash config (left erased = unsecured) |
| 0x01000-0x0FFFF | firmware slot A (60 KB) |
| 0x10000-0x1EFFF | firmware slot B (60 KB) |
| 0x1F000-0x1FFFF | saved settings (two 1 KB copies) |

RAM: vectors 0x800000, data from 0x800200, stack down from 0x805F00, status
block 0x805F00 (`python host/cfv1bdm.py read 0x805F00 0x40`), boot info 0x805FE0.

Install, from the `tools/cfv1bdm` folder with the V1 probe on the edge
fingers (dump the stock flash first, see its README):

```
python host/cfv1bdm.py flash ../../build/f28/kojot-f28-flash.bin
```

The probe tool keeps the unit's MAC and trim from the chip, erases the whole
flash, programs, verifies and starts the firmware. Back to stock:
`python host/cfv1bdm.py flash f28-stock.bin`. After that, updates go through
the web UI with `build/f28/kojot-f28-update.kfw`, and the update and fallback
test (step 3 above) works the same with the `kojot-f28-*` files.

### F28 network install from the stock firmware (SNMP, no BDM)

`make BOARD=f28` also builds `build/f28/kojot-f28-<ver>.img`, a stock-format
upgrade file for the F28 stock firmware 2.1.2-0.1. That firmware has no
telnet; its upgrade is started over SNMP (Iskratel MIB, enterprises 1332),
OIDs under `1.3.6.1.4.1.1332.1.1.6.4.4`:

| OID | |
|---|---|
| `.1.0` FirmwarePath | string, `<tftp server ip>/<name>-<version>.img` (<= 64 chars; the version after the first `-` must differ from `2.1.2-0.1`) |
| `.2.0` Firmware | set any integer to start; get = status: 2 running, 16 TFTP failed, 17 flash error, 18 bad image, 20 no backup |

**Catch: the stock firmware only upgrades if a backup copy of itself is in
the SPI flash.** A factory unit has none and answers status 20. The backup
is made by the `backup` command on the serial console (once per unit; it
copies the running firmware to both SPI banks and restarts). No SNMP command
makes it. To see whether a unit has one without opening it, set FirmwarePath
to a file that does not exist (no TFTP server running), start, read the
status: 20 = no backup, 16 = backup present.

Install (TFTP server serving the file, e.g. tftpd64 on 192.168.1.10):

```
snmpset -v1 -c private <switch> 1.3.6.1.4.1.1332.1.1.6.4.4.1.0 s "192.168.1.10/kojot-f28-0.12.0.img"
snmpset -v1 -c private <switch> 1.3.6.1.4.1.1332.1.1.6.4.4.2.0 i 1
snmpget -v1 -c private <switch> 1.3.6.1.4.1.1332.1.1.6.4.4.2.0      (2 = downloading)
```

The stock app downloads the file into the SPI flash and restarts; the stock
bootloader copies it to internal flash 0x1800 and starts the installer
(`inst/inst-f28.c`, progress on the console at 115200). Kojot then comes up
on its DHCP address, or on 192.168.1.215 after about 35 s without a DHCP server
(admin/admin). What it does:

- checks the Kojot bootloader and firmware CRCs before changing anything;
  if they are bad it changes nothing and stops, and after 5 watchdog
  restarts the stock bootloader goes back to the stock firmware backup
- writes the Kojot bootloader to 0x0000-0x0FFF with the unit's MAC and
  trims from 0x3E0-0x3FF, sector 0 (reset vectors) last. **This is the one
  step (some tens of ms) where a power cut needs the BDM probe.**
- erases 0x1000-0xFFFF (old stock, installer, slot A) and the settings
- restarts; the firmware is already in slot B (the stock bootloader put
  it at 0x10000), so Kojot runs from slot B with slot A empty

The install and the `private` community work on real units. Untested so far:
the console baud during the installer (assumes the stock bootloader's ~48 MHz
clock).

## Things to check on the first run

These are guesses from the stock firmware and the datasheets, not yet seen
working on the board:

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

## Building

Needs gcc-m68k-linux-gnu (Ubuntu) and Python 3 (standard library only).
`make BOARD=f29` (the default) or `make BOARD=f28`, or `make all-boards`,
builds into `build/<board>/`:

- `kojot-<board>-flash.bin`: bootloader + slot A, for the BDM install
- `kojot-<board>-update.kfw`: the web update file (firmware for both slots)
- `kojot-<board>-test-noconfirm.kfw`: the fallback test above
- `kojot-<board>-<version>.img`: network installer (stock-format TFTP file)
- F29 only: `kojot-f29-ram.bin` (RAM test image)

Where the code differs per board: `src/board/f29.h` and `src/board/f28.h`
hold pins, flash layout and buffer counts; `src/chip/mcf52258/` and
`src/chip/mcf51cn/` hold startup, bootloader entry, clock, timer, watchdog,
UART, GPIO, flash programming and linker scripts. Everything else is shared.

`tools/mkkfw.py` fills in the slot headers and packs these files. The web page is
`web/index.html`; `make` gzips it into `src/web_data.c`
(`tools/mkweb.py`).

GitHub Actions (`.github/workflows/build.yml`) builds both boards on every push
and pull request. The files are under "Artifacts" on the run's page, as
`kojot-f29` and `kojot-f28`: the TFTP image, the web update and the BDM flash
image. The test images and debug files (`.elf`, `.map`) need a local build. `kojot-flasher` holds
both TFTP images and `kojot-flash.py`, ready to install Kojot on stock units.

## PC tests

`test/` builds the network and web code for Linux:

- `make tapserver && sudo ./tapserver [N]` runs the IP stack, TCP and HTTP
  server on a TAP interface (PC side 192.168.1.1, switch 192.168.1.215),
  dropping every Nth frame it sends when N is given (`DHCP=1`: start with DHCP
  as the real defaults do). Results so far:
  every request succeeded with 20%, 25% and 33% transmit loss
  (6-8 parallel requests, worst 7.5 s), and 40 parallel requests at 20% loss.
- `make dhcptest && ./dhcptest` runs the DHCP client and the fallback address
  against a simulated clock and network (no server, server coming and going,
  refused requests, address in use, two switches). Runs on GitHub too.
- `make swtest && ./swtest` runs the switch setup against a fake register
  file and prints the VLAN table and port registers it would write.
- With `FLASH=../build/f29/kojot-f29-flash.bin`, tapserver also simulates the
  internal flash: the backup download returns it, and uploads are written
  into it (saved to /tmp/host-flash.bin). Tested: good update, random
  file, corrupted image (CRC), missing X-Kojot header, aborted and
  truncated uploads; a 512 KB backup takes 0.2 s without loss.
- `make BOARD=f28 ...` builds the same tests with the F28 flash layout
  (tested: F28 update into slot B, boot choice and fallback, F29 file
  refused by the F28 and the other way round).
- `venv/bin/python test/f28emu.py build/f28/kojot-f28-flash.bin f28-stock.bin`
  (needs `pip install unicorn` in a venv) boots the F28 image in an emulated
  ColdFire with models of the MCF51CN128 clock, timer, SCI1, flash and FEC:
  bootloader to slot A, PLL at 50 MHz, banner and console commands, `save`
  into 0x1F000, `reboot`, and the saved config loading on the next start.
  Passing. (Console `save` on the PC harness `tapserver` reports a failure
  on both boards: the fake flash stores words big-endian, the PC is
  little-endian. That is the harness, not the firmware.)
- `make tapserver && sudo python3 flashtest.py <f28 .img> <f29 .img>` runs
  `tools/kojot-flash.py` against a simulated stock switch (SNMP, TFTP and DHCP
  client as read out of the stock firmware) in network namespaces, then lets
  it find the real Kojot network code. Covers lost packets, DHCP, the fallback
  address and the ways the stock firmware refuses. Runs on GitHub too.
- `make bootsim && ./bootsim flash.bin` runs the bootloader's slot choice on
  a flash image through a power-on and several unconfirmed resets
  (after an update: B, B, B, then back to A with B marked failed).

- `venv/bin/python test/stockemu.py stock.bin build/f29/kojot-f29-flash.bin build/f29/kojot-f29-0.12.0.img`
  (needs `pip install unicorn` in a venv) checks the network install: it
  takes the TFTP file apart the way the stock app does, then runs the real
  stock bootloader from the dump and the installer in an emulated ColdFire
  with models of QSPI/SPI flash, CFM and UART0. Passing: the final flash
  equals kojot-flash.bin + the unit's data, power cuts in every phase but
  the page-0 rewrite end in a complete install, a damaged image is
  reloaded 3 times and then left alone.

- `venv/bin/python test/f28stockemu.py f28-stock.bin build/f28/kojot-f28-0.12.0.img`
  does the same for the F28: stock `backup`, then the SNMP upgrade's SPI
  writes in Python, then the real F28 stock bootloader (SPI2 flash model)
  and the installer, then the Kojot boot. Passing: factory unit refused
  with status 20; install ends with Kojot running from slot B with the
  unit's MAC; power cut after the bootloader rewrite still boots Kojot;
  a damaged image changes nothing and after 6 watchdog resets the stock
  bootloader restores the stock firmware from the backup bank.

## Layout

```
boot/boot.c        bootloader slot choice (entry: src/chip/<chip>/boot.S)
inst/              one-time network installers: inst.c for stock F29 units (runs at 0x2000),
                   inst-f28.c for stock F28 units (runs at 0x1800)
src/board/         f29.h, f28.h: pins, flash layout, RAM budget per board
src/chip/mcf52258/ F29 chip layer: start.S, boot.S, sys.c (clock, timers,
                   watchdog), uart.c, gpio.c, flash.c, *.ld
src/chip/mcf51cn/  F28 chip layer: the same files, plus libgcc.c (division)
src/console.c      printf on the chip's UART
src/fecregs.h      FEC registers (same block on both chips)
src/mdio.c         FEC MDIO + mux, PHY access
src/ar8328.c       paged AR8328 register access
src/switch.c       port/VLAN/trunk/fiber setup, link and counter polling
src/config.c       config defaults, checks, flash slots
src/fwimg.h        flash layout, slot and update file format
src/bootsel.c      slot checks and boot choice (bootloader + firmware)
src/fwupdate.c     web update, confirm, fallback marks
src/fec.c          Ethernet MAC (polled)
src/net.c          ARP, IPv4, ICMP, DHCP client
src/tcp.c          small TCP server
src/http.c         web server and JSON API
src/main.c         init, main loop, console commands
web/index.html     the web UI
tools/             mkweb.py, mkkfw.py, mkstockimg.py, put-unit-data.py
tools/kojot-flash.py  network install on stock units, runs on the PC
tools/cfv2bdm/     Raspberry Pi Pico BDM probe for the F29 (firmware + host tool)
tools/cfv1bdm/     Raspberry Pi Pico BDM probe for the F28 (firmware + host tool)
test/              PC test harness
```
