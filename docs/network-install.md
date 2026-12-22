# Network install: how it works

The guide is in the [README](../README.md). This page covers the script's
options, what happens inside the switch, and how to do it by hand.

## kojot-flash.py

`tools/kojot-flash.py` does the network install from a stock switch by itself.
It needs Python 3.8 or newer and nothing else. Put it in one folder with
`kojot-f28-<version>.img` and `kojot-f29-<version>.img` (GitHub Actions packs the
three as `kojot-flasher`) and run:

```
python kojot-flash.py              (Linux: sudo python3 kojot-flash.py)
```

It asks which address of the PC to use and whether to run a DHCP server there,
then finds the switch or asks for its address, shows model, stock version and
MAC, and flashes after you type `yes`. Model, version and MAC are read over
SNMP (`1.3.6.1.4.1.1332.1.1.6`: `.1.1.0`, `.1.2.0`, `.2.5.0`, the same in both
stock firmwares); the upgrade is the pair of OIDs under "F28 by hand" below,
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

## F29 by hand (telnet)

The F29 can be upgraded through its telnet shell or with the same SNMP calls as
the F28 (OIDs `.6.4.1.0` and `.6.4.2.0` instead of `.4.4.1.0` and `.4.4.2.0`). The
script uses SNMP. The telnet way was found in the stock firmware but has not
been tried on a real switch.

`kojot-f29-<version>.img` installs Kojot through the stock firmware's own
TFTP upgrade, over a LAN cable.

1. PC on 192.168.1.x (not .215), cable in any LAN port, TFTP server
   (e.g. Tftpd64 on Windows, allow it through the firewall) serving
   `kojot-f29-<version>.img`. `ping 192.168.1.215` must answer.
2. `telnet 192.168.1.215` (the stock telnet shell has no login), then:

   ```
   system set firmware 192.168.1.10/kojot-f29-<version>.img
   system upgrade
   ```

   (your PC's IP instead of .10). Keep the name: the stock firmware wants
   `.img` and compares the text after the first `-` (here `f29-<version>`) with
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

## F28 by hand (SNMP)

`kojot-f28-<version>.img` is a stock-format upgrade file for the F28 stock
firmware 2.1.2-0.1. That firmware has no telnet; its upgrade is started over SNMP (Iskratel MIB, enterprises 1332),
OIDs under `1.3.6.1.4.1.1332.1.1.6.4.4`:

| OID | |
|---|---|
| `.1.0` FirmwarePath | string, `<tftp server ip>/<name>-<version>.img` (<= 64 chars; the version after the first `-` must differ from `2.1.2-0.1`) |
| `.2.0` Firmware | set any integer to start; get = status: 2 running, 16 TFTP failed, 17 flash error, 18 bad image, 20 no backup |

**Catch: the stock firmware only upgrades if a backup copy of itself is in
the SPI flash.** A new unit out of the box had one; a unit that had been
opened and debugged did not, and answers status 20. The backup is made by the
`backup` command on the serial console (once per unit; it copies the running
firmware to both SPI banks and restarts). No SNMP command
makes it. To see whether a unit has one without opening it, set FirmwarePath
to a file that does not exist (no TFTP server running), start, read the
status: 20 = no backup, 16 = backup present.

Install (TFTP server serving the file, e.g. tftpd64 on 192.168.1.10):

```
snmpset -v1 -c private <switch> 1.3.6.1.4.1.1332.1.1.6.4.4.1.0 s "192.168.1.10/kojot-f28-<version>.img"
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
