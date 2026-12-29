# Development

## Building

Needs gcc-m68k-linux-gnu (Ubuntu) and Python 3 (standard library only).
`make BOARD=f29` (the default) or `make BOARD=f28`, or `make all-boards`,
builds into `build/<board>/`:

- `kojot-<board>-flash.bin`: bootloader + slot A, for the BDM install
- `kojot-<board>-update.kfw`: the web update file (firmware for both slots)
- `kojot-<board>-test-noconfirm.kfw`: the [update and fallback test](bdm.md#before-closing-the-case-test-update-and-fallback)
- `kojot-<board>-<version>.img`: network installer (stock-format TFTP file)
- F29 only: `kojot-f29-ram.bin` (RAM test image, 8 VLANs, fewer buffers)

Where the code differs per board: `src/board/f29.h` and `src/board/f28.h`
hold pins, flash layout and buffer counts; `src/chip/mcf52258/` and
`src/chip/mcf51cn/` hold startup, bootloader entry, clock, timer, watchdog,
UART, GPIO, flash programming and linker scripts. Everything else is shared.

`tools/mkkfw.py` fills in the slot headers and packs these files. The web page is
`web/index.html`; `make` gzips it into `src/web_data.c`
(`tools/mkweb.py`).

GitHub Actions (`.github/workflows/build.yml`) builds and tests both boards for
each release. Pushes and pull requests don't start it; to try a build without a
release, use "Run workflow" on the Actions tab. The files are under "Artifacts" on the run's page, as
`kojot-f29` and `kojot-f28`: the TFTP image, the web update and the BDM flash
image. The test images and debug files (`.elf`, `.map`) need a local build. `kojot-flasher`
holds both TFTP images and `kojot-flash.py`, ready to install Kojot on stock units.

## Making a release

1. Set `FW_VERSION_STR` in `src/sys.h` (both lines, keep `-noconf` on the first).
2. Add a `## <version>` section at the top of `CHANGELOG.md`. That text becomes
   the description of the release on GitHub.
3. Commit, then tag and push:

   ```
   git tag v<version>
   git push origin main v<version>
   ```

`.github/workflows/release.yml` then builds and tests everything and publishes
the release with these files, none of them zipped except the flasher:
`kojot-<board>-<version>.img`, `kojot-<board>-<version>-update.kfw` and
`kojot-<board>-<version>-flash.bin` for each board, and
`kojot-flasher-<version>.zip` (`kojot-flash.py` with both `.img` files). The
version in the `.kfw`, `.bin` and `.zip` names is added there; the build output
has none. It stops before building if the tag
does not match `src/sys.h` or the changelog has no section for it
(`python3 tools/relnotes.py v<version>` checks that and prints the description).
The description can still be edited on GitHub afterwards.

## Flash layout

### F29

| Range | Contents |
|---|---|
| 0x00000-0x03FFF | bootloader (written by the BDM or network install, never by a web update); 0x400 flash config (unsecured), 0x418-0x43F unit data / MAC |
| 0x04000-0x23FFF | firmware slot A |
| 0x24000-0x43FFF | firmware slot B |
| 0x7C000-0x7FFFF | saved settings (two copies) |

Each slot starts with a 64-byte header (magic, length, CRC-32, sequence
number, version), then the vector table and code; the last 16 bytes of a
slot hold the "confirmed" and "bad" marks. The bootloader starts the valid
slot with the highest sequence number unless it has used up its trial
starts. Details: `src/fwimg.h`, `src/bootsel.c`, `src/fwupdate.c`.

### F28

1 KB sectors.

| Range | Contents |
|---|---|
| 0x00000-0x00FFF | bootloader; 0x3E0-0x3FF unit data (MAC at 0x3E0, oscillator trim 0x3FE/0x3FF), 0x400-0x40F flash config (left erased = unsecured) |
| 0x01000-0x0FFFF | firmware slot A (60 KB) |
| 0x10000-0x1EFFF | firmware slot B (60 KB) |
| 0x1F000-0x1FFFF | saved settings (two 1 KB copies) |

RAM: vectors 0x800000, data from 0x800200, stack down from 0x805F00, status
block 0x805F00 (`python host/cfv1bdm.py read 0x805F00 0x40`), boot info 0x805FE0.

## F28 differences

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
  with 1.8 KB each for 3 web connections (F29: 6, 2, and 6 with 4 KB), and 16 VLANs
  (F29: 64). The web UI is the same.
- No RAM test image (the code does not fit next to its data in 24 KB).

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
  file and checks what every feature writes, and that a feature that was never
  switched on writes nothing. `./swtest trace` prints all register writes, for
  comparing two versions of `switch.c`. Runs on GitHub too.
- `make sfptest && ./sfptest` reads a simulated SFP module over its two I2C lines.
- `make cfgtest && ./cfgtest` checks the conversion of settings saved before 0.13, the
  two copies in flash and the settings text file. Runs on GitHub too.
- `make tapserver && sudo python3 webtest.py f29 ../build/f29/kojot-f29-update.kfw` runs
  the settings API, the settings file with every VLAN in use, `kojot-admin.py` and the
  TFTP update (bad files, lost packets) against the real network code. It also loads the
  page and sends an update through a router with a small MTU. Runs on GitHub too.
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
- `venv/bin/python test/stockemu.py stock.bin build/f29/kojot-f29-flash.bin build/f29/kojot-f29-<version>.img`
  (needs `pip install unicorn` in a venv) checks the network install: it
  takes the TFTP file apart the way the stock app does, then runs the real
  stock bootloader from the dump and the installer in an emulated ColdFire
  with models of QSPI/SPI flash, CFM and UART0. Passing: the final flash
  equals kojot-flash.bin + the unit's data, power cuts in every phase but
  the page-0 rewrite end in a complete install, a damaged image is
  reloaded 3 times and then left alone.
- `venv/bin/python test/f28stockemu.py f28-stock.bin build/f28/kojot-f28-<version>.img`
  does the same for the F28: stock `backup`, then the SNMP upgrade's SPI
  writes in Python, then the real F28 stock bootloader (SPI2 flash model)
  and the installer, then the Kojot boot. Passing: a unit without a
  stock backup is refused with status 20; install ends with Kojot running from slot B with the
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
src/cfgtext.c      settings as a text file
src/fwupdate.c     firmware update, confirm, fallback marks
src/fec.c          Ethernet MAC (polled)
src/net.c          ARP, IPv4, ICMP, DHCP client
src/tcp.c          small TCP server
src/tftp.c         TFTP client for firmware updates
src/http.c         web server and JSON API
src/main.c         init, main loop, console commands
web/index.html     the web UI
docs/              the documentation
tools/             mkweb.py, mkkfw.py, mkstockimg.py, put-unit-data.py, relnotes.py
tools/kojot-flash.py  network install on stock units, runs on the PC
tools/kojot-admin.py  update and set up many switches, runs on the PC
tools/cfv2bdm/     Raspberry Pi Pico BDM probe for the F29 (firmware + host tool)
tools/cfv1bdm/     Raspberry Pi Pico BDM probe for the F28 (firmware + host tool)
test/              PC test harness
```
