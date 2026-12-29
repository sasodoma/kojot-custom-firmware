# Changelog

The section of a version becomes the description of its release on GitHub.

## 0.14.1

- The web page now also loads over a VPN or another link that takes only packets
  smaller than 1500 bytes. Before, the connection was reset while short answers
  such as `/api/status` still worked. Packets are now at most 1300 bytes, and
  routers may split them if a link needs even smaller ones.

## 0.14.0

- **SFP module information** on the Status tab, for boards that were converted to
  an SFP cage: maker, part and serial number, wavelength, and live RX and TX power,
  temperature, supply voltage and laser current with the module's own limits. A
  value outside its limits turns red. The section only appears when a module
  answers, so boards with the original fiber module or an empty cage look as before.
- New console command `sfp` and `GET /api/sfp` with the module's raw contents.
- F28: PTC7 is no longer driven low; it is the SDA line of the SFP connector.
- The F29 RAM test image can no longer load a settings file, to make room.

## 0.13.3

- Fiber: two switches that are both on auto now always settle on 1000. Before,
  they could stay at 100 if both happened to try it at the same moment. A link to
  a device that is fixed at 100 takes longer to come up, up to about 30 seconds.
- Includes 0.13.2: an unplugged fiber port no longer shows a false "100 full" link.

## 0.13.2

- Fiber: an unplugged fiber port no longer shows a false "100 full" link. A
  100BASE-FX link now counts only after about 5 seconds without damaged frames,
  and is dropped when nothing but damaged frames arrives.
- Damaged frames received while the fiber has no link are no longer counted as
  errors.

## 0.13.1

- All LEDs can be switched off on the System tab (`leds=off` in a settings file).
- F28: the status LED blinks while the fiber has no link, as on the F29.
- The web page shows the model (F28 or F29) next to the MAC address.

The status LED pins are now confirmed on a real F28 and F29. Settings are
converted again: after saving twice in 0.13.1, an older version starts with its
factory defaults.

## 0.13.0

New, all switched off until you set them up:

- **Priority (QoS)** from the VLAN tag (802.1p) or the IP header (DSCP), with
  four queues per port and a default priority per port.
- **Bandwidth limit** per port, separately for each direction.
- **IGMP and MLD snooping**: multicast goes only to the ports that asked for it.
- **QinQ**: customer ports whose traffic is carried in an outer VLAN tag.

Also new:

- The settings can be saved to a text file, edited, and loaded into the same or
  another switch.
- Firmware updates can be fetched from a TFTP server.
- `kojot-admin.py` updates, backs up and sets up many switches in one go.
- Up to 64 VLANs on the F29 (still 16 on the F28).
- F29: the status LED blinks while the fiber has no link. The LED's pin was read
  from the stock firmware and has not been seen on a real switch.
- Console: `mcast`, `tftp`, and `gpio` can drive a pin.
- F28: the status page no longer runs out of room when the counters get long.

Saved settings are kept. If the switch goes back to 0.12 after you saved settings
twice in 0.13, 0.12 starts with its factory defaults, because it cannot read the
new format.

The new switch functions have been tested on a PC only, not on real hardware yet.

## 0.12.1

- The uptime no longer goes back to 0 after 49.7 days. It is now a 64-bit count
  of seconds, on the web page, in `/api/status` and on the console.

## 0.12.0

First public release, for the Innbox F28 and the Innbox F29.

- Installs over the network with `kojot-flash.py`, without opening the switch.
  Used successfully on a real F28 and a real F29.
- DHCP is now on by default. Without a DHCP server the switch takes
  192.168.1.215, but only if no other device uses it.
- A DHCP server that refuses requests can no longer cause a fast retry loop.
- Switches updated from an older version keep their saved address settings.

Not tested thoroughly on real hardware yet: VLANs, the storm limit, the fiber
port, and weeks of running without a restart.

## 0.11.6

- F28: the web page works. The MCU's input filters blocked the clocks of its
  network port.

## 0.11.5

- F28: the serial console keeps up with pasted text.
- New console commands for debugging: `fecloop`, and `miiprobe` on the F28.

## 0.11.4

- F28: clock output and crystal pins set up as in the stock firmware.

## 0.11.3

- F28: port and status LEDs work.

## 0.11.2

- F28: clock edge of the processor's switch port set as in the stock firmware.

## 0.11.1

- F28: correct console baud rate.

## 0.11.0

- First version for the F28, built from the same source as the F29.
- Update files carry the model, so a file for the other model is refused.

## 0.10.2

- An update slot that failed its trial once can be used again after a new upload.

## 0.10.1

- F29: fixed a freeze when restarting.

## 0.10.0

- Bootloader with two firmware slots, updates from the web page with automatic
  fallback, and a flash backup download.

## 0.9.0

- First version that ran on an F29, from RAM.
