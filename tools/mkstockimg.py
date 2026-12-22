#!/usr/bin/env python3
"""Build a stock-firmware TFTP upgrade file that installs Kojot.

    python tools/mkstockimg.py build/f29/kojot-f29-inst.bin build/f29/kojot-f29-flash.bin VERSION out.img
    python tools/mkstockimg.py --board f28 inst.bin boot.bin slot-b.bin VERSION out.img

F29 (MCF52258, stock 2.2.1b1) is described first, F28 at the end.

kojot-inst.bin is the installer linked at 0x2000 (ld/inst.ld), kojot-flash.bin
the normal BDM image (bootloader + slot A). The payload written to internal
flash at 0x2000 by the stock bootloader is:

    0x02000  installer
    0x24000  descriptor: "KINS", length, CRC-32, ~"KINS", version (16 chars)
    0x24040  kojot-flash.bin

Stock upgrade file format (reverse engineered from stock 2.2.1b1, functions
0xd292 / 0xcda2 / 0xccdc in the app and 0x0e36 in the bootloader): a list of
records, each a 32-byte header followed by the payload:

    +0  u16  CRC-8 of the 32 header bytes with this field set to 0
    +2  u16  CRC-8 of the plain payload; its low byte is also the XOR key
             the payload is scrambled with in the file (not in SPI flash)
    +4  u32  payload length
    +8  u32  internal flash address the bootloader writes it to (type 1)
    +12 u16  hardware id, must be 5
    +14 u16  hardware variant (not checked)
    +16 u8   type: 1 = MCU firmware, 3/4 = VoIP blobs
    +17 15 chars version, must differ from the running "2.2.1b1-0.1"

CRC-8 is the Dallas/Maxim one (reflected poly 0x31 = 0x8C, init 0).
Big-endian words. Only one type 1 record is produced.

F28 (MCF51CN128, stock 2.1.2-0.1): same record format, but hardware id 4,
and the stock bootloader copies the payload to the FIXED internal flash
address 0x1800 (122 KB, header address ignored), checks CRC-8 of
[0x1800, +len) against the header on every start and jumps through the
SP/PC words at 0x1800. The payload, as addresses after that copy:

    0x01800  installer (inst/inst-f28.c, linked by src/chip/mcf51cn/inst.ld)
    0x0E000  descriptor: "KINS", ~"KINS", boot addr, boot len, boot CRC-32,
             slot addr, slot len, slot CRC-32, version (16 chars)
    0x0E100  Kojot bootloader (kojot-f28-boot.bin)
    0x10000  Kojot firmware, finished as slot B (seq 1)
"""
import struct
import sys
import zlib

LOAD_ADDR = 0x2000
DESC_ADDR = 0x24000
IMAGE_ADDR = DESC_ADDR + 0x40
INST_MAGIC = 0x4B494E53
HW_ID = 5
CONFIG_START = 0x7C000


def crc8(data, crc=0):
    for b in data:
        for _ in range(8):
            if (crc ^ b) & 1:
                crc = (crc >> 1) ^ 0x8C
            else:
                crc >>= 1
            b >>= 1
    return crc


def build(inst, flashbin, version):
    if len(inst) > DESC_ADDR - LOAD_ADDR:
        sys.exit("installer too large")
    if len(flashbin) < 0x4500 or len(flashbin) > 0x24000:
        sys.exit("kojot-flash.bin has an unexpected size")
    if flashbin[0x418:0x440] != b"\xff" * 0x28:
        sys.exit("kojot-flash.bin already has unit data at 0x418; use the plain build")
    payload = bytearray(b"\xff" * (DESC_ADDR - LOAD_ADDR))
    payload[:len(inst)] = inst
    ver = version.encode()[:16].ljust(16, b"\0")
    desc = struct.pack(">IIII", INST_MAGIC, len(flashbin), zlib.crc32(flashbin),
                       ~INST_MAGIC & 0xFFFFFFFF) + ver
    payload += desc.ljust(0x40, b"\xff") + flashbin
    while len(payload) % 4:
        payload += b"\xff"
    if LOAD_ADDR + len(payload) > CONFIG_START:
        sys.exit("payload too large")

    dcrc = crc8(payload)
    sver = ("kojot-" + version).encode()[:15].ljust(15, b"\0")
    hdr = bytearray(struct.pack(">HHIIHHB", 0, dcrc, len(payload), LOAD_ADDR, HW_ID, 1, 1) + sver)
    assert len(hdr) == 32
    hdr[0:2] = struct.pack(">H", crc8(hdr))
    scrambled = bytes(b ^ dcrc for b in payload)
    return bytes(hdr) + scrambled


