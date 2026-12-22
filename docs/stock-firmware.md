# Stock firmware

Notes on what these switches ship with, from reading the stock firmware (F28
2.1.2-0.1, F29 2.2.1b1-0.1, built in 2012 on Freescale's MQX RTOS) and from trying
things on real units. The firmware itself is not in this repository.

## Access

| | Innbox F28 | Innbox F29 |
|---|---|---|
| Default address | 192.168.1.215 /24, or DHCP | 192.168.1.215 /24, or DHCP |
| Web page | none | none |
| Telnet | none | port 23, no login |
| SNMP | communities `public` and `private` | communities `public` and `private` |
| Serial console | 115200 8N1, on the [edge connector](hardware.md#edge-connector) | the same |

The console (and telnet on the F29) is a small shell. On the F29 it has
`ipconfig`, `ping`, `netstat`, `config`, `switch`, `system` and `?`.

Factory reset on the F29, according to the code: connect LAN5 to LAN8 with a cable,
leave every other port empty, and power on.

## SNMP

Everything is below `1.3.6.1.4.1.1332.1.1.6` (enterprise 1332, Iskratel).

| OID | F28 | F29 |
|---|---|---|
| `.1.1.0` product | `InnboxF28` | `InnboxF29` |
| `.1.2.0` firmware version | `2.1.2-0.1` | `2.2.1b1-0.1` |
| `.2.5.0` MAC address, as hex text | yes | yes |
| upgrade file, `<TFTP server>/<file>.img` | `.4.4.1.0` | `.6.4.1.0` |
| upgrade start (write) and status (read) | `.4.4.2.0` | `.6.4.2.0` |
| factory settings, restart (**never write these by accident**) | `.4.1`, `.4.2` | `.6.1`, `.6.2` |

Upgrade status: 2 running, 3 name or version refused, 16 TFTP failed, 17 flash
error, 18 bad image, 19 bad path, 20 no backup copy, 21 other error. The agent
answers a write without repeating the value, so read it back to be sure.

The upgrade is what Kojot uses to get in, see
[network-install.md](network-install.md). The file format is described in
[tools/mkstockimg.py](../tools/mkstockimg.py).

## Why it hangs and floods

This comes from reading the F29 code. None of it was caught in the act, so take it
as the most likely explanation.

- **The watchdog cannot recover a hang.** It is set to raise an interrupt
  instead of a reset, and it is fed from the timer interrupt, which keeps running
  when everything else is stuck.
- **Frames from the processor bypass the switching rules.** The firmware marks
  every frame it sends with an Atheros header that means "send to all these
  ports, skip the lookup". If it ever sends in a loop, the frames reach every
  port in every VLAN.
- **Every broadcast goes to the processor**, over a 100 Mbit/s link into four
  receive buffers. A busy network can wear it down.

Kojot sends normal frames without the header, limits traffic to the processor, and
uses a watchdog that resets the chip.

## Flash layout

| | F28 | F29 |
|---|---|---|
| Bootloader | 0x0000-0x17FF | 0x0000-0x1FFF |
| Application | 0x1800-0x1FFFF | 0x2000-0x78800 |

The downloaded upgrade first goes to the external SPI flash. After a restart the
bootloader copies it into the MCU. The F29 bootloader writes it to whatever
address the file names. The F28 bootloader always writes to 0x1800, and falls
back to a backup copy if the new firmware fails to start five times.
