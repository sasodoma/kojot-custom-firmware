# Changelog

The section of a version becomes the description of its release on GitHub.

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
