#!/usr/bin/env python3
"""Copy the per-unit data (MAC etc.) from a stock flash backup into a
firmware image before programming it. The board follows from the backup's
size:

  F29 (512 KB backup)  0x418-0x43F, MAC at 0x420
  F28 (128 KB backup)  0x3E0-0x3FF, MAC at 0x3E0, oscillator trim 0x3FE/0x3FF

    python tools/put-unit-data.py backup.bin build/f29/kojot-f29-flash.bin out.bin
    python tools/put-unit-data.py f28-backup.bin build/f28/kojot-f28-flash.bin out.bin
"""
import sys

BOARDS = {  # backup size: (name, start, end, MAC offset)
    0x80000: ("F29", 0x418, 0x440, 0x420),
    0x20000: ("F28", 0x3E0, 0x400, 0x3E0),
}


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    backup = open(sys.argv[1], "rb").read()
    image = bytearray(open(sys.argv[2], "rb").read())
    if len(backup) not in BOARDS:
        sys.exit(f"backup is {len(backup)} bytes: expected a full 512 KB (F29) or 128 KB (F28) dump")
    name, start, end, mac_at = BOARDS[len(backup)]
    if len(image) < end or len(image) > len(backup):
        sys.exit(f"image does not look like a {name} flash image ({len(image)} bytes)")
    unit = backup[start:end]
    mac = backup[mac_at:mac_at + 6]
    if mac in (b"\xff" * 6, b"\x00" * 6) or mac[0] & 1:
        sys.exit(f"backup has no MAC at 0x{mac_at:x}, refusing")
    if image[start:end] not in (b"\xff" * (end - start), bytes(unit)):
        sys.exit(f"image has something else at 0x{start:x}-0x{end - 1:x}, refusing")
    image[start:end] = unit
    open(sys.argv[3], "wb").write(image)
    print(f"{name}: MAC " + ":".join(f"{b:02x}" for b in mac) + f" -> {sys.argv[3]}")


if __name__ == "__main__":
    main()
