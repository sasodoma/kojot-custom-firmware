# Using Kojot

The short version is in the [README](../README.md). This page has the details.

## What it does

- 8 copper ports (LAN1-8) + fiber uplink, the two AR8328s joined by the
  port 5 trunk (always tagged, carries every VLAN).
- 802.1Q VLANs: up to 16 on the F28 and 64 on the F29, each port untagged in one VLAN (its PVID) and
  tagged in any others. Default: everything untagged in VLAN 1.
- Per port: enable/disable, speed (auto, 10/100 half/full, 1000 full),
  flow control, a name; link/speed and RX/TX byte, error and broadcast
  counters on the Status tab.
- Fiber: auto, or fixed 1000 / 100. Auto tries 1000BASE-X (8 s) and 100BASE-FX
  (5 s) in turn until a link comes up. It takes 100 only if the other end still
  doesn't answer at 1000 after a clean signal at 100, so two ports on auto settle
  on 1000. A link to a device fixed at 100 can take about 30 s.
- Broadcast/multicast/unknown-unicast storm limit per port (off by default).
- [Priority, bandwidth limits, IGMP/MLD snooping and QinQ](#traffic), all off by
  default. While they are off, the switch chips are set up exactly as in 0.12.
- The status LED is steady while the fiber has link (or is disabled) and blinks
  while it is down. All LEDs can be switched off on the System tab; they still light
  up for a moment when the switch starts.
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
Login **admin / admin**. Tabs: Status, Ports, VLANs, Traffic, System. Changes are applied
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

### SFP module

A board [converted to an SFP cage](sfp.md) shows the module on the Status tab, below the
ports: maker, part and serial number, wavelength and, if the module measures
them, RX and TX power, temperature, supply voltage and laser current. The limits
next to a value are the alarm limits stored in the module; outside them the value
turns red and says too high or too low, near them (the module's warning limits)
high or low. New values come every 2 seconds.

Copper (RJ45) modules usually have no live values. Without a module, or with the
original 2x5 fiber module, which has no data lines, the section is not there. If
a module is plugged in and still nothing shows, type `sfp` on the console: SDA
and SCL should both be 1. The SFP standard asks for 4.7-10 kohm pull-ups to 3.3 V on
both lines; Kojot also switches on the weak ones in the processor.

## Traffic

### Priority (QoS)

Matters only when a port has more to send than fits. Every port has four queues;
priorities 1 and 2 are lowest, then 0 and 3, then 4 and 5, then 6 and 7.

- **Priority from**: the VLAN tag (802.1p), or the IP header (DSCP / IPv6 traffic
  class, divided by 8) with the tag for everything that is not IP.
- **When a port is full**: either the highest priority always goes first, or the
  queues share the port 8:4:2:1 so that none is starved.
- The **Priority** column on the Ports tab is for frames that arrive without a tag.
  It is also written into the tag when such a frame leaves on a tagged port.

### Bandwidth limits

**Limit in** on the Ports tab is what the connected device may send, **limit out**
what it gets, in Mb/s. The switch works in steps of 32 kbit/s. When "in" is
exceeded and flow control is on, the switch first asks the device to pause, then
drops. The storm limit works independently of it.

### IGMP/MLD snooping

The switch chips watch for devices joining and leaving multicast groups (IGMPv1-3,
MLDv1-2) and send a joined group only to those ports.

- It needs a **querier** in the VLAN: normally the router, which asks every two
  minutes who still wants what. Set **Multicast router on** to the port it is behind.
- Groups nobody has joined still go to every port, as without snooping. A joined
  group that is not renewed for about 5 minutes becomes such a group again.
- Local control groups (routers, OSPF, VRRP, mDNS, LLMNR) always go to every port.
- When a device leaves, its port is cut off at once. If two devices share the port
  through another switch, the second one misses the group until the router asks again.
- LAN1-4 and the fiber are on one switch chip, LAN5-8 on the other, and a join is only
  passed on toward the router. A multicast **source** should therefore be on the
  router's side. A source on a LAN port of the chip without the router reaches
  receivers on the other chip only while no port on its own chip has joined the group.
- Applying any settings forgets the joined groups; they come back with the next query.

`mcast` on the console lists the groups the chips know.

### QinQ

For carrying a customer's VLANs through your network inside one VLAN of yours.

1. On the VLANs tab, make a VLAN for the customer: **U** on the customer's port,
   **T** on the port toward the other side (usually the fiber).
2. On the Traffic tab, choose the outer tag type and tick the customer's port.

Everything the customer sends, with or without tags, then leaves the other port with
your VLAN as an extra outer tag, and the customer's own tags are untouched. A customer
port must be untagged in exactly one VLAN and tagged in none.

While QinQ is on, **every** tagged port uses the chosen outer tag type. With 88a8 or
9100, a normal VLAN device (tag type 8100) on a tagged port no longer understands the
switch; if you need both, choose 8100. The management page stays reachable on
untagged ports of the management VLAN.

## Settings file (System tab)

**Download** gives a text file with all settings except the password, one per line, and
notes on the format at the end. Edit it if you like and **Load** it into this or another
switch. Lines you delete keep their current setting, so a file with only

```
igmp=on
LAN3=on,auto,on,5,0,100000,camera
```

changes just that. The `vlan=` lines are the exception: together they replace the whole
VLAN table. If a line is wrong, the switch says which one and changes nothing. Loaded
settings are applied but not saved. `pw=` sets a new password.

A file from an F29 with more than 16 VLANs does not fit an F28.

## Many switches at once

`tools/kojot-admin.py` (also in `kojot-flasher-<version>.zip`) runs on a PC with Python 3 and
uses the web page's functions, so nothing has to be prepared on the switches:

```
python kojot-admin.py status 192.168.1.20-35
python kojot-admin.py update kojot-f28-<version>-update.kfw kojot-f29-<version>-update.kfw 192.168.1.20-35
python kojot-admin.py export backup @switches.txt
python kojot-admin.py load settings.txt @switches.txt
```

It asks for the password (all switches need the same one), does one switch after another
and stops at the first that fails. `update` waits until each switch runs the new version.
`load` saves the settings too, and leaves out hostname, address and password lines
unless told otherwise. `--help` shows the rest.

## Firmware box (System tab)

- **Download flash backup**: the whole internal flash (512 KB on the
  F29, 128 KB on the F28)
  (`kojot-flash-<mac>.bin`): bootloader, both firmware slots, the unit MAC
  and the saved settings, including the web password. It can be written
  back over [BDM](bdm.md). This is a backup of Kojot, not of the stock firmware.
- **Install update**: choose `kojot-f29-<version>-update.kfw` or
  `kojot-f28-<version>-update.kfw` and click Install. The file
  holds the firmware linked for both slots; the switch writes the copy for
  the slot it is *not* running from, checks its CRC in flash, and only then
  makes it the newest slot and restarts. The running firmware is never
  touched, so a bad or interrupted upload changes nothing (the page says
  so).
- **From a TFTP server**: enter the server's address and the file name (the page suggests
  the name without a version, so change it or rename the file on the server); the switch
  fetches the same `.kfw` file itself. Everything else works the same way. The
  switch must have an address and, for a server in another network, a gateway.
- After the restart the new firmware is **on trial**. Opening the web UI
  with the password confirms it (the page does that by itself after an
  update, it keeps polling until the switch is back). If the new firmware
  crashes, hangs (watchdog), or nobody opens the page within 5 minutes, it
  restarts; after 3 such starts the bootloader goes back to the previous
  firmware, which then marks the failed slot bad. Worst case that takes
  about 15 minutes. A power cycle during the trial counts from 0 again.
- Settings saved by an older version are converted. The first save leaves the old copy in
  place, so going back finds it; after the second save the older version would start with
  factory defaults (0.12, and 0.13.0 after 0.13.1).
- The console `info` shows which slot runs, whether it is confirmed, and
  what the other slot holds.

## Serial console

On the edge connector, both boards: 3.3 V UART (B9 = TX, T9 = RX, T1 = GND), 115200 8N1.
`help` lists the commands:

```
info                        firmware, clock, IP, counters
ports | vlans | vtu         port status, VLAN config, switch VLAN table
mcast                       multicast groups in the switch address table
sfp                         SFP module: I2C lines, raw contents
ip dhcp | ip <a.b.c.d> <mask> [gw]   set management IP (applied, not saved)
mgmt <vid>                  management VLAN
passwd [pw]                 web password (empty = no login)
save [force] | defaults | reboot
sw r <chip> <reg> | sw w <chip> <reg> <val>     AR8328 registers
mii r <bus> <phy> <reg> | mii w <bus> <phy> <reg> <val>
md <addr> [len] | mw <addr> <val>  memory (32-bit)
gpio | gpio <pin> <0|1>     GPIO dump / drive a pin, e.g. gpio PE4 1
tftp <server> <file>        firmware update from a TFTP server
```

If you lose the web login: `passwd newpw`, `save` on the console.
