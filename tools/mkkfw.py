#!/usr/bin/env python3
"""Finish the slot images and build the two install files.

    python tools/mkkfw.py [--board f29|f28] boot.bin slot-a.bin slot-b.bin flash.bin update.kfw

flash.bin   bootloader + firmware in slot A, for the first install over BDM
            (run tools/put-unit-data.py on it to add the unit's MAC)
update.kfw  firmware for both slots, for the web UI's firmware update

Layout and header format: src/fwimg.h. Standard library only.
"""
import struct
import sys
import zlib

# per board: boot size, slot A, slot B, slot size, board id (src/board/*.h)
BOARDS = {
    "f29": (0x4000, 0x04000, 0x24000, 0x20000, 0x46323900),
    "f28": (0x1000, 0x01000, 0x10000, 0x0F000, 0x46323800),
}
APP_MAGIC, KFW_MAGIC = 0x4B415050, 0x4B465731
HDR = 0x40
AH_BOARD, KF_BOARD = 0x28, 0x2C
BOOT_SIZE, SLOT_A, SLOT_B, SLOT_SIZE, BOARD_ID = BOARDS["f29"]


def finish(img, base, seq=0xFFFFFFFF):
    img = bytearray(img)
    while len(img) % 4:
        img.append(0xFF)
    magic, hbase = struct.unpack_from(">II", img, 0)
    if magic != APP_MAGIC or hbase != base:
        sys.exit(f"image for 0x{base:x}: bad header (magic {magic:08x}, base {hbase:08x})")
    if struct.unpack_from(">I", img, AH_BOARD)[0] != BOARD_ID:
        sys.exit(f"image for 0x{base:x} was built for another board")
    if len(img) > SLOT_SIZE - 16:
        sys.exit("image too large for a slot")
    crc = zlib.crc32(bytes(img[HDR:])) & 0xFFFFFFFF
    struct.pack_into(">III", img, 8, len(img), crc, seq)
    return bytes(img)


def main():
    global BOOT_SIZE, SLOT_A, SLOT_B, SLOT_SIZE, BOARD_ID
    args = sys.argv[1:]
    board = "f29"
    if args[:1] == ["--board"] and len(args) > 1:
        board, args = args[1], args[2:]
    if board not in BOARDS or len(args) != 5:
        sys.exit(__doc__)
    BOOT_SIZE, SLOT_A, SLOT_B, SLOT_SIZE, BOARD_ID = BOARDS[board]
    boot, a, b = (open(p, "rb").read() for p in args[:3])
    out_flash, out_kfw = args[3], args[4]
    if len(boot) > BOOT_SIZE:
        sys.exit("bootloader too large")
    if board == "f29" and boot[0x400:0x418] != bytes(0x18):
        sys.exit("bootloader: flash config field at 0x400 must be all zero (unsecured)")
    if board == "f28":
        # V1 flash config field: NVOPT 0x40F must not say "secured" (SEC=10),
        # unit data and trim 0x3E0-0x3FF must be left erased for put-unit-data
        if boot[0x40F] & 3 == 2 or boot[0x400:0x410] != b"\xff" * 16:
            sys.exit("bootloader: flash config field at 0x400 must stay erased (unsecured)")
        if boot[0x3E0:0x400] != b"\xff" * 32:
            sys.exit("bootloader: 0x3E0-0x3FF (unit data, trim) must stay erased")
    a_k, b_k = finish(a, SLOT_A), finish(b, SLOT_B)
    version, verstr = struct.unpack_from(">I16s", a_k, 0x14)

    flash = bytearray(boot) + b"\xff" * (BOOT_SIZE - len(boot)) + finish(a, SLOT_A, seq=1)
    open(out_flash, "wb").write(flash)

    hdr = bytearray(HDR)
    struct.pack_into(">IIIIII", hdr, 0, KFW_MAGIC, version, HDR, len(a_k), HDR + len(a_k), len(b_k))
    struct.pack_into(">I", hdr, 0x18, zlib.crc32(bytes(hdr[:0x18])) & 0xFFFFFFFF)
    hdr[0x1C:0x2C] = verstr
    struct.pack_into(">I", hdr, KF_BOARD, BOARD_ID)
    open(out_kfw, "wb").write(bytes(hdr) + a_k + b_k)
    name = verstr.rstrip(b"\0").decode()
    print(f"{out_flash}: {len(flash)} bytes, {out_kfw}: {HDR + len(a_k) + len(b_k)} bytes, "
          f"version {name} for {board.upper()}")


if __name__ == "__main__":
    main()
