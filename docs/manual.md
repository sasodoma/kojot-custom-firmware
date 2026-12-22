# Using Kojot

The short version is in the [README](../README.md). This page has the details.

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
  - A watchdog that really resets the chip (~3 s on the F29, 1 s on the F28). Stock used the core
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

Only one request per TCP connection, 6 connections at a time (3 on the
F28). Requests that change things need the `X-Kojot: 1` header,
which the page sends, so a link on another site can't change the switch.

## Firmware box (System tab)

- **Download flash backup**: the whole internal flash (512 KB on the
  F29, 128 KB on the F28)
  (`kojot-flash-<mac>.bin`): bootloader, both firmware slots, the unit MAC
  and the saved settings, including the web password. It can be written
  back over [BDM](bdm.md). This is a backup of Kojot, not of the stock firmware.
- **Install update**: choose `kojot-f29-update.kfw` or `kojot-f28-update.kfw` and click Install. The file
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

## Serial console

On the edge connector, both boards: 3.3 V UART (B9 = TX, T9 = RX, T1 = GND), 115200 8N1.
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
