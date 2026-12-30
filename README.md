# Kojot: custom firmware for the Iskratel Innbox F28 and F29

Replacement firmware for the **Iskratel Innbox F28** and **Innbox F29**
fiber switches (board name "Borea Kojot V2"). It turns them into plain managed
gigabit switches with a small web page. You install it over a network cable,
without opening the case.

![VLAN page of the Kojot web UI](docs/img/webui-vlans.png)

**[Download the latest release](../../releases/latest)** · [Flashing guide](#flashing-guide) · [Changelog](CHANGELOG.md)

## Why

The stock firmware can hang after weeks or months of running and then flood the
network. Its watchdog does not reset the switch when that happens, so it stays
stuck until somebody pulls the plug. Kojot replaces it completely, with:

- 8 gigabit LAN ports and the fiber uplink (1000BASE-X or 100BASE-FX, detected
  automatically)
- a web page for port status, traffic counters, port settings and VLANs
- up to 16 (F28) or 64 (F29) VLANs (802.1Q), tagged or untagged per port, and QinQ
- priority by VLAN tag or IP header, and a bandwidth limit per port
- IGMP and MLD snooping
- broadcast storm limit, port speed and flow control settings
- settings as a text file, and a script that updates and sets up many switches
- firmware updates from the web page or a TFTP server, which go back to the previous version by
  themselves if the new one does not work
- a watchdog that restarts the switch if the firmware ever hangs

The phone ports of the F29 do not work with Kojot: there is no VoIP support.

## Which switch do I have?

| | Innbox F28 | Innbox F29 |
|---|---|---|
| Phone ports | no | 2 |
| Processor | NXP/Freescale MCF51CN128 | NXP/Freescale MCF52258 |
| Switch chips | 2x Atheros AR8328 | 2x Atheros AR8328 |
| Ports | 8x gigabit LAN, 1x fiber | 8x gigabit LAN, 1x fiber |
| Supported stock firmware | 2.1.2-0.1 | 2.2.1b1-0.1 |

The flashing tool reads the model and version from the switch and picks the right
file, so you don't have to know.

## Flashing guide

> [!WARNING]
> There is no way back to the stock firmware over the network. Going back needs
> a copy of the stock flash of that same switch, made beforehand by opening it and
> [wiring up a Raspberry Pi Pico](docs/bdm.md). The stock settings (operator
> VLANs, telephony) are not kept. You do this at your own risk.

You need a PC with [Python](https://www.python.org/downloads/) 3.8 or newer and
a network cable.

1. Download **`kojot-flasher-<version>.zip`** from the
   [latest release](../../releases/latest) and unpack it. It holds the tool and
   the firmware for both models.
2. Connect the PC to one of the switch's LAN ports, in one of two ways:
   - **Straight to the switch:** give the PC's network adapter a fixed address,
     `192.168.1.10` with mask `255.255.255.0`.
   - **Through your network:** plug the switch into your router's network. It gets
     an address by DHCP.
3. Start the tool in the unpacked folder:

   ```
   python kojot-flash.py              (Windows)
   sudo python3 kojot-flash.py        (Linux)
   ```

   If Windows Firewall asks about Python, allow it, **for public networks too**.
   Otherwise the switch cannot fetch the file.
4. Answer the questions. The tool finds the switch, shows its model, version and
   MAC address, and starts only after you type `yes`.
5. Wait until the tool says it is done. **Do not unplug the switch while it is
   being flashed.**
6. On an **F29**, unplug the power once afterwards and plug it back in. This arms
   the watchdog.

If something goes wrong, see [how the network install works](docs/network-install.md),
which also covers the tool's options and flashing by hand.

## First steps

Open the switch's address in a browser and log in with **admin / admin**. The
tool shows the address at the end. The switch uses DHCP; without a DHCP server it
takes `http://192.168.1.215/` after about 35 seconds.

1. Change the password on the **System** tab.
2. Set up the ports and VLANs. Changes apply at once.
3. Click **Save**, or they are lost at the next restart.

More in the [manual](docs/manual.md).

## SFP modification

Both models have an unused footprint for an SFP cage. With some soldering and a notch
in the board edge, the built-in fiber module can be replaced by a cage for
standard 1 Gbit/s SFP modules. See [Fitting an SFP cage](docs/sfp.md).

## Updating

Download the `.kfw` file for your model from the
[latest release](../../releases/latest) and install it on the **System** tab.
Your settings are kept. Keep the page open until it says the new version is
running: that confirms the update. Without that, the switch goes back to the
previous version after about 15 minutes.

To update or set up many switches at once, use
[`kojot-admin.py`](docs/manual.md#many-switches-at-once), which is in
`kojot-flasher-<version>.zip` too.

| File in the release | What it is for |
|---|---|
| `kojot-flasher-<version>.zip` | first install on a stock switch, F28 and F29 |
| `kojot-f28-<version>-update.kfw`, `kojot-f29-<version>-update.kfw` | update from the web page |
| `kojot-f28-<version>.img`, `kojot-f29-<version>.img` | first install [by hand](docs/network-install.md) |
| `kojot-f28-<version>-flash.bin`, `kojot-f29-<version>-flash.bin` | install [over the debug port](docs/bdm.md) |

## Status

The network install, the web page and the port links have been used on a real F28
and a real F29. Web updates and the automatic fallback were tested on a real F29.
Long-term stability, VLANs, the storm limit and the fiber port have not been
tested thoroughly on real hardware yet. Priority, bandwidth limits, IGMP/MLD
snooping and QinQ (new in 0.13) have not been tested on real hardware at all. Reports are welcome in the
[issues](../../issues).

## For developers and the curious

![The F29 board](docs/img/f29-board.jpg)

- [Hardware](docs/hardware.md): chips, pins, debug connector, port wiring
- [SFP cage](docs/sfp.md): replacing the fiber module with a cage for SFP modules
- [Stock firmware](docs/stock-firmware.md): default address, telnet, SNMP, and why
  it hangs
- [Network install](docs/network-install.md): how the stock upgrade is used to get in
- [BDM](docs/bdm.md): debug port install, backup, and going back to stock
- [Development](docs/development.md): building, flash layout, tests, releases

## License

Kojot is free software under the [GNU General Public License, version 3](LICENSE).
You may use, change and share it; if you pass on a changed version, you have to
share its source under the same license. It comes without any warranty.

This project is not affiliated with Iskratel or Kontron.