F28_LOAD = 0x1800
F28_DESC = 0xE000
F28_BOOT = 0xE100
F28_SLOT_B = 0x10000
F28_SLOT_SIZE = 0xF000
F28_BOARD_ID = 0x46323800
F28_HW_ID = 4
F28_COPY_MAX = 122 * 1024
APP_MAGIC = 0x4B415050


def finish_slot(img, base, board_id, slot_size, seq):
    """Same as tools/mkkfw.py finish(): fill in len, CRC-32 and seq."""
    img = bytearray(img)
    while len(img) % 4:
        img.append(0xFF)
    magic, hbase = struct.unpack_from(">II", img, 0)
    if magic != APP_MAGIC or hbase != base:
        sys.exit(f"slot image: bad header (magic {magic:08x}, base {hbase:08x})")
    if struct.unpack_from(">I", img, 0x28)[0] != board_id:
        sys.exit("slot image was built for another board")
    if len(img) > slot_size - 16:
        sys.exit("slot image too large")
    struct.pack_into(">III", img, 8, len(img), zlib.crc32(bytes(img[0x40:])) & 0xFFFFFFFF, seq)
    return bytes(img)


def record(payload, load, hw_id, version):
    while len(payload) % 4:
        payload += b"\xff"
    dcrc = crc8(payload)
    sver = ("kojot-" + version).encode()[:15].ljust(15, b"\0")
    hdr = bytearray(struct.pack(">HHIIHHB", 0, dcrc, len(payload), load, hw_id, 1, 1) + sver)
    assert len(hdr) == 32
    hdr[0:2] = struct.pack(">H", crc8(hdr))
    return bytes(hdr) + bytes(b ^ dcrc for b in payload)


def build_f28(inst, boot, slotb, version):
    if F28_LOAD + len(inst) > F28_DESC:
        sys.exit("installer too large")
    if len(boot) > 0x1000 or len(boot) < 0x420:
        sys.exit("kojot-f28-boot.bin has an unexpected size")
    if boot[0x3E0:0x410] != b"\xff" * 0x30:
        sys.exit("bootloader must leave 0x3E0-0x40F erased (unit data, flash config)")
    slot = finish_slot(slotb, F28_SLOT_B, F28_BOARD_ID, F28_SLOT_SIZE, 1)
    ver = version.encode()[:16].ljust(16, b"\0")
    desc = struct.pack(">IIIIIIII", INST_MAGIC, ~INST_MAGIC & 0xFFFFFFFF,
                       F28_BOOT, len(boot), zlib.crc32(boot) & 0xFFFFFFFF,
                       F28_SLOT_B, len(slot), zlib.crc32(slot) & 0xFFFFFFFF) + ver
    payload = bytearray(b"\xff" * (F28_SLOT_B - F28_LOAD))
    payload[:len(inst)] = inst
    payload[F28_DESC - F28_LOAD:F28_DESC - F28_LOAD + len(desc)] = desc
    payload[F28_BOOT - F28_LOAD:F28_BOOT - F28_LOAD + len(boot)] = boot
    payload += slot
    if len(payload) > F28_COPY_MAX:
        sys.exit("payload larger than the 122 KB the stock bootloader copies")
    return record(payload, F28_LOAD, F28_HW_ID, version)


def main():
    if sys.argv[1:3] == ["--board", "f28"]:
        a = sys.argv[3:]
        if len(a) != 5:
            sys.exit(__doc__)
        inst, boot, slotb = (open(x, "rb").read() for x in a[:3])
        out = build_f28(inst, boot, slotb, a[3])
        open(a[4], "wb").write(out)
        print(f"{a[4]}: {len(out)} bytes, installs Kojot {a[3]} on an F28")
        return
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    inst = open(sys.argv[1], "rb").read()
    flashbin = open(sys.argv[2], "rb").read()
    out = build(inst, flashbin, sys.argv[3])
    open(sys.argv[4], "wb").write(out)
    print(f"{sys.argv[4]}: {len(out)} bytes, installs {len(flashbin)} bytes of Kojot {sys.argv[3]}")


if __name__ == "__main__":
    main()
