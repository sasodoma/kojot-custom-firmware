# Fitting an SFP cage

The F28 and F29 come with a soldered-in fiber module (2x5-pin SFF). The board
also has an unused footprint for a standard SFP connector and cage, wired to the
same fiber port. With that fitted, you can plug in standard 1 Gbit/s SFP modules.

In short: remove the original module, solder in the connector, close
three solder gaps, and cut a notch into the board edge so that modules fit
through the cage. The original module does not go back in easily, and the notch is
permanent, so practise on a switch you can afford to lose.

## What has been tried

| | F28 | F29 |
|---|---|---|
| BiDi fiber module | works | works |
| Copper (RJ45) module | not tried | works |

The two modified switches were also connected to each other, at 1000 and at 100
Mbit/s, and a cage was fitted with the notch described below. Not tried: the stock
firmware with the finished modification. The port is made for 1 Gbit/s, so 2.5 and
10 Gbit/s (SFP+) modules are not a good choice.

## Parts and tools

- SFP connector: 20 pins, surface mount, 0.8 mm pitch
- SFP cage: single (1x1), press-fit, the standard type with the latch tab at the
  bottom front
- fine soldering iron, flux, desoldering braid or pump, multimeter
- something to cut circuit board with, a file, and Kapton tape

## 1. Remove the original module

Unplug the power and take the board out of the case. Desolder the module's 10
pins and its mounting posts, and lift it off without force. Then clean the SFP
pads next to it. Flatten the solder that is left on the old module's holes: the
cage will sit right on top of them.

## 2. Solder the connector

The connector goes on the two rows of 10 pads, with its opening toward the
board edge. Pin 1 is at the top of the row nearer the edge, when you look at the
component side with the fiber opening on the left.

## 3. Close the three gaps

![The pads before and after](img/sfp-pads.jpg)

The board leaves out three small (0402) parts that only an SFP needs. Fit 0 ohm
resistors or bridge the pads with solder:

- **1, two gaps:** the transmit lines from the fiber chip to SFP pins 18 and 19.
  Join each upper pad to the one **below** it. The left and the right side must
  not touch each other.
- **2, one gap:** connects TX_DISABLE (SFP pin 3) to ground. SFP modules pull this
  pin up themselves, so without this bridge the laser stays off.

Check with a multimeter before you power the board:

- SFP pin 3 to ground: about 0 ohm
- SFP pin 18 to pin 19: not shorted
- 3.3 V (SFP pins 15 and 16) to ground: not shorted

## 4. Test it before you cut

A module plugs into the bare connector if you guide it by hand. Power the switch,
connect the fiber and look at the Status tab: the fiber port should come up,
and with Kojot 0.14 or newer the [module's details](manual.md#sfp-module) appear
below the ports. Don't look into the module or the end of the fiber; the laser
light is invisible.

## 5. Cut the notch

Without it, the board edge is in the way of the cage's front and its latch.

![The notch, seen from the component side](img/sfp-cutout.jpg)

Cut out **13.4 mm deep and 17 mm wide**, centred on the cage. The red area in the
photo goes away; the blue line is the cage.

- **Depth:** measure from the cage holes, not from the edge. The cut ends 4.5 mm
  in front of the centres of the first two square holes.
- **Width:** 1.4 mm outside the centres of the upper and the lower row of cage
  holes. Don't go wider, there is a solder pad about 0.5 mm further on each side.

These numbers are for the common cage whose first legs are about 11.5 mm behind its
front (as in [TE's drawing](https://www.farnell.com/cad/2311536.pdf)). Hold yours
against the holes first; if it differs, change the depth by the difference.

There are no traces in this area on the outer layers. The inner layers can't be
seen, so file the edge clean and check again that 12 V and 3.3 V have no short to
ground.

## 6. Fit the cage

1. Cover the holes of the old module with Kapton tape where the cage will sit. Some
   carry 3.3 V and the fiber signals, and the cage is grounded metal. Leave
   the square cage holes free.
2. Press the cage in. Its front ends up about 6.4 mm behind the old board edge.
3. Solder a few legs if you can. Some cages are stainless steel and don't take
   ordinary solder. The link doesn't need it: the press-fit legs hold the cage, and
   a few of them can be bent over underneath where they touch only ground.
4. Check that the opening in the plastic case is big enough for the module and its
   latch.

## Firmware and settings

Use Kojot 0.14 or newer. Leave the fiber on **Auto**, or set it to 1000 on the
Ports tab. The port runs at a fixed speed and does not negotiate. If the device at
the other end won't link, switch its autonegotiation off and set it to 1000 too.

BiDi modules work in pairs: one that sends at 1310 nm needs one at the other end
that receives at 1310 nm.

Some copper modules may report a link even with no cable plugged in, so the port
can show as up all the time.

## If it doesn't work

| What you see | Look at |
|---|---|
| Module details shown, no link, TX power very low or none | gap **2** (TX_DISABLE) |
| TX power fine, but the other end sees no link | gaps **1**, and the solder joints of pins 18 and 19 |
| RX power "too low" | the fiber, its connectors, or a wrong BiDi pair |
| Link works, but no module details | type `sfp` on the [serial console](manual.md#serial-console); see [the manual](manual.md#sfp-module) |

## SFP pins on this board

| Pin | Signal | Where it goes |
|---|---|---|
| 3 | TX_DISABLE | gap **2**, to ground once bridged |
| 4 | SDA | processor: F28 PTC7 (pin 32), F29 PAS1 (pin 29) |
| 5 | SCL | processor: F28 PTC6 (pin 31), F29 PAS0 (pin 28) |
| 8 | LOS | F29: the processor; F28: apparently not connected. Kojot does not use it |
| 12, 13 | RD-, RD+ | fiber chip (AR8033), all parts fitted |
| 15, 16 | 3.3 V | supply |
| 18, 19 | TD+, TD- | gaps **1**, then the fiber chip |
